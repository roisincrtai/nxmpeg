#pragma once

#include "decoders/h264/h264_bitstream.hpp"
#include "decoders/h264/h264_ps.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

namespace nx::h264 {

constexpr std::int64_t NO_PTS = INT64_MIN;

struct Mv {
    std::int16_t x = 0;
    std::int16_t y = 0;
};

inline bool operator==(Mv a, Mv b) { return a.x == b.x && a.y == b.y; }

struct Picture {
    int uid = 0;
    int width = 0;
    int height = 0;
    int mb_width = 0;
    int mb_height = 0;
    std::vector<std::uint8_t> plane[3];
    int stride[3]{};
    std::vector<Mv> mv[2];
    std::vector<std::int8_t> ref_idx[2];
    std::vector<std::int32_t> ref_uid[2];
    std::vector<std::uint8_t> mb_intra;
    int poc = 0;
    int top_poc = 0;
    int bottom_poc = 0;
    int frame_num = 0;
    int frame_num_wrap = 0;
    int long_term_idx = -1;
    bool short_ref = false;
    bool long_ref = false;
    bool waiting_output = false;
    bool idr = false;
    bool non_existing = false;
    bool mmco5 = false;
    std::int64_t pts = NO_PTS;
    int crop_left = 0;
    int crop_right = 0;
    int crop_top = 0;
    int crop_bottom = 0;
    int sar_num = 0;
    int sar_den = 1;
};

using PicPtr = std::shared_ptr<Picture>;

struct Mmco {
    int op = 0;
    int diff = 0;
    int long_term_pic_num = 0;
    int long_term_idx = 0;
    int max_long_term_idx_plus1 = 0;
};

enum SliceType { SLICE_P = 0, SLICE_B = 1, SLICE_I = 2, SLICE_SP = 3, SLICE_SI = 4 };

struct SliceHeader {
    int nal_unit_type = 0;
    int nal_ref_idc = 0;
    bool idr = false;
    int first_mb = 0;
    int slice_type = 0;
    int pps_id = 0;
    int frame_num = 0;
    bool field_pic = false;
    bool bottom_field = false;
    int idr_pic_id = 0;
    int poc_lsb = 0;
    int delta_poc_bottom = 0;
    int delta_poc[2] = {0, 0};
    int redundant_pic_cnt = 0;
    bool direct_spatial = false;
    int num_ref_idx[2] = {0, 0};
    bool list_mod[2] = {false, false};
    std::vector<std::pair<int, int>> mods[2];
    int luma_log2_denom = 0;
    int chroma_log2_denom = 0;
    int luma_weight[2][32]{};
    int luma_offset[2][32]{};
    int chroma_weight[2][32][2]{};
    int chroma_offset[2][32][2]{};
    bool no_output_of_prior_pics = false;
    bool long_term_reference = false;
    bool adaptive_marking = false;
    std::vector<Mmco> mmcos;
    int cabac_init_idc = 0;
    int qp = 26;
    int disable_deblock = 0;
    int alpha_offset = 0;
    int beta_offset = 0;
};

enum MbKind : std::uint8_t {
    MB_I4x4,
    MB_I8x8,
    MB_I16x16,
    MB_IPCM,
    MB_P,
    MB_PSKIP,
    MB_B,
    MB_BSKIP,
    MB_BDIRECT,
};

struct MbInfo {
    int slice = -1;
    std::uint8_t kind = MB_I4x4;
    std::uint8_t cbp = 0;
    std::uint8_t chroma_mode = 0;
    std::uint8_t cbf_dc = 0;
    std::uint8_t direct_mask = 0;
    bool intra = false;
    bool skip = false;
    bool t8x8 = false;
    int qp = 0;
    int qpc[2] = {0, 0};
};

struct SliceDeblock {
    int disable = 0;
    int alpha = 0;
    int beta = 0;
};

enum PredFlags { PRED_L0 = 1, PRED_L1 = 2, PRED_BI = 3 };

struct MbWork {
    int x = 0;
    int y = 0;
    int addr = 0;
    int kind = MB_I4x4;
    int mb_type = 0;
    bool intra = false;
    int i16_mode = 0;
    std::int8_t i4_modes[16]{};
    std::int8_t i8_modes[4]{};
    int chroma_mode = 0;
    int part = 0;
    int pred[4]{};
    int sub_type[4]{};
    int sub_shape[4]{};
    bool sub_direct[4]{};
    int ref[2][4]{};
    Mv mvd[2][16];
    int cbp = 0;
    bool t8x8 = false;
    int qp_delta = 0;
    std::uint32_t luma_coded = 0;
    std::uint32_t chroma_coded[2] = {0, 0};
    bool chroma_dc_coded[2] = {false, false};
    bool luma_dc_coded = false;
    std::int32_t luma_dc[16]{};
    std::int32_t chroma_dc[2][4]{};
    std::int32_t coef[16][16]{};
    std::int32_t coef8[4][64]{};
    std::int32_t chroma[2][4][16]{};
    std::uint8_t pcm[384]{};
};

class Decoder {
public:
    Decoder();

