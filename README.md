# UMDPlayer

An experimental **PSP UMD Video & UMD Music** player for Android built using [psprecomp](https://github.com/sp00nznet/psprecomp), powered by a zero-dependency C11 container parser/demuxer and pure-Rust startup effects.

---

## Screenshots

*Captured from personal testing on Android:*

### Home Screen

![Home screen showing トム&ジェリー Vol.1 artwork, top-right controls, and floating glass dock](screenshots/main_screen.jpg)

Full-bleed `PIC1.PNG` background artwork, title metadata, top-right **Episodes**, **About**, and **UMDPlayer** pills, and the floating glass dock (**Import ISO**, **Play Movie**, **Library**).

### Library

![Library screen showing categorized UMD Video and UMD Music shelves](screenshots/library_screen.jpg)

Categorized **UMD Video** and **UMD Music** shelves with catalog badges, selection indicator, **+ Import ISO**, and `Tap to select • Hold to delete`.

### Episodes & Disc Menu

![Episodes screen showing mapped episode list with durations and Audio & Subs / RCO Art tabs](screenshots/playlist_screen.jpg)

Mapped episode list with durations alongside the **Audio & Subs** and **RCO Art** tabs.

## Features

- **Zero-dependency C11 UMD Video / UMD Music core** (`include/psprecomp/umd_video.h`, `src/umd_video.c`)
  - 64-bit-safe ISO9660 reader (`umd_disc_open` / `umd_disc_open_fd`), **ISO extractor** (`umd_extract_iso_fd`), and **extracted-folder loader** (`umd_disc_open_dir`).
  - Supports both **UMD Video** (`/UMD_VIDEO/`) and **UMD Music** (`/UMD_AUDIO/` as well as `/UMD_VIDEO/` discs flagged with `PARAM.SFO` `MUSIC_VIDEO = 1`).
  - Parses `UMD_DATA.BIN` (catalog ID & disc type), `PARAM.SFO` (UTF-8 titles, firmware version, parental level, `MUSIC_VIDEO` flag), `ICON0.PNG`, and `PIC1.PNG`.
  - Parses `PLAYLIST.UMD` (`UMDV0088`) — all playlists, clip references, 90 kHz in/out timestamps, and chapter marks.
  - Parses `CLIPINF/*.CLP` (`CLPI0088`) — video/audio/subtitle descriptors with ISO 639-1 language codes and full **EP keyframe seek maps**.
  - Extracts embedded PNG menu textures and `tex_*` labels from `RESOURCE/*.RCO` (`\0PRF`).
  - Streaming MPEG-PS (`STREAM/*.MPS`) demuxer: H.264 video (`0xE0`), ATRAC3+ audio (`0xBD/0x00..` with `0x0F 0xD0` header parsing), and embedded **PNG subtitle overlays** (`0xBD/0x80..` with multi-packet continuation reassembly, display duration, and coordinates).
- **Android App (`android/`, `com.psprecomp.umdplayer`, `arm64-v8a`)**
  - Landscape-only (`sensorLandscape`) with immersive sticky fullscreen hiding status and navigation bars.
  - Pure-Rust `#![no_std]` startup sequence (`android/app/src/main/rust/`): PSP-inspired 3D boot animation and procedurally synthesized stereo startup chime on cold launch (tap or Back to skip), plus a hidden 10-tap fanfare easter egg on the **UMDPlayer** badge.
  - Apple TV-style landscape home screen with full-bleed `PIC1.PNG` artwork, bold hero title, top-right **Episodes / Tracks / Disc Menu**, **About**, and **UMDPlayer** pills, and a floating glass dock (**Import ISO**, **Play Movie** / **Play Music**, **Library**).
  - Categorized streaming-style **Library** with separate **UMD Video** and **UMD Music** horizontal 16:9 poster shelves; tap any title to select it and return to Home, or **hold (long-press)** to delete/keep it.
  - Validates imported ISOs and rejects PSP game/invalid ISOs with `"Hey! That's not the correct ISO! Try again!"`.
  - Extracts imported discs into `/sdcard/UMDPlayer/<catalog_id>/` (internal shared storage, requires All files access on Android 11+) with live progress, and auto-discovers them across restarts.
  - Decodes and gaplessly loops `SND0.AT3` background audio (using `smpl`/`fact` loop points via `libavcodec_atrac3p.so`) when a selected disc includes it.
  - Sequential **Play Movie** / **Play Music** playback queues seamlessly advance across clips without returning to the menu; single-track/no-subtitle clips automatically hide `Audio`, `Sub`, and `Audio & Subs` controls.
  - Hardware-accelerated H.264 decoding via `MediaCodec` (`SurfaceView`) with realtime priority, auto-calibrated PAFF/progressive PES PTS tracking, and a 4-thread pipeline (`UMDDemux`, `UMDAudio`, `UMDVideoIn`, `UMDVideoOut`) synced to the `AudioTrack` hardware clock.
  - Time-synced PNG subtitle overlays rendered inside the active video rect.
- **CLI Disc Inspector** (`tools/allegrexrecomp/`)
  - `allegrexrecomp info <file.iso>` detects `/UMD_VIDEO/` discs and prints disc ID, title, RCO PNG count, stream descriptors/languages/EP keyframe counts, and all playlists with durations.

## Tested Discs

| Title | ID / Folder | Type | Highlights |
| --- | --- | --- | --- |
| **Tom & Jerry Volume 1 (Japan)** (`トム&ジェリー Vol.1`) | `NFPA-64829` | UMD Video | 720×480 PAFF H.264, `ATRAC3+` (`ja`, `en`), 2 PNG sub tracks (`en`, `ja`; duplicate first `ja` hidden), 14 mapped episodes, `JA100000.RCO` (64 PNGs) |
| **SpongeBob SquarePants Season 1 Volume 1** | `Sponge_Bob` | UMD Video | 10 mapped episodes (`Reef Blower`–`Home Sweet Pineapple`), gapless looping `SND0.AT3` (`44.1 kHz` stereo, `smpl` loop) |
| **Hannah Montana Bonus Content** *(experimental)* | `HannahMontana` | UMD Video | 3 mapped episodes, single-track/no-sub UI cleanup, `EN100000.RCO` |
| **History of BoA (Korea)** | `UMKA-10003` | UMD Music | `PARAM.SFO` `MUSIC_VIDEO = 1`, Korean audio (`ko`) + English subs (`en`), 6 main tracks (Parts 1 & 2, Special Features, Intro/Credits) |

## Quick Start

See [docs/BUILDING.md](docs/BUILDING.md) for prerequisites and full instructions.

### Android (`arm64-v8a`)

```bash
# 1. Build the minimal LGPL ATRAC3+ decoder (requires Android NDK)
bash android/scripts/build_ffmpeg_atrac3p.sh

# 2. Build and install the debug APK (requires rustc with aarch64-linux-android)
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

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — Core library, UMD Music detection, Rust effects, `SND0.AT3`, and Android 4-thread playback pipeline
- [docs/UMD_VIDEO_FORMAT.md](docs/UMD_VIDEO_FORMAT.md) — Reverse-engineered UMD Video / UMD Music binary structures
- [docs/BUILDING.md](docs/BUILDING.md) — Prerequisites and build steps

## Credits & Legal

- Built on top of **[psprecomp](https://github.com/sp00nznet/psprecomp)** (MIT License — see [LICENSE](LICENSE)).
- Startup animation/color wheel helpers adapt concepts from **[AndrewAltimit/rust-psp](https://github.com/AndrewAltimit/rust-psp)** examples in `android/app/src/main/rust/`.
- The core library and recompiler toolkit remain MIT-licensed with zero external dependencies. The optional Android ATRAC3+ shared library (`libavcodec_atrac3p.so`) is built separately from FFmpeg (LGPL-2.1+) and is not committed to this repository.
- **No copyrighted disc images, artwork, firmware, or decryption keys are included.** Use dumps made from your own discs.
