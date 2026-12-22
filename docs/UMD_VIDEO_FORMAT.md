# UMD Video & UMD Music Binary Format Notes

Summary of the on-disc structures parsed by `src/umd_video.c`, verified against personal dumps including **Tom & Jerry Volume 1 (Japan)** (`NFPA-64829`), **SpongeBob SquarePants Season 1 Volume 1** (`Sponge_Bob`), and **History of BoA (Korea)** (`UMKA-10003`, UMD Music).

## Disc Layout

```text
/UMD_DATA.BIN                    "NFPA-64829|2B96C3A087B70804|0002|V..." ("V" = Video)
/UMD_VIDEO/  (or /UMD_AUDIO/ on some UMD Music discs)
  PARAM.SFO                      \0PSF key/value table (TITLE, PSP_SYSTEM_VER, PARENTAL_LEVEL, MUSIC_VIDEO)
  ICON0.PNG                      144×80 thumbnail
  PIC1.PNG                       480×272 background artwork
  SND0.AT3                       Optional loopable RIFF/WAVE ATRAC3+ XMB background audio
  PLAYLIST.UMD                   UMDV0088 playlist & chapter mark table
  CLIPINF/00001.CLP ...          CLPI0088 stream descriptors & EP keyframe seek map
  RESOURCE/JA100000.RCO          \0PRF menu resource archive (PNGs, labels, VSMX script)
  STREAM/00001.MPS ...           MPEG-PS 2048-byte packs
```

### UMD Music Identification

Official PSP **UMD Music** releases can be authored in two ways:
1. Using **`/UMD_AUDIO/`** as the root container directory (same internal layout as `/UMD_VIDEO/`).
2. Using **`/UMD_VIDEO/`** with **`MUSIC_VIDEO = 1`** (`uint32_le`, format `0x0404`) inside `PARAM.SFO` — verified on **History of BoA (Korea)** (`UMKA-10003`).

UMDPlayer checks both conditions in both `src/umd_video.c` and `MainActivity.java` and automatically places matching discs into the **UMD Music** Library category.

### `SND0.AT3` (Optional Loopable Background Audio)

Standard RIFF/WAVE `WAVE_FORMAT_EXTENSIBLE` container carrying ATRAC3+ packets (verified on `Sponge_Bob`, `44.1 kHz` stereo, `block_align = 560`, 326 packets):
- `fmt `: channel count, sample rate, and `block_align` (packet byte length).
- `fact`: total decoded samples and encoder delay.
- `smpl`: sample-accurate loop start/end (`loop0: [start..end]`, `playCount = 0` for infinite loop).
- `data`: raw concatenated ATRAC3+ packets decodable directly with FFmpeg's `atrac3p` decoder.

## `PLAYLIST.UMD` (`UMDV0088`, big-endian)

- Offset `0x00`: 8-byte magic `"UMDV0088"`
- Offset `0x08`: `uint32_be` offset to playlist table (`tbl`)
- At `tbl`:
  - `uint32_be` table length
  - `uint16_be` playlist count
  - Followed by sequential records starting at `cur`:
    - `uint16_be` unknown, `uint16_be` `rec_len`, `uint16_be` `items_rel`, `uint16_be` `marks_rel`
    - Name pascal string at `cur + 0x36` (1-byte length + ASCII name, e.g. `3_Main`, `6_Ep1`)
    - Play items at `cur + 2 + items_rel`: count (`uint16_be` at `+4`), then clip name + 48-bit `in_time` / `out_time` in **90 kHz** ticks
    - Marks at `cur + marks_rel`: count (`uint16_be` at `+4`), then 40-byte entries containing mark ID, 90 kHz PTS, and 24-byte name

## `CLIPINF/*.CLP` (`CLPI0088`, big-endian)

- Offset `0x00`: 8-byte magic `"CLPI0088"`
- Offset `0x0C`: `uint32_be` EP seek map table offset (`off_ep`)
- Offset `0x40`: `uint16_be` stream descriptor count, followed by 14-byte descriptors:
  - `+0`: `stream_id` (`0xE0` video, `0xBD` private stream 1)
  - `+1`: `sub_id` (`0x00..0x7F` ATRAC3+ audio, `0x80..0xFF` PNG subtitles)
  - `+8..+9`: ISO 639-1 language code (`ja`, `en`, ...)
  - `+10..+11`: codec descriptor (`0x0201` ATRAC3+, `0x0020` PNG subtitle)
- EP map at `off_ep`:
  - `+6`: `uint16_be` stream count
  - 10-byte stream headers: `stream_id`, `sub_id`, `uint32_be` entry count, `uint32_be` relative offset
  - At `off_ep + rel + 6`: 10-byte entries (`uint16_be` flags, `uint32_be` 90 kHz PTS, `uint32_be` sector offset into `.MPS`)

## `RESOURCE/*.RCO` (`\0PRF`, little-endian)

- Offset `0x00`: 4-byte magic `\x00PRF`
- Offset `0x40` / `0x44`: string table offset & length containing NUL-terminated resource labels (including `tex_*` texture names)
- Embedded PNG streams (`\x89PNG\r\n\x1a\n` ... `IEND`) match the `tex_*` label order (64/64 matched on `JA100000.RCO`).
- Also contains compiled `VSMX` bytecode for the original PSP interactive menu (currently not executed).

## `STREAM/*.MPS` (MPEG-PS, 2048-byte packs)

Each pack begins with `00 00 01 BA`:
- **`0xE0` (Video)**: H.264 Main Level 3, 720×480, delimited by AUD (`00 00 00 01 09`) NAL units.
  - On `Tom & Jerry Volume 1` (`00001.MPS`), the stream is **PAFF interlaced** (`bottom first`, 59.94 fields/s) — **2 AUDs per 29.97 fps frame (`1501.5` 90 kHz ticks = `16.683 ms` per AUD)**, with a PES PTS emitted only once per GOP (~11–18 frames).
  - The Android JNI demuxer auto-calibrates `ticks_per_aud` from real GOP PES PTS deltas so both PAFF interlaced (`1501.5`) and progressive (`3003.0`) streams stay locked to the `AudioTrack` clock.
- **`0xBD`, sub `0x00..0x0F` (Audio)**: 4-byte subheader followed by Sony ATRAC3+ packets with 8-byte header `0x0F 0xD0 B2 B3 00 00 00 00`:
  - `sr_idx = (cfg >> 13) & 7` (`0` = 32 kHz, `1` = 44.1 kHz, `2` = 48 kHz)
  - `channels = (cfg >> 10) & 7`
  - `frame_size = ((cfg & 0x3FF) + 1) * 8` (e.g. `0x483F` → 512 bytes, `0x482A` → 344 bytes)
  - Decodes directly with FFmpeg's `atrac3p` decoder without extra header metadata.
- **`0xBD`, sub `0x80..0x8F` (Subtitles)**: 4-byte subheader, `uint16_be` payload length, `"0088"`, `uint32_be` duration (90 kHz), `uint16_be` `x`, `uint16_be` `y`, `uint16_be` width hint, `uint16_be` reserved, followed by a complete PNG image. When a PNG spans multiple packs, continuation packets use a **2-byte** header (`80 00 <PNG bytes>`) before resuming the raw PNG payload.
