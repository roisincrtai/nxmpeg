#include "decoders/aac/aac_channel.hpp"
#include "decoders/aac/aac_config.hpp"
#include "decoders/aac/aac_filterbank.hpp"
#include "decoders/aac/aac_huffman.hpp"
#include "libnxcodec/codec_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

namespace nx {

namespace {

using namespace aac;

enum ElementId { ID_SCE = 0, ID_CPE = 1, ID_CCE = 2, ID_LFE = 3, ID_DSE = 4, ID_PCE = 5, ID_FIL = 6, ID_END = 7 };

constexpr int max_output_channels = NUM_DATA_POINTERS;

struct ElementSlot {
    ElementType type;
    int channel;
};

class AacDecoder final : public CodecImpl {
public:
    int init(CodecContext &avctx) override {
        avctx.sample_fmt = SampleFormat::FLTP;
        if (!avctx.extradata.empty()) {
            StreamConfig config;
            const int ret = parse_audio_specific_config(avctx.extradata.data(), avctx.extradata.size(), config);
            if (ret < 0) {
                return ret;
            }
            configure(avctx, config);
        }
        return 0;
    }

    int decode(CodecContext &avctx, Frame &frame, int &got_frame, const Packet &pkt) override {
        got_frame = 0;
        if (pkt.data.empty()) {
            return 0;
        }
        const std::uint8_t *data = pkt.data.data();
        std::size_t size = pkt.data.size();
        int blocks = 1;
        bool block_crc = false;
        if (is_adts_sync(data, size)) {
            AdtsHeader header;
            if (parse_adts_header(data, size, header) == 0 && static_cast<std::size_t>(header.frame_length) <= size) {
                if (header.object_type != 2) {
                    return ERROR_PATCHWELCOME;
                }
                if (!configured_ || config_.sampling_index != header.sampling_index ||
                    config_.channel_config != header.channel_config) {
                    StreamConfig config;
                    config.object_type = header.object_type;
                    config.sampling_index = header.sampling_index;
                    config.sample_rate = sampling_rate_for_index(header.sampling_index);
                    config.channel_config = header.channel_config;
                    if (header.channel_config != 0 && !elements_for_channel_config(header.channel_config, config.elements)) {
                        return ERROR_INVALIDDATA;
                    }
                    configure(avctx, config);
                }
                blocks = header.num_blocks;
                block_crc = !header.protection_absent && blocks > 1;
                data += header.header_length;
                size = static_cast<std::size_t>(header.frame_length - header.header_length);
            } else if (!configured_) {
                return ERROR_INVALIDDATA;
            }
        } else if (!configured_) {
            return ERROR_INVALIDDATA;
        }

        BitReader br(data, size);
        const int total = blocks * frame_length;
        total_samples_ = static_cast<std::size_t>(total);
        for (auto &pcm : pcm_) {
            pcm.assign(total_samples_, 0.0f);
        }
        for (int b = 0; b < blocks; ++b) {
            const int ret = decode_block(br, b * frame_length);
            if (ret < 0) {
                return ret;
            }
            br.align();
            if (block_crc) {
                br.skip(16);
            }
        }
        if (!layout_locked_ && channels_ > 0) {
            layout_locked_ = true;
            avctx.ch_layout = channel_layout_default(channels_);
        }
        if (channels_ <= 0) {
            return pkt.size();
        }

        frame.nb_samples = total;
        frame.format = static_cast<int>(SampleFormat::FLTP);
        frame.sample_rate = config_.sample_rate;
        frame.ch_layout = channel_layout_default(channels_);
        const int ret = frame.get_buffer();
        if (ret < 0) {
            return ret;
        }
        for (int c = 0; c < channels_; ++c) {
            const auto &src = pcm_[static_cast<std::size_t>(output_order_[static_cast<std::size_t>(c)])];
            std::memcpy(frame.data[static_cast<std::size_t>(c)].data(), src.data(), static_cast<std::size_t>(total) * sizeof(float));
        }
        got_frame = 1;
        return pkt.size();
    }

