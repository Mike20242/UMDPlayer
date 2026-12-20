# Architecture

UMDPlayer keeps all UMD Video container parsing and MPEG-PS demuxing in a single zero-dependency C11 module shared by the CLI, the Linux GUI player, and the Android port.

```
                         ┌─────────────────────────────────────┐
   UMD Video .iso ──────►│  src/umd_video.c  (pure C11, MIT)   │
   (path or POSIX fd)    │  ISO9660 · SFO · UMDV0088 · CLPI    │
                         │  RCO (\0PRF) PNGs · .MPS demuxer    │
                         └───────┬──────────┬──────────┬───────┘
                                 │          │          │
             ┌───────────────────┘          │          └────────────────────┐
             ▼                              ▼                               ▼
   tools/allegrexrecomp/           tools/umdplayer/                    android/
   `allegrexrecomp info`           Linux GUI Player            Experimental Android App
   CLI disc inspector              SDL3 + FFmpeg + FT2         JNI + MediaCodec + AudioTrack
```

## 1. Core Library (`include/psprecomp/umd_video.h`, `src/umd_video.c`)

- Compiled into the `psprecomp` static library on desktop and directly into `libumdplayer_jni.so` on Android.
- Uses 64-bit offsets (`fseeko` / `_FILE_OFFSET_BITS 64`) so 1.7 GB+ ISOs stream directly without extraction.
- Uses a **1 MB read-ahead buffer** (`read_buf_cap = 512` sectors) for smooth sequential reads, especially across Android's Storage Access Framework (`content://`) descriptors.
- Exposes:
  - `umd_disc_open` / `umd_disc_open_fd` / `umd_disc_close`
  - `umd_parse_playlist`, `umd_parse_clp`, `umd_parse_rco_pngs`, `umd_parse_atrac3p_hdr`
  - `umd_clip_seek_sector` (binary search over the `.CLP` EP keyframe map)
  - `umd_demux_open` / `umd_demux_seek_sector` / `umd_demux_next`

## 2. Linux GUI Player (`tools/umdplayer/`)

- **UI & Media**: SDL3 window/renderer/audio stream + FreeType2/Fontconfig (`font_util.c`) for UTF-8 and Japanese CJK text rendering (`Noto Sans CJK JP` fallback).
- **Decoding**: FFmpeg `libavcodec` (`H.264`, `ATRAC3+`, `PNG`), `libswscale` (pixel conversion), and `libswresample` (stereo S16 48 kHz).
- **Threading**: a background demux/decode thread feeds a bounded YUV frame ring buffer (`VF_QUEUE_CAP = 6`), an SDL audio stream (used as the master playback clock), and a subtitle overlay slot.
- **Aspect ratio**: honors stream sample aspect ratio (`SAR 10:11` → 4:3, `SAR 40:33` → 16:9).

## 3. Experimental Android Port (`android/`)

- **Zero AndroidX/Maven UI dependencies**: pure `android.app.Activity`, `SurfaceView`, `SeekBar`, `BitmapFactory`, `MediaCodec`, and `AudioTrack`.
- **Orientation & Fullscreen**: both `MainActivity` and `PlayerActivity` are locked to `sensorLandscape` and use `UiUtil.hideSystemBars()` (API 30+ `WindowInsetsController`, legacy immersive sticky fallback on API 26–29) with short-edges cutout mode.
- **Native JNI bridge (`umdplayer_jni.c`)**:
  - Wraps `umd_disc_open_fd()` for zero-copy SAF streaming.
  - Frames raw H.264 `0xE0` elementary streams into Annex-B access units on AUD (`00 00 00 01 09`) boundaries using an O(N) incremental scan cursor (`g_es_scan_pos`) and pending-PTS latch.
  - Decodes ATRAC3+ audio via the standalone minimal LGPL `libavcodec_atrac3p.so` directly to interleaved 16-bit stereo PCM.
  - Transfers payloads to Java via `nextPacketDirect(ByteBuffer, long[])` using a direct native buffer to avoid per-packet heap allocations.
- **4-Thread Playback Pipeline (`PlayerActivity.java`)**:
  1. `UMDDemux`: fills bounded video and audio queues (`ArrayBlockingQueue<>(32)`), handles seeks and track switches, and dispatches PNG subtitle decoding to a single-thread executor.
  2. `UMDAudio`: writes PCM to `AudioTrack` (~200 ms buffer) and exposes the hardware playback head as the master clock.
  3. `UMDVideoIn`: feeds H.264 access units continuously into `MediaCodec`.
  4. `UMDVideoOut`: paces decoded frames against the `AudioTrack` clock and cleanly drops frames more than 65 ms behind to stay in sync.
