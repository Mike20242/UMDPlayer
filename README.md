# UMDPlayer

An experimental **PSP UMD Video** player for Android built using [psprecomp](https://github.com/sp00nznet/psprecomp), powered by a zero-dependency C11 UMD Video parser/demuxer.

---

## Features

- **Zero-dependency C11 UMD Video core** (`include/psprecomp/umd_video.h`, `src/umd_video.c`)
  - 64-bit-safe ISO9660 reader (`umd_disc_open` / `umd_disc_open_fd`), **ISO extractor** (`umd_extract_iso_fd`), and **extracted-folder loader** (`umd_disc_open_dir`).
  - Parses `UMD_DATA.BIN` (catalog ID & disc type), `PARAM.SFO` (UTF-8 Japanese/English titles, firmware version, parental level), `ICON0.PNG`, and `PIC1.PNG`.
  - Parses `PLAYLIST.UMD` (`UMDV0088`) — all playlists, clip references, 90 kHz in/out timestamps, and chapter marks.
  - Parses `CLIPINF/*.CLP` (`CLPI0088`) — video/audio/subtitle descriptors with ISO 639-1 language codes and full **EP keyframe seek maps**.
  - Extracts embedded PNG menu textures and `tex_*` labels from `RESOURCE/*.RCO` (`\0PRF`).
  - Streaming MPEG-PS (`STREAM/*.MPS`) demuxer: H.264 video (`0xE0`), ATRAC3+ audio (`0xBD/0x00..` with `0x0F 0xD0` header parsing), and embedded **PNG subtitle overlays** (`0xBD/0x80..` with multi-packet reassembly, display duration, and coordinates).
- **Android App (`android/`, `com.psprecomp.umdplayer`, `arm64-v8a`)**
  - Landscape-only (`sensorLandscape`) with immersive sticky fullscreen hiding status and navigation bars.
  - Apple TV-style landscape home screen with full-bleed `PIC1.PNG` artwork, bold hero title, and a floating glass dock with three tiles: **Import ISO**, **Play Movie**, and **Library** (**Play Movie** and **Library** stay greyed out until at least one ISO is imported).
  - Streaming-service-style **Library** shelf showing extracted disc posters and titles; **hold (long-press)** any title to permanently delete it or keep it.
  - Validates imported ISOs and rejects PSP game/invalid ISOs with `"Hey! That's not the correct ISO! Try again!"`.
  - Extracts imported UMD Video contents into `/sdcard/UMDPlayer/<catalog_id>/` (internal shared storage, requires All files access on Android 11+) with a live progress indicator, and remembers extracted discs automatically across app restarts.
  - Plays directly from the extracted local `STREAM/*.MPS` files for fast, smooth I/O.
  - Hardware-accelerated H.264 decoding via `MediaCodec` (`SurfaceView`) with realtime priority, accurate PES PTS tracking across B-frames and multi-pack access units, and a 4-thread pipeline (`UMDDemux`, `UMDAudio`, `UMDVideoIn`, `UMDVideoOut`) synced to the `AudioTrack` hardware clock.
  - Uses a minimal standalone LGPL `arm64-v8a` `libavcodec_atrac3p.so` (built by `android/scripts/build_ffmpeg_atrac3p.sh`) for ATRAC3+ audio and Android's `BitmapFactory` for PNG artwork and live subtitle overlays.
- **CLI Disc Inspector** (`tools/allegrexrecomp/`)
  - `allegrexrecomp info <file.iso>` detects `/UMD_VIDEO/` discs and prints disc ID, title, RCO PNG count, stream descriptors/languages/EP keyframe counts, and all playlists with durations.

## Tested Disc

Verified format parsing against a personal dump of **Tom & Jerry Volume 1 (Japan)** (`NFPA-64829` — `トム&ジェリー Vol.1`, `1.74 GB` ISO):
- `00001.MPS`: 720×480 H.264 (SAR 10:11), `ATRAC3+:ja`, `ATRAC3+:en`, `SUB:ja`, `SUB:en`, `SUB:ja`, 4,059 EP keyframes
- 19 playlists (`3_Main` 95:48.74, `6_Ep1`–`19_Ep14`, `4_tokuten` 0:53.05, `2_Pre` 0:25.02, `5_Still` 0:04.00)
- `JA100000.RCO`: 64 embedded PNG menu textures

## Quick Start

See [docs/BUILDING.md](docs/BUILDING.md) for prerequisites and full instructions.

### Android (`arm64-v8a`)

```bash
# 1. Build the minimal LGPL ATRAC3+ decoder (requires Android NDK)
bash android/scripts/build_ffmpeg_atrac3p.sh

# 2. Build and install the debug APK
gradle -p android assembleDebug
adb install -r android/app/build/outputs/apk/debug/app-debug.apk
```

### Core Library, CLI & Unit Tests

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure

./build/tools/allegrexrecomp/allegrexrecomp info "path/to/disc.iso"
```

## Documentation

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — Core library, ISO extractor, and Android 4-thread playback pipeline
- [docs/UMD_VIDEO_FORMAT.md](docs/UMD_VIDEO_FORMAT.md) — Reverse-engineered UMD Video binary structures
- [docs/BUILDING.md](docs/BUILDING.md) — Prerequisites and build steps

## Credits & Legal

- Built on top of **[psprecomp](https://github.com/sp00nznet/psprecomp)** (MIT License — see [LICENSE](LICENSE)).
- The core library and recompiler toolkit remain MIT-licensed with zero external dependencies. The optional Android ATRAC3+ shared library (`libavcodec_atrac3p.so`) is built separately from FFmpeg (LGPL-2.1+) and is not committed to this repository.
- **No copyrighted disc images, artwork, firmware, or decryption keys are included.** Use dumps made from your own discs.