    void flush(CodecContext &) override {
        for (auto &state : states_) {
            state.reset();
        }
    }

private:
    void configure(CodecContext &avctx, const StreamConfig &config) {
        config_ = config;
        configured_ = true;
        const int index = std::clamp(config_.sampling_index, 0, static_cast<int>(band_layouts.size()) - 1);
        channel_decoder_.set_band_layout(band_layouts[static_cast<std::size_t>(index)]);
        layout_locked_ = !config_.elements.empty();
        setup_slots();
        for (auto &state : states_) {
            state.reset();
        }
        avctx.sample_rate = config_.sample_rate;
        avctx.sample_fmt = SampleFormat::FLTP;
        avctx.frame_size = frame_length;
        if (layout_locked_) {
            avctx.ch_layout = channel_layout_default(channels_);
        }
    }

    void setup_slots() {
        slots_.clear();
        int channel = 0;
        for (ElementType type : config_.elements) {
            const int width = type == ElementType::CPE ? 2 : 1;
            if (channel + width > max_output_channels) {
                break;
            }
            slots_.push_back({type, channel});
            channel += width;
        }
        channels_ = channel;
        data_.resize(static_cast<std::size_t>(channels_));
        states_.resize(static_cast<std::size_t>(channels_));
        pcm_.resize(static_cast<std::size_t>(channels_));
        build_output_order();
    }

    void build_output_order() {
        output_order_.clear();
        std::vector<bool> used(slots_.size(), false);
        if (slots_.size() >= 2 && slots_[0].type == ElementType::SCE && slots_[1].type == ElementType::CPE) {
            output_order_.push_back(slots_[1].channel);
            output_order_.push_back(slots_[1].channel + 1);
            output_order_.push_back(slots_[0].channel);
            used[0] = used[1] = true;
            for (std::size_t i = 2; i < slots_.size(); ++i) {
                if (slots_[i].type == ElementType::LFE) {
                    output_order_.push_back(slots_[i].channel);
                    used[i] = true;
                }
            }
        }
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            if (used[i]) {
                continue;
            }
            output_order_.push_back(slots_[i].channel);
            if (slots_[i].type == ElementType::CPE) {
                output_order_.push_back(slots_[i].channel + 1);
            }
        }
    }

    int find_slot(ElementType type, int occurrence) {
        int seen = 0;
        for (const ElementSlot &slot : slots_) {
            if (slot.type == type && seen++ == occurrence) {
                return slot.channel;
            }
        }
        if (!layout_locked_) {
            const int width = type == ElementType::CPE ? 2 : 1;
            if (channels_ + width <= max_output_channels) {
                config_.elements.push_back(type);
                setup_slots();
                for (auto &pcm : pcm_) {
                    pcm.resize(total_samples_, 0.0f);
                }
                return slots_.back().channel;
            }
        }
        return -1;
    }

