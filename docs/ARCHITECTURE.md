# Architecture

UMDPlayer keeps all UMD Video container parsing, extraction, and MPEG-PS demuxing in a single zero-dependency C11 module shared by the CLI and the Android app.

```text
                         ┌─────────────────────────────────────┐
   UMD Video .iso ──────►│  src/umd_video.c  (pure C11, MIT)   │
   or extracted dir      │  ISO9660 · SFO · UMDV0088 · CLPI    │
                         │  RCO (\0PRF) PNGs · Extractor       │
                         │  Direct & ISO .MPS demuxer          │
                         └──────────┬──────────────────┬───────┘
                                    │                  │
                      ┌─────────────┘                  └──────────────┐
                      ▼                                               ▼
            tools/allegrexrecomp/                                 android/
            `allegrexrecomp info`                            Android UMDPlayer
            CLI disc inspector                     JNI + MediaCodec + AudioTrack
```

## 1. Core Library (`include/psprecomp/umd_video.h`, `src/umd_video.c`)

- Compiled into the `psprecomp` static library for desktop tests/CLI and directly into `libumdplayer_jni.so` on Android.
- Uses 64-bit offsets (`fseeko` / `_FILE_OFFSET_BITS 64`) and a **1 MB read-ahead buffer** (`read_buf_cap = 512` sectors).
- Supports three open modes:
  - `umd_disc_open(iso_path, ...)` — open an `.iso` file by path
  - `umd_disc_open_fd(fd, ...)` — open an `.iso` from a POSIX file descriptor (Android SAF)
  - `umd_disc_open_dir(dir_path, ...)` — open an extracted `UMDPlayer/<catalog_id>/` directory directly (fastest playback I/O)
- Includes `umd_extract_iso_fd(fd, dest_root, catalog_out, progress_cb, ...)`: validates that the ISO contains `/UMD_VIDEO/`, extracts `/UMD_DATA.BIN` and `/UMD_VIDEO/**` into `<dest_root>/<catalog_id>/`, and reports byte progress.

## 2. Android App (`android/`)

- **Zero AndroidX/Maven UI dependencies**: pure `android.app.Activity`, `SurfaceView`, `SeekBar`, `BitmapFactory`, `MediaCodec`, and `AudioTrack`.
- **Orientation & Fullscreen**: both `MainActivity` and `PlayerActivity` are locked to `sensorLandscape` and call `UiUtil.hideSystemBars()` (API 30+ `WindowInsetsController`, immersive sticky fallback on API 26–29) with short-edges cutout mode.
- **Persistent Library**: extracted discs live in `/sdcard/UMDPlayer/<catalog_id>/` (via `MANAGE_EXTERNAL_STORAGE` on Android 11+) and are auto-discovered on startup.
- **Main Screen (`MainActivity.java`)**: Apple TV-style landscape home screen with full-bleed `PIC1.PNG` artwork, bold upper-left hero title, and a floating frosted-glass dock holding **Import ISO**, **Play Movie**, and **Library** (**Play Movie** and **Library** remain disabled until a disc exists in `/sdcard/UMDPlayer/`).
- **Library Screen**: streaming-service-style horizontal 16:9 poster shelf reading each extracted disc's `PARAM.SFO` title and `PIC1.PNG`/`ICON0.PNG` artwork; tap to open the disc menu or long-press to confirm deleting/keeping the extracted disc.
- **Native JNI bridge (`umdplayer_jni.c`)**:
  - Frames raw H.264 `0xE0` streams into Annex-B access units on AUD (`00 00 00 01 09`) boundaries with an **exact `(es_offset, pts_90k)` PES PTS queue** so B-frame and multi-pack access units preserve true presentation timestamps.
  - Uses O(N) incremental AUD scanning (`g_es_scan_pos`) and zero-allocation `nextPacketDirect(ByteBuffer, long[])` transfers.
  - Decodes ATRAC3+ audio via the standalone minimal LGPL `libavcodec_atrac3p.so` directly to interleaved 16-bit stereo PCM.
- **4-Thread Playback Pipeline (`PlayerActivity.java`)**:
  1. `UMDDemux`: fills bounded video/audio queues (`ArrayBlockingQueue<>(96)`), handles EP-map seeks and track switches, and offloads PNG subtitle decoding to a background executor.
  2. `UMDAudio`: writes PCM to `AudioTrack` (~200 ms buffer) and drives the master playback clock via `getPlaybackHeadPosition()`.
  3. `UMDVideoIn`: feeds H.264 access units continuously into hardware `MediaCodec` (configured with realtime `KEY_PRIORITY = 0` and `KEY_OPERATING_RATE = 60`).
  4. `UMDVideoOut`: paces decoded frames against the hardware `AudioTrack` clock using timestamped `releaseOutputBuffer(outIdx, renderTimeNs)` when possible (or short non-stalling waits) and drops frames more than 65 ms behind to stay locked in sync.