    int decode_extradata(const std::vector<std::uint8_t> &extra);
    int decode_packet(const std::uint8_t *data, std::size_t size, std::int64_t pts);
    void finish_pending();
    void flush_output();
    PicPtr pop_output();
    void reset();

    int width() const { return out_width_; }
    int height() const { return out_height_; }
    bool has_size() const { return out_width_ > 0; }
    int sar_num() const { return sps_active_.sar_num; }
    int sar_den() const { return sps_active_.sar_den; }

private:
    int decode_nal(const std::uint8_t *data, std::size_t size, std::int64_t pts);
    int decode_slice(BitReader &br, int nal_type, int nal_ref_idc, std::int64_t pts);
    int parse_slice_header(BitReader &br, SliceHeader &sh, int nal_type, int nal_ref_idc);
    int activate_sps(const Sps &sps);
    int start_picture(const SliceHeader &sh, std::int64_t pts);
    void finish_picture();
    void compute_poc(const SliceHeader &sh, Picture &pic);
    void handle_frame_num_gap(const SliceHeader &sh);
    void mark_references(const SliceHeader &sh);
    void sliding_window();
    void output_ready(const PicPtr &pic, bool flush_before);
    void bump(bool all);
    void prune_dpb();
    PicPtr new_picture();
    int build_ref_lists(const SliceHeader &sh);
    void setup_slice_tables(const SliceHeader &sh);
    void update_dequant();

    int decode_slice_data(BitReader &br);
    int decode_slice_cabac(BitReader &br);
    int decode_slice_cavlc(BitReader &br);

    void init_cabac_contexts();
    int cabac_mb(MbWork &w);
    bool cabac_skip_flag(int addr);
    int cabac_mb_type_i(int ctx_offset, bool prefix_ctx_neighbors);
    int cabac_residual_block(int cat, int ctx_cbf_inc, int max_coeff, std::int32_t *levels);
    int cabac_residual(MbWork &w);
    int cabac_mvd(int comp, int abs_sum);
    int cabac_ref_idx(int list, int bx, int by, const MbWork &w);
    int cbf_ctx_luma(int bx, int by, bool intra_cur, int cat_offset, const MbWork &w);

    int cavlc_mb(MbWork &w, BitReader &br);
    int cavlc_residual(MbWork &w, BitReader &br);
    int cavlc_block(BitReader &br, int nc, int max_coeff, std::int32_t *levels, int &total);
    int cavlc_nc_luma(int bx, int by, const MbWork &w);
    int cavlc_nc_chroma(int plane, int bx, int by);

    void begin_mb(MbWork &w, int addr);
    int finish_mb_parse(MbWork &w);
    void derive_motion(MbWork &w);
    void derive_pskip();
    void derive_direct(MbWork &w, int b8_mask);
    void derive_direct_spatial(MbWork &w, int b8_mask);
    void derive_direct_temporal(MbWork &w, int b8_mask);
    Mv predict_mv(int list, int ref, int bx, int by, int bw, int shape_hint);
    void neighbour_motion(int list, int bx, int by, int cur_z, bool &avail, int &ref, Mv &mv) const;
    void set_motion(int list, int bx, int by, int bw, int bh, int ref, Mv mv);
    void store_mb_info(const MbWork &w);
    void store_mvd(int list, int bx, int by, int bw, int bh, Mv mvd);