    int decode_block(BitReader &br, int offset) {
        std::vector<bool> active(static_cast<std::size_t>(channels_), false);
        int counts[3] = {0, 0, 0};
        while (true) {
            const int id = static_cast<int>(br.read(3));
            if (br.overrun()) {
                return ERROR_INVALIDDATA;
            }
            if (id == ID_END) {
                break;
            }
            int ret = 0;
            switch (id) {
            case ID_SCE:
            case ID_LFE: {
                br.skip(4);
                const ElementType type = id == ID_SCE ? ElementType::SCE : ElementType::LFE;
                const int slot = find_slot(type, counts[static_cast<int>(type)]++);
                ChannelData &ch = slot >= 0 ? data_[static_cast<std::size_t>(slot)] : scratch_[0];
                ret = decode_single(br, ch);
                if (ret == 0 && slot >= 0) {
                    active.resize(static_cast<std::size_t>(channels_), false);
                    active[static_cast<std::size_t>(slot)] = true;
                }
                break;
            }
            case ID_CPE: {
                br.skip(4);
                const int slot = find_slot(ElementType::CPE, counts[static_cast<int>(ElementType::CPE)]++);
                ChannelData &left = slot >= 0 ? data_[static_cast<std::size_t>(slot)] : scratch_[0];
                ChannelData &right = slot >= 0 ? data_[static_cast<std::size_t>(slot + 1)] : scratch_[1];
                ret = decode_pair(br, left, right);
                if (ret == 0 && slot >= 0) {
                    active.resize(static_cast<std::size_t>(channels_), false);
                    active[static_cast<std::size_t>(slot)] = true;
                    active[static_cast<std::size_t>(slot + 1)] = true;
                }
                break;
            }
            case ID_CCE:
                br.skip(4);
                ret = skip_coupling(br);
                break;
            case ID_DSE: {
                br.skip(4);
                const bool align = br.read_bit();
                int count = static_cast<int>(br.read(8));
                if (count == 255) {
                    count += static_cast<int>(br.read(8));
                }
                if (align) {
                    br.align();
                }
                br.skip(static_cast<std::size_t>(count) * 8);
                break;
            }
            case ID_PCE: {
                std::vector<ElementType> elements;
                int sampling_index = 0;
                ret = parse_program_config(br, elements, sampling_index);
                if (ret == 0 && !layout_locked_ && config_.elements.empty() && !elements.empty()) {
                    config_.elements = elements;
                    setup_slots();
                    for (auto &pcm : pcm_) {
                        pcm.assign(total_samples_, 0.0f);
                    }
                    layout_locked_ = true;
                    active.assign(static_cast<std::size_t>(channels_), false);
                    counts[0] = counts[1] = counts[2] = 0;
                }
                break;
            }
            case ID_FIL: {
                int count = static_cast<int>(br.read(4));
                if (count == 15) {
                    count += static_cast<int>(br.read(8)) - 1;
                }
                br.skip(static_cast<std::size_t>(count) * 8);
                break;
            }
            default:
                return ERROR_INVALIDDATA;
            }
            if (ret < 0) {
                return ret;
            }
            if (br.overrun()) {
                return ERROR_INVALIDDATA;
            }
        }
        active.resize(static_cast<std::size_t>(channels_), false);
        for (int c = 0; c < channels_; ++c) {
            float *out = pcm_[static_cast<std::size_t>(c)].data() + offset;
            ChannelState &state = states_[static_cast<std::size_t>(c)];
            if (active[static_cast<std::size_t>(c)]) {
                ChannelData &ch = data_[static_cast<std::size_t>(c)];
                channel_decoder_.apply_tns(ch);
                filterbank_.synthesize(ch, state, out);
            } else {
                filterbank_.drain(state, out);
            }
        }
        return 0;
    }

    void fill_noise_bands(ChannelData &ch) {
        const IcsInfo &ics = ch.ics;
        for (int g = 0; g < ics.num_groups; ++g) {
            for (int b = 0; b < ics.max_sfb; ++b) {
                if (ch.band_type[static_cast<std::size_t>(g)][static_cast<std::size_t>(b)] == NOISE_HCB) {
                    channel_decoder_.fill_noise(ch, g, b, nullptr);
                }
            }
        }
    }

    int decode_single(BitReader &br, ChannelData &ch) {
        const int ret = channel_decoder_.decode_ics(br, ch, false);
        if (ret < 0) {
            return ret;
        }
        fill_noise_bands(ch);
        return 0;
    }

