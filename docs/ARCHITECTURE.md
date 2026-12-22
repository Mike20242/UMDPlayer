# Architecture

UMDPlayer keeps all UMD Video / UMD Music container parsing, extraction, and MPEG-PS demuxing in a single zero-dependency C11 module shared by the CLI and the Android app.

```text
                         ┌─────────────────────────────────────┐
   UMD Video/Music .iso ─►  src/umd_video.c  (pure C11, MIT)   │
   or extracted dir      │  ISO9660 · SFO · UMDV0088 · CLPI    │
                         │  UMD_VIDEO & UMD_AUDIO · MUSIC_VIDEO│
                         │  RCO (\0PRF) PNGs · Extractor       │
                         │  Direct & ISO .MPS demuxer          │
                         └──────────┬──────────────────┬───────┘
                                    │                  │
                      ┌─────────────┘                  └──────────────┐
                      ▼                                               ▼
            tools/allegrexrecomp/                                 android/
            `allegrexrecomp info`                            Android UMDPlayer
            CLI disc inspector                     JNI + Rust + MediaCodec + AudioTrack
```

## 1. Core Library (`include/psprecomp/umd_video.h`, `src/umd_video.c`)

- Compiled into the `psprecomp` static library for desktop tests/CLI and directly into `libumdplayer_jni.so` on Android.
- Uses 64-bit offsets (`fseeko` / `_FILE_OFFSET_BITS 64`) and a **1 MB read-ahead buffer** (`read_buf_cap = 512` sectors).
- Detects **UMD Music** (`umd_disc.is_audio_disc = 1`) automatically when a disc uses `/UMD_AUDIO/` **or** sets `PARAM.SFO` `MUSIC_VIDEO != 0` (such as Korean UMD Music disc `UMKA-10003` — *History of BoA*).
- Supports three open modes:
  - `umd_disc_open(iso_path, ...)` — open an `.iso` file by path
  - `umd_disc_open_fd(fd, ...)` — open an `.iso` from a POSIX file descriptor (Android SAF)
  - `umd_disc_open_dir(dir_path, ...)` — open an extracted `UMDPlayer/<catalog_id>/` directory directly (fastest playback I/O)
- Includes `umd_extract_iso_fd(fd, dest_root, catalog_out, progress_cb, ...)`: validates that the ISO contains `/UMD_VIDEO/` or `/UMD_AUDIO/` with `.MPS` streams, extracts `/UMD_DATA.BIN` and the matched media folder into `<dest_root>/<catalog_id>/`, and reports byte progress.

## 2. Pure-Rust `#![no_std]` Modules (`android/app/src/main/rust/`)

Compiled directly by `rustc --edition=2024 --crate-type staticlib -C opt-level=3 -C panic=abort -C lto=yes` into `libumd_rust.a` and linked into `libumdplayer_jni.so` with `--gc-sections` and 16 KB page alignment:
- `lib.rs` — crate root with a single `#[panic_handler]`.
- `psp_compat.rs` — shared math and `rust-psp`-inspired helpers (`wheel()`, `Vertex`, sine/envelope/limiter).
- `umd_splash.rs` — 480×272 RGBA8888 startup animation renderer (`umd_splash_render`) and procedural 48 kHz stereo startup chime synthesizer (`umd_splash_synth_audio`).
- `umd_easter_egg.rs` — 10-tap **UMDPlayer** badge fanfare synthesizer (`umd_easter_egg_fanfare`) and rainbow wheel color helper (`umd_easter_egg_color`).

## 3. Android App (`android/`)

- **Zero AndroidX/Maven UI dependencies**: pure `android.app.Activity`, `SurfaceView`, `SeekBar`, `BitmapFactory`, `MediaCodec`, and `AudioTrack`.
- **Orientation & Fullscreen**: both `MainActivity` and `PlayerActivity` are locked to `sensorLandscape` and call `UiUtil.hideSystemBars()` (API 30+ `WindowInsetsController`, immersive sticky fallback on API 26–29) with short-edges cutout mode.
- **Persistent Library**: extracted discs live in `/sdcard/UMDPlayer/<catalog_id>/` (via `MANAGE_EXTERNAL_STORAGE` on Android 11+) and are auto-discovered on startup.
- **Main Screen (`MainActivity.java`)**: Apple TV-style landscape home screen with full-bleed `PIC1.PNG` artwork, bold upper-left hero title, top-right **Episodes / Tracks / Disc Menu**, **About**, and **UMDPlayer** (10-tap fanfare) pills, and a floating frosted-glass dock holding **Import ISO**, **Play Movie** / **Play Music**, and **Library**.
- **Categorized Library Screen**: vertically scrollable streaming-style view with two horizontal 16:9 poster shelves — **UMD Video** and **UMD Music** (Korean & Japanese UMD Music discs); tap any card to load it and jump back to Home, or long-press to delete/keep it.
- **Loopable `SND0.AT3` Background Audio**: decoded once natively (`UmdNative.decodeSnd0At3`) via `libavcodec_atrac3p.so`, trimmed to `smpl` loop points (or `fact` delay/length fallback), and looped gaplessly via `AudioTrack` `MODE_STATIC` + `setLoopPoints(0, frameCount, -1)` while the disc is active on the Home screen.
- **Native JNI bridge (`umdplayer_jni.c`)**:
  - Frames raw H.264 `0xE0` streams into Annex-B access units on AUD (`00 00 00 01 09`) boundaries with an **exact `(es_offset, pts_90k)` PES PTS queue** and auto-calibrated `ticks_per_aud` (handling both PAFF `1501.5` and progressive `3003.0`).
  - Uses O(N) incremental AUD scanning (`g_es_scan_pos`) and zero-allocation `nextPacketDirect(ByteBuffer, long[])` transfers.
  - Decodes ATRAC3+ audio (both `.MPS` packets and RIFF/WAVE `SND0.AT3`) via the standalone minimal LGPL `libavcodec_atrac3p.so`.
- **4-Thread Playback Pipeline (`PlayerActivity.java`)**:
  1. `UMDDemux`: fills bounded video/audio queues (`ArrayBlockingQueue`), handles EP-map seeks and track switches, and offloads PNG subtitle decoding to a background executor.
  2. `UMDAudio`: writes PCM to `AudioTrack` and drives the master playback clock via `getPlaybackHeadPosition()`.
  3. `UMDVideoIn`: feeds H.264 access units continuously into hardware `MediaCodec` (configured with realtime `KEY_PRIORITY = 0` and `KEY_OPERATING_RATE = 60`).
  4. `UMDVideoOut`: paces decoded frames against the hardware `AudioTrack` clock using timestamped `releaseOutputBuffer(outIdx, renderTimeNs)` and drops late frames (>80 ms behind) to stay locked in sync.
- **Sequential Queue Playback**: supports multi-clip Intent queues (`seqClipIdx`, `seqStartSec`, `seqEndSec`, `seqLabels`, `seqWidescreen`) so **Play Movie** / **Play Music** advances seamlessly across disc sequences.
