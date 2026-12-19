# nxmpeg

nxmpeg ("Next MPEG") is a self-contained C++20 multimedia framework whose architecture mirrors FFmpeg's library split, written from scratch (it contains no FFmpeg code). A set of small shared libraries provides the core types and registries (codecs, demuxers, filters, devices, scaling, resampling) in the `nx` namespace, while every container demuxer and every decoder is built as an independently loadable plugin module. On macOS, H.264 is decoded through VideoToolbox when hardware decoding is available, with an in-house software decoder as fallback. The repository also contains `nxplayer`, a small macOS player built on the framework.

nxmpeg uses only standard C++20 and system facilities (`dlopen`, plus CoreFoundation, CoreVideo, CoreMedia and VideoToolbox on Apple platforms). It has no third-party dependencies.

## Library mapping

| FFmpeg          | nxmpeg          | Contents |
|-----------------|-----------------|----------|
| `libavutil`     | `libnxutil`     | `Frame`, `Rational`, `Dictionary`, pixel/sample formats, channel layouts, `ERROR_*` codes and `err2str`, logging, plugin loader, hardware contexts (VideoToolbox) |
| `libavcodec`    | `libnxcodec`    | `Codec` registry, `CodecContext`, `Packet`, `CodecParameters`, `Subtitle`, send/receive decode API, VideoToolbox session wrapper |
| `libavformat`   | `libnxformat`   | `InputFormat` registry and probing, `FormatContext`, `Stream`, `IOContext` (file and memory I/O), RIFF helpers |
| `libavfilter`   | `libnxfilter`   | `FilterGraph` with `buffer`/`abuffer`, `buffersink`/`abuffersink`, `null`/`anull`, `scale` and `aresample` filters |
| `libavdevice`   | `libnxdevice`   | `Device` registry and `DeviceContext`; ships `null` (video) and `anull` (audio) output devices |
| `libswscale`    | `libnxscale`    | `ScaleContext`: YUV 4:2:0/4:2:2/4:4:4, NV12, YUYV, gray, PAL8, RGB/BGR input to BGRA or RGBA, bilinear or point |
| `libswresample` | `libnxresample` | `ResampleContext`: sample rate, sample format and channel layout conversion |

Function names follow the FFmpeg originals where practical (`open_input`, `find_stream_info`, `find_best_stream`, `read_frame`, `alloc_context3`, `open2`, `send_packet`, `receive_frame`, `decode_subtitle2`, `hwdevice_ctx_create`, ...).

## Directory layout

```
CMakeLists.txt        build definition (standalone or add_subdirectory)
src/
  libnxutil/          core utilities, plugin loader, hardware contexts
  libnxcodec/         codec registry and decode API
  libnxformat/        demuxer registry, FormatContext, IOContext
  libnxfilter/        filter graph and built-in filters
  libnxdevice/        device registry and null outputs
  libnxscale/         pixel format conversion and scaling
  libnxresample/      audio resampling and conversion
  formats/            container demuxer plugins (avi, bink, mov, wav, mid, srt)
  decoders/           decoder plugins (h264, aac, binkvideo, binkaudio, msvideo1, pcm, midi, subrip)
  cmake/              helper script used by nxmpeg_embed_runtime()
  tools/nxplayer/     macOS player application
  tests/              test executable
```

## Supported formats and codecs