    int decode_pair(BitReader &br, ChannelData &left, ChannelData &right) {
        const bool common_window = br.read_bit();
        int ms_mode = 0;
        std::array<std::array<bool, max_bands>, max_windows> ms_used{};
        if (common_window) {
            int ret = channel_decoder_.parse_ics_info(br, left.ics);
            if (ret < 0) {
                return ret;
            }
            right.ics = left.ics;
            ms_mode = static_cast<int>(br.read(2));
            if (ms_mode == 3) {
                return ERROR_INVALIDDATA;
            }
            for (int g = 0; g < left.ics.num_groups; ++g) {
                for (int b = 0; b < left.ics.max_sfb; ++b) {
                    ms_used[static_cast<std::size_t>(g)][static_cast<std::size_t>(b)] = ms_mode == 2 || (ms_mode == 1 && br.read_bit());
                }
            }
        }
        int ret = channel_decoder_.decode_ics(br, left, common_window);
        if (ret < 0) {
            return ret;
        }
        fill_noise_bands(left);
        ret = channel_decoder_.decode_ics(br, right, common_window);
        if (ret < 0) {
            return ret;
        }
        const IcsInfo &ics = right.ics;
        const bool is_short = ics.window_sequence == EIGHT_SHORT_SEQUENCE;
        int window = 0;
        for (int g = 0; g < ics.num_groups; ++g) {
            const int group_len = ics.group_length[static_cast<std::size_t>(g)];
            for (int b = 0; b < ics.max_sfb; ++b) {
                const int cb_r = right.band_type[static_cast<std::size_t>(g)][static_cast<std::size_t>(b)];
                const bool ms = common_window && ms_used[static_cast<std::size_t>(g)][static_cast<std::size_t>(b)];
                const int cb_l = common_window ? left.band_type[static_cast<std::size_t>(g)][static_cast<std::size_t>(b)] : ZERO_HCB;
                if (cb_r == NOISE_HCB) {
                    channel_decoder_.fill_noise(right, g, b, ms && cb_l == NOISE_HCB ? &left : nullptr);
                    continue;
                }
                const int lo = ics.swb_offset[static_cast<std::size_t>(b)];
                const int hi = ics.swb_offset[static_cast<std::size_t>(b + 1)];
                if (cb_r == INTENSITY_HCB || cb_r == INTENSITY_HCB2) {
                    const int position = right.scale[static_cast<std::size_t>(g)][static_cast<std::size_t>(b)];
                    float scale = static_cast<float>(std::exp2(-0.25 * position));
                    if (cb_r == INTENSITY_HCB2) {
                        scale = -scale;
                    }
                    if (ms_mode == 1 && ms) {
                        scale = -scale;
                    }
                    for (int w = 0; w < group_len; ++w) {
                        const int base = is_short ? (window + w) * short_length : 0;
                        for (int k = base + lo; k < base + hi; ++k) {
                            right.coef[static_cast<std::size_t>(k)] = left.coef[static_cast<std::size_t>(k)] * scale;
                        }
                    }
                    continue;
                }
                if (ms && cb_l < NOISE_HCB) {
                    for (int w = 0; w < group_len; ++w) {
                        const int base = is_short ? (window + w) * short_length : 0;
                        for (int k = base + lo; k < base + hi; ++k) {
                            const float m = left.coef[static_cast<std::size_t>(k)];
                            const float s = right.coef[static_cast<std::size_t>(k)];
                            left.coef[static_cast<std::size_t>(k)] = m + s;
                            right.coef[static_cast<std::size_t>(k)] = m - s;
                        }
                    }
                }
            }
            window += group_len;
        }
        return 0;
    }

    int skip_coupling(BitReader &br) {
        const bool independent = br.read_bit();
        const int coupled = static_cast<int>(br.read(3));
        int gain_lists = 0;
        for (int c = 0; c <= coupled; ++c) {
            ++gain_lists;
            const bool target_is_cpe = br.read_bit();
            br.skip(4);
            if (target_is_cpe) {
                const bool l = br.read_bit();
                const bool r = br.read_bit();
                if (l && r) {
                    ++gain_lists;
                }
            }
        }
        br.skip(4);
        ChannelData &ch = scratch_[0];
        const int ret = channel_decoder_.decode_ics(br, ch, false);
        if (ret < 0) {
            return ret;
        }
        const HuffmanDecoder &huff = scalefactor_decoder();
        for (int c = 1; c < gain_lists; ++c) {
            const bool common_gain = independent || br.read_bit();
            if (common_gain) {
                if (huff.decode(br) < 0) {
                    return ERROR_INVALIDDATA;
                }
                continue;
            }
            for (int g = 0; g < ch.ics.num_groups; ++g) {
                for (int b = 0; b < ch.ics.max_sfb; ++b) {
                    if (ch.band_type[static_cast<std::size_t>(g)][static_cast<std::size_t>(b)] != ZERO_HCB && huff.decode(br) < 0) {
                        return ERROR_INVALIDDATA;
                    }
                }
                if (br.overrun()) {
                    return ERROR_INVALIDDATA;
                }
            }
        }
        return br.overrun() ? ERROR_INVALIDDATA : 0;
    }

    StreamConfig config_;
    bool configured_ = false;
    bool layout_locked_ = false;
    int channels_ = 0;
    std::size_t total_samples_ = 0;
    std::vector<ElementSlot> slots_;
    std::vector<int> output_order_;
    std::vector<ChannelData> data_;
    std::vector<ChannelState> states_;
    std::vector<std::vector<float>> pcm_;
    std::array<ChannelData, 2> scratch_{};
    ChannelDecoder channel_decoder_;
    Filterbank filterbank_;
};

const CodecRegistrar registrar{Codec{"aac", "MPEG-4 Advanced Audio Coding", MediaType::AUDIO, CodecID::AAC, 0,
                                     [] { return std::make_unique<AacDecoder>(); }}};

}

}