    void dequant_block4(std::int32_t *dst, const std::int32_t *levels, int start, int count, int list, int qp);
    void dequant_block8(std::int32_t *dst, const std::int32_t *levels, int list, int qp);
    void luma_dc_transform(MbWork &w, const std::int32_t *levels, int qp, int list);
    void chroma_dc_transform(MbWork &w, int plane, const std::int32_t *levels, int qp, int list);

    void reconstruct(MbWork &w);
    void intra_luma4x4(MbWork &w, int blk);
    void intra_luma8x8(MbWork &w, int b8);
    void intra_luma16x16(MbWork &w);
    void intra_chroma(MbWork &w);
    void inter_pred(MbWork &w);
    void mc_block(int bx, int by, int bw, int bh);
    void add_residual(MbWork &w);

    void deblock_picture();
    void deblock_mb(int mx, int my);

    bool mb_available(int mx, int my) const;
    int z_index(int bx, int by) const { return z_table_[by][bx]; }

    std::array<Sps, 32> sps_list_{};
    std::array<Pps, 256> pps_list_{};
    Sps sps_active_{};
    Pps pps_{};
    bool sps_set_ = false;
    std::array<unsigned, 32> sps_gen_{};
    unsigned active_sps_gen_ = 0;
    std::array<unsigned, 256> pps_gen_{};
    unsigned active_pps_gen_ = 0;
    int nal_length_size_ = 0;
    std::vector<std::uint8_t> rbsp_;

    int mb_width_ = 0;
    int mb_height_ = 0;
    int mb_count_ = 0;
    int w4_ = 0;
    int out_width_ = 0;
    int out_height_ = 0;
    int max_frame_num_ = 16;

    std::vector<PicPtr> dpb_;
    std::deque<PicPtr> output_;
    PicPtr cur_;
    bool pic_open_ = false;
    int pic_mbs_decoded_ = 0;
    int next_uid_ = 1;
    int reorder_depth_ = 0;
    int last_output_poc_ = INT32_MIN;
    bool output_gate_ = false;
    bool have_idr_ = false;

    int prev_poc_msb_ = 0;
    int prev_poc_lsb_ = 0;
    int prev_frame_num_offset_ = 0;
    int prev_frame_num_ = 0;
    int prev_ref_frame_num_ = 0;
    bool prev_pic_mmco5_ = false;
    bool prev_ref_mmco5_ = false;
    bool prev_ref_bottom_field_ = false;
    int prev_ref_top_poc_after_mmco5_ = 0;
    int frame_num_offset_ = 0;
    int poc_msb_ = 0;
    int max_long_term_idx_ = -1;

    SliceHeader sh_{};
    SliceHeader first_sh_{};
    int slice_num_ = 0;
    std::vector<SliceDeblock> slice_deblock_;
    Picture *ref_list_[2][33]{};
    int ref_count_[2] = {0, 0};
    int weight_mode_ = 0;
    int implicit_w_[32][32]{};
    int dist_scale_[32]{};
    bool col_short_term_ = true;

    std::vector<MbInfo> mb_info_;
    std::vector<std::uint8_t> nnz_;
    std::vector<std::uint8_t> nnz_c_[2];
    std::vector<std::uint8_t> nz_deblock_;
    std::vector<std::uint8_t> mvd_abs_[2][2];
    std::vector<std::int8_t> ipred_;

    std::uint8_t scaling4_[6][16]{};
    std::uint8_t scaling8_[6][64]{};
    std::int32_t dq4_[6][52][16]{};
    std::int32_t dq8_[6][52][64]{};
    bool dequant_valid_ = false;

    Cabac cabac_;
    const std::uint8_t *cabac_data_ = nullptr;
    std::size_t cabac_size_ = 0;
    MbWork work_;
    int work_x_ = 0;
    int work_y_ = 0;
    std::uint8_t ctx_[460]{};
    int qp_ = 26;
    int last_qp_delta_ = 0;
    std::size_t rbsp_last_bit_ = 0;

    std::uint8_t z_table_[4][4]{};
};

inline int clip3(int lo, int hi, int v) { return v < lo ? lo : (v > hi ? hi : v); }
inline std::uint8_t clip_pixel(int v) { return static_cast<std::uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v)); }

inline int block_x(int blk) { return ((blk >> 2) & 1) * 2 + (blk & 1); }
inline int block_y(int blk) { return ((blk >> 3) & 1) * 2 + ((blk >> 1) & 1); }

}
