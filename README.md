# UMDPlayer

An experimental **PSP UMD Video** player and parser built using [psprecomp](https://github.com/sp00nznet/psprecomp), featuring a zero-dependency C11 UMD Video core, a native Linux GUI player, and an experimental landscape-only Android port.

---

## Features

- **Zero-dependency C11 UMD Video core** (`include/psprecomp/umd_video.h`, `src/umd_video.c`)
  - 64-bit-safe ISO9660 reader with direct file-path and POSIX `fd` streaming (`umd_disc_open` / `umd_disc_open_fd`) — streams 1.7 GB+ ISOs directly with no extraction or copying.
  - Parses `UMD_DATA.BIN`, `PARAM.SFO` (UTF-8 Japanese/English titles, firmware version, parental level), `ICON0.PNG`, and `PIC1.PNG`.
  - Parses `PLAYLIST.UMD` (`UMDV0088`) — all playlists, clip references, 90 kHz in/out timestamps, and chapter marks.
  - Parses `CLIPINF/*.CLP` (`CLPI0088`) — video/audio/subtitle descriptors with ISO 639-1 language codes and full **EP keyframe seek maps**.
  - Extracts embedded PNG menu textures and `tex_*` labels from `RESOURCE/*.RCO` (`\0PRF`).
  - Streaming MPEG-PS (`STREAM/*.MPS`) demuxer: H.264 video (`0xE0`), ATRAC3+ audio (`0xBD/0x00..` with `0x0F 0xD0` header parsing), and embedded **PNG subtitle overlays** (`0xBD/0x80..` with multi-packet reassembly, display duration, and coordinates).
- **Linux GUI Player** (`tools/umdplayer/`, target `psprecomp-umdplayer`)
  - Built with **SDL3**, **FFmpeg** (`libavcodec`, `libavutil`, `libswscale`, `libswresample`), and **FreeType2 + Fontconfig** (UTF-8 + Japanese CJK support).
  - Starts on an ISO import screen (native file dialog + drag-and-drop), then opens a disc menu with `PIC1.PNG`/`ICON0.PNG`, **Playlists**, **Episodes / Chapters**, **Audio & Subtitles**, and **Menu Art (RCO)** tabs.
  - Decodes 720×480 H.264 (respecting stream SAR 10:11 / 40:33), 48 kHz stereo ATRAC3+ audio, and alpha-blended PNG subtitles with EP-map scrub-bar seeking.
- **Experimental Android Port** (`android/`, package `com.psprecomp.umdplayer`, `arm64-v8a`)
  - Landscape-only (`sensorLandscape`) with immersive sticky fullscreen hiding status and navigation bars.
  - Opens UMD Video ISOs directly from Storage Access Framework (`ACTION_OPEN_DOCUMENT`) via detached POSIX `fd`.
  - Hardware-accelerated H.264 decoding via `MediaCodec` (`SurfaceView`) split cleanly across 4 dedicated threads (`UMDDemux`, `UMDAudio`, `UMDVideoIn`, `UMDVideoOut`) with a zero-allocation `DirectByteBuffer` JNI transfer, 1 MB ISO read-ahead, and `AudioTrack` playback-head clock sync.
  - Uses a minimal standalone LGPL `arm64-v8a` `libavcodec_atrac3p.so` (built by `android/scripts/build_ffmpeg_atrac3p.sh`) for ATRAC3+ audio and Android's `BitmapFactory` for PNG artwork and live subtitle overlays.
- **CLI Inspection** (`tools/allegrexrecomp/`)
  - `allegrexrecomp info <file.iso>` detects `/UMD_VIDEO/` discs and prints disc ID, title, RCO PNG count, stream descriptors/languages/EP keyframe counts, and all playlists with durations.

## Tested Disc

Verified against a personal dump of **Tom & Jerry Volume 1 (Japan)** (`NFPA-64829` — `トム&ジェリー Vol.1`, `1.74 GB` ISO):
- `00001.MPS`: 720×480 H.264 (SAR 10:11), `ATRAC3+:ja`, `ATRAC3+:en`, `SUB:ja`, `SUB:en`, `SUB:ja`, 4,059 EP keyframes
- 19 playlists (`3_Main` 95:48.74, `6_Ep1`–`19_Ep14`, `4_tokuten` 0:53.05, `2_Pre` 0:25.02, `5_Still` 0:04.00)
- `JA100000.RCO`: 64 embedded PNG menu textures

## Quick Start

See [docs/BUILDING.md](docs/BUILDING.md) for full Linux and Android build instructions.

### Linux (core + CLI + GUI player)

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure

# Launch GUI (opens the ISO import screen)
./build/tools/umdplayer/psprecomp-umdplayer

# Inspect a UMD Video ISO from the CLI
./build/tools/allegrexrecomp/allegrexrecomp info "path/to/disc.iso"
```

### Android (experimental, `arm64-v8a`)

```bash
# 1. Build the minimal LGPL ATRAC3+ decoder (requires Android NDK)
bash android/scripts/build_ffmpeg_atrac3p.sh

# 2. Build the debug APK
gradle -p android assembleDebug
```

## Documentation

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — Core library, Linux player, and Android 4-thread pipeline
- [docs/UMD_VIDEO_FORMAT.md](docs/UMD_VIDEO_FORMAT.md) — Reverse-engineered UMD Video binary structures
- [docs/BUILDING.md](docs/BUILDING.md) — Prerequisites and build steps for Linux and Android

## Keyboard Shortcuts (Linux Player)

| Key | Action |
|---|---|
| `Space` | Play / Pause |
| `←` / `→` | Seek −10s / +10s |
| `[` / `]` | Previous / Next playlist or episode |
| `A` | Cycle audio track |
| `S` | Cycle subtitle track (`Off` / tracks) |
| `F` | Toggle fullscreen |
| `M` / `Esc` | Return to disc menu |
| `O` | Open another ISO |

## Current Limitations

- Compiled `VSMX` menu bytecode inside `.RCO` archives is not executed yet; navigation is built directly from `PLAYLIST.UMD` and `CLIPINF/*.CLP`, while extracted RCO PNGs can be browsed in the **RCO Art** tab.
- Android currently builds for `arm64-v8a` only (the decoder script can be extended for other ABIs).

## Credits & Legal

- Built on top of **[psprecomp](https://github.com/sp00nznet/psprecomp)** (MIT License — see [LICENSE](LICENSE)).
- The core library and recompiler toolkit remain MIT-licensed with zero external dependencies. The optional Android ATRAC3+ shared library (`libavcodec_atrac3p.so`) is built separately from FFmpeg (LGPL-2.1+) and is not committed to this repository.
- **No copyrighted disc images, artwork, firmware, or decryption keys are included.** Use dumps made from your own discs.