All formats and codecs are plugins. A demuxer or decoder is available only after its plugin has been loaded (see [Plugins](#plugins)).

### Containers (`src/formats`)

| Plugin | Format | Extensions |
|--------|--------|------------|
| `mov`  | QuickTime / ISO base media | `mov`, `mp4`, `m4a`, `m4v`, `m4b`, `3gp`, `3g2`, `mj2`, `f4v`, `ism`, `ismv`, `isma`, `psp`, `avif`, `heic`, `heif` |
| `avi`  | AVI (Audio Video Interleaved) | `avi` |
| `bink` | Bink, revisions f to i | `bik` |
| `wav`  | WAV / WAVE | `wav` |
| `mid`  | Standard MIDI File | `mid`, `midi`, `smf` |
| `srt`  | SubRip subtitles | `srt` |

The demuxers map many more codec tags than there are decoders, so a file can open and expose streams that have no decoder yet.

### Decoders (`src/decoders`)

| Plugin     | Codecs | Notes |
|------------|--------|-------|
| `h264`     | `h264` | VideoToolbox hardware decoding when available; software decoder for 8-bit 4:2:0 progressive streams (CAVLC and CABAC, I/P/B slices). MBAFF, SP/SI slices, multiple slice groups, high bit depth and non-4:2:0 chroma are not supported in software. |
| `aac`      | `aac`  | AAC-LC, from MP4 AudioSpecificConfig or ADTS, up to 8 channels, planar float output |
| `binkvideo` | `binkvideo` | Bink video, revision i, YUV 4:2:0 output. An alpha plane is skipped. |
| `binkaudio` | `binkaudio_rdft`, `binkaudio_dct` | Bink Audio, mono and stereo, planar float output |
| `msvideo1` | `msvideo1` | Microsoft Video 1 (CRAM) |
| `pcm`      | `pcm_u8`, `pcm_s8`, `pcm_s16le`, `pcm_s16be`, `pcm_s24le`, `pcm_s32le`, `pcm_f32le`, `pcm_f64le`, `pcm_alaw`, `pcm_mulaw` | Uncompressed PCM and G.711 |
| `midi`     | `midi` | MIDI synthesizer: DLS wavetable (the `sound_bank` option selects the bank; defaults to the macOS system GS bank) with FM synthesis fallback |
| `subrip`   | `subrip`, `text`, `mov_text` | SubRip, plain UTF-8 and 3GPP timed text subtitles |

## Plugins

Each plugin is a CMake `MODULE` named `lib<library>_<name>.so` (for example `libnxformat_avi.so`, `libnxcodec_h264.so`), written to `NXMPEG_PLUGIN_DIRECTORY`. A plugin links against its host library and registers itself through a static registrar (`InputFormatRegistrar`, `CodecRegistrar`) when it is loaded. Load plugins at startup:

```cpp
#include "libnxutil/plugin.hpp"

int count = nx::load_plugins("/path/to/plugins");   // loads every libnx*_*.so / .dylib in the directory
// or: nx::load_plugin(path, &error_message);
```

`nx::loaded_plugins()` returns the list of loaded files. The `mov`, `h264` and `aac` plugins are built only when their source directories are present.

## Building

Requirements: CMake 3.25 or newer and a C++20 compiler. Building `nxplayer` additionally requires macOS, a Swift compiler with C++ interoperability, and a CMake generator that supports Swift (Ninja or Xcode).

### Standalone

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build
```

Outputs:

- `build/nxmpeg/` - shared libraries (`libnxutil`, `libnxcodec`, `libnxformat`, `libnxscale`, `libnxresample`, `libnxfilter`, `libnxdevice`)
- `build/nxmpeg/plugins/` - plugin modules
- `build/nxplayer/nxplayer.app` - the player (macOS only)

Options:

| Option | Default | Meaning |
|--------|---------|---------|
| `NXMPEG_BUILD_NXPLAYER` | `ON` on Apple platforms when standalone; `ON` as a subproject only if the parent enabled Swift | Build `nxplayer` |
| `NXMPEG_OUTPUT_DIRECTORY` | `${CMAKE_BINARY_DIR}/nxmpeg` | Where the shared libraries are written |
| `NXMPEG_PLUGIN_DIRECTORY` | `${NXMPEG_OUTPUT_DIRECTORY}/plugins` | Where plugin modules are written |
| `NXPLAYER_OUTPUT_DIRECTORY` | `${CMAKE_BINARY_DIR}/nxplayer` | Where `nxplayer.app` is written |

To build only the libraries and plugins: `cmake -S . -B build -DNXMPEG_BUILD_NXPLAYER=OFF`.

### Embedding in another CMake project

```cmake
# Optional: choose output locations before adding the subdirectory.
set(NXMPEG_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/nxmpeg" CACHE PATH "")
set(NXMPEG_BUILD_NXPLAYER OFF CACHE BOOL "")

add_subdirectory(external/nxmpeg)

add_executable(myapp MACOSX_BUNDLE main.cpp)
target_link_libraries(myapp PRIVATE nxformat nxcodec nxutil)   # or ${NXMPEG_LIBRARIES}

# Copy the libraries into Contents/Frameworks and the plugins into
# Contents/PlugIns/nxmpeg of the app bundle after each build.
nxmpeg_embed_runtime(myapp)
```

- The library targets are `nxutil`, `nxcodec`, `nxformat`, `nxscale`, `nxresample`, `nxfilter` and `nxdevice`; `NXMPEG_LIBRARIES` lists all of them. Linking a target adds the `src/` include root and the C++20 requirement.
- The `nxmpeg_plugins` target builds every plugin. Linking the libraries does not build or load plugins; depend on `nxmpeg_plugins` (or use `nxmpeg_embed_runtime`) and call `nx::load_plugins()` on the plugin directory at runtime.
- `nxmpeg_embed_runtime(<target>)` adds the dependency on `nxmpeg_plugins`, copies the runtime into the bundle and adds `@executable_path/../Frameworks` to the target's runpath. In the app, load plugins from the bundle's `PlugIns/nxmpeg` directory.
- Tests are built as a subproject when the parent project enables `BUILD_TESTING`.

## Decoding example

```cpp
#include "libnxcodec/nxcodec.hpp"
#include "libnxformat/nxformat.hpp"
#include "libnxutil/error.hpp"
#include "libnxutil/plugin.hpp"

int decode_video(const std::string &path, const std::string &plugin_dir) {
    nx::load_plugins(plugin_dir);

    std::unique_ptr<nx::FormatContext> fmt;
    int ret = nx::FormatContext::open_input(fmt, path);
    if (ret < 0) return ret;
    fmt->find_stream_info();

    const int index = fmt->find_best_stream(nx::MediaType::VIDEO);
    if (index < 0) return index;
    const nx::Stream &st = *fmt->streams[index];

    const nx::Codec *codec = nx::find_decoder(st.codecpar.codec_id);
    if (codec == nullptr) return nx::ERROR_DECODER_NOT_FOUND;
    auto dec = nx::CodecContext::alloc_context3(codec);
    nx::parameters_to_context(*dec, st.codecpar);
    dec->pkt_timebase = st.time_base;
    if ((ret = dec->open2()) < 0) return ret;

    nx::Packet pkt;
    nx::Frame frame;
    auto drain = [&] {
        while ((ret = dec->receive_frame(frame)) >= 0) {
            // use frame.data / frame.linesize / frame.pts ...
        }
        return ret == nx::ERROR_EAGAIN || ret == nx::ERROR_EOF ? 0 : ret;
    };
    while (fmt->read_frame(pkt) >= 0) {
        if (pkt.stream_index != index) continue;
        if ((ret = dec->send_packet(&pkt)) < 0) return ret;
        if ((ret = drain()) < 0) return ret;
    }
    dec->send_packet(nullptr);   // enter draining mode
    return drain();
}
```

Errors are negative integers; `nx::err2str(code)` returns a description. Subtitle streams use `CodecContext::decode_subtitle2()` instead of `receive_frame()`. `IOContext::from_memory()` together with the `open_input()` overload that takes an `IOContext` demuxes from a memory buffer.

## Hardware decoding

Hardware support is exposed through `CodecHWConfig` entries on a `Codec` and the `HWDeviceContext` / `HWFramesContext` types. The H.264 decoder advertises a VideoToolbox configuration:

```cpp
for (int i = 0; const nx::CodecHWConfig *cfg = nx::codec_get_hw_config(codec, i); ++i) {
    std::shared_ptr<nx::HWDeviceContext> device;
    if ((cfg->methods & nx::CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) &&
        nx::hwdevice_ctx_create(device, cfg->device_type) >= 0) {
        dec->hw_device_ctx = device;
        dec->hw_frames_ctx = nx::hwframe_ctx_alloc(device);   // optional: set sw_format (default NV12)
        break;
    }
}
dec->open2();
```

When a VideoToolbox device is attached and the system reports hardware H.264 support, frames are produced as `PixelFormat::VIDEOTOOLBOX` with the decoded surface in `Frame::hw_surface`; `nx::hwframe_transfer_data()` copies such a frame to system memory. If the hardware session fails or does not confirm output, the decoder switches to the software path, replaying the buffered packets, and continues with `YUV420P` frames. Without a device context, or on non-Apple platforms (where the VideoToolbox code is stubbed out), decoding is software only.

## nxplayer

`src/tools/nxplayer` is a macOS application (Swift UI on top of a C++ playback core) that plays files through nxmpeg:

- Opens files from the command line, the File menu, Finder, or by drag and drop onto the window.
- Demuxes on a background thread; decodes video with VideoToolbox when available (CPU fallback), converts frames with `libnxscale`, and renders them with Metal (Core Animation fallback).
- Resamples audio with `libnxresample` to 48 kHz stereo float and plays it through AVAudioEngine.
- Shows subtitle streams from the container and external `.srt` files (File > Add Subtitles, or drop an `.srt` onto the window).
- On-screen position display, stream information overlay, seeking, pause and full screen.
- Key bindings are read from `share/etc/config_nxmpeg.yaml` (copied into the bundle's `Resources/share`), using mplayer-style `input.conf` commands: `seek <seconds>`, `pause`, `sub_visibility`, `osd_info`, `vo_fullscreen`, `quit`. The YAML, JSON and UTF-8 helpers it uses are part of the source tree.

The app bundle is self-contained: `nxmpeg_embed_runtime(nxplayer)` places the libraries in `Contents/Frameworks` and the plugins in `Contents/PlugIns/nxmpeg`, which the app loads at launch.

## Tests

`src/tests/nxmpeg_tests.cpp` builds the `nxmpeg_tests` executable, registered with CTest as `nxmpeg.core`. It loads the plugins from `NXMPEG_PLUGIN_DIRECTORY`, checks that they register, and exercises WAV, SRT and MIDI demuxing and decoding, resampling, MS Video 1 decoding, and the filter graph using inputs generated in memory. Any file paths passed on the command line are additionally demuxed and decoded end to end:

```sh
ctest --test-dir build
./build/nxmpeg_tests sample.mp4 sample.avi
```

`src/tests/bink_tests.cpp` (`nxmpeg.bink`) builds a small Bink movie in memory and checks every block type, both sound transforms, seeking and damaged input. `src/tests/bink_files_tests.cpp` (`nxmpeg.bink_files`) decodes every `.bik` movie of a folder from start to end; without a folder it returns 77 and CTest reports it as skipped:

```sh
./build/nxmpeg_bink_files_tests /path/to/movies
```
