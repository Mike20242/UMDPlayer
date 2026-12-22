/* psprecomp — UMD Video disc container parser & MPEG-PS (.MPS) demuxer.
 *
 * Pure C11, zero external dependencies. Parses the UMD Video directory layout:
 *
 *   /UMD_DATA.BIN                disc ID / type ("...|V")
 *   /UMD_VIDEO/PARAM.SFO         TITLE, PARENTAL_LEVEL, PSP_SYSTEM_VER
 *   /UMD_VIDEO/ICON0.PNG         144x80 disc thumbnail
 *   /UMD_VIDEO/PIC1.PNG          480x272 background artwork
 *   /UMD_VIDEO/PLAYLIST.UMD      UMDV0088 playlist & chapter mark table
 *   /UMD_VIDEO/CLIPINF/xxxxx.CLP CLPI0088 stream descriptors & EP seek map
 *   /UMD_VIDEO/RESOURCE/xxxx.RCO \0PRF menu resource container (PNGs, labels)
 *   /UMD_VIDEO/STREAM/xxxxx.MPS  MPEG-PS (H.264 0xE0, ATRAC3+ 0xBD/0x00.., PNG subs 0xBD/0x80..)
 */
#ifndef PSPRECOMP_UMD_VIDEO_H
#define PSPRECOMP_UMD_VIDEO_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UMD_ISO_SECTOR 2048

/* ---- Generic ISO entry (64-bit safe) ------------------------------------- */

typedef struct {
    char     path[256];
    uint32_t lba;
    uint64_t size;
    int      is_dir;
} umd_iso_entry;

/* ---- Disc metadata ------------------------------------------------------- */

typedef struct {
    char     disc_id[32];       /* e.g. "NFPA-64829" */
    char     disc_type[8];      /* "V" for UMD Video */
    char     title[256];        /* UTF-8 from PARAM.SFO */
    char     system_ver[32];    /* e.g. "2.00" */
    uint32_t parental_level;
    uint32_t music_video;       /* PARAM.SFO MUSIC_VIDEO flag (1 = UMD Music) */
} umd_meta;

/* ---- CLP (CLPI0088) stream descriptors & EP seek map --------------------- */

typedef enum {
    UMD_STREAM_VIDEO = 1,
    UMD_STREAM_AUDIO = 2,
    UMD_STREAM_SUB   = 3,
} umd_stream_kind;

typedef struct {
    uint8_t         stream_id;  /* 0xE0 for video, 0xBD for audio/sub */
    uint8_t         sub_id;     /* 0x00.. for audio, 0x80.. for PNG sub */
    umd_stream_kind kind;
    char            lang[4];    /* ISO 639-1, e.g. "ja", "en" */
    uint16_t        codec_info; /* e.g. 0x0201 for ATRAC3+, 0x0020 for PNG sub */
} umd_stream_desc;

typedef struct {
    uint16_t flags;
    uint32_t pts_90k;
    uint32_t sector;            /* LBA offset from start of .MPS file */
} umd_ep_entry;

typedef struct {
    char             clip_name[16]; /* e.g. "00001" */
    char             mps_path[1024];/* non-empty when opened from extracted folder */
    uint32_t         mps_lba;
    uint64_t         mps_size;
    uint32_t         clp_lba;
    uint32_t         clp_size;
    int              n_streams;
    umd_stream_desc  streams[16];
    int              n_ep;
    umd_ep_entry    *ep;            /* video keyframe seek map (owned) */
} umd_clip;

/* ---- PLAYLIST.UMD (UMDV0088) --------------------------------------------- */

typedef struct {
    char     clip_name[16];
    int      clip_index;        /* index into umd_disc.clips, or -1 */
    uint32_t in_pts_90k;
    uint32_t out_pts_90k;
} umd_play_item;

typedef struct {
    uint32_t id;
    uint32_t pts_90k;
    char     name[32];
} umd_mark;

typedef struct {
    char           name[32];    /* e.g. "3_Main", "6_Ep1", "4_tokuten" */
    int            n_items;
    umd_play_item *items;
    int            n_marks;
    umd_mark      *marks;
} umd_playlist;

/* ---- RCO (\0PRF) extracted PNG assets ------------------------------------ */

typedef struct {
    char     name[48];          /* label from RCO string table, e.g. "tex_main01" */
    uint32_t offset;            /* offset inside the .RCO file */
    uint32_t size;              /* PNG byte length */
    uint32_t width;
    uint32_t height;
    uint8_t *data;              /* raw PNG bytes (owned) */
} umd_rco_image;

/* ---- Full parsed UMD Video disc ------------------------------------------ */

typedef struct {
    char           iso_path[1024];
    FILE          *fp;
    int            is_audio_disc;   /* 0 = UMD_VIDEO, 1 = UMD_AUDIO (UMD Music) */
    umd_meta       meta;

    uint8_t       *icon0_png;
    size_t         icon0_size;
    uint8_t       *pic1_png;
    size_t         pic1_size;

    int            n_clips;
    umd_clip      *clips;

    int            n_playlists;
    umd_playlist  *playlists;

    int            n_rco_images;
    umd_rco_image *rco_images;
    char           rco_name[64];
} umd_disc;

/* Open and parse a UMD Video ISO. Returns 0 on success, -1 on error.
 * If errbuf is non-NULL, writes a short human-readable message on error. */
int  umd_disc_open(const char *iso_path, umd_disc *out, char *errbuf, size_t errlen);
/* Same as umd_disc_open, but takes ownership of an already-opened POSIX file
 * descriptor (e.g. Android Storage Access Framework detached fd). On error,
 * the fd is closed automatically. */
int  umd_disc_open_fd(int fd, const char *display_name, umd_disc *out,
                      char *errbuf, size_t errlen);
/* Open an already-extracted UMD Video directory (containing UMD_VIDEO/). */
int  umd_disc_open_dir(const char *dir_path, umd_disc *out,
                       char *errbuf, size_t errlen);
void umd_disc_close(umd_disc *d);

/* Progress callback during ISO extraction. Return non-zero to cancel. */
typedef int (*umd_extract_cb)(uint64_t done_bytes, uint64_t total_bytes,
                              const char *current_file, void *userdata);

/* Validate and extract a UMD Video ISO (takes ownership of fd) into
 * `<dest_root>/<catalog_id>/`.
 * Returns:
 *   0  on success (writes extracted dir path into out_dir if non-NULL)
 *  -2  if the ISO is valid/invalid non-UMD-Video (e.g. a PSP game ISO)
 *  -1  on I/O or extraction error */
int  umd_extract_iso_fd(int fd, const char *dest_root,
                        char *out_dir, size_t out_dir_cap,
                        umd_extract_cb cb, void *userdata,
                        char *errbuf, size_t errlen);

/* Quick check: returns 1 if the open ISO contains a /UMD_VIDEO directory. */
int  umd_is_video_iso(FILE *fp);

/* Pure buffer parsers (used internally and by unit tests). */
int  umd_parse_playlist(const uint8_t *data, size_t len,
                        umd_playlist **out_list, int *out_count);
int  umd_parse_clp(const uint8_t *data, size_t len, umd_clip *clip);
int  umd_parse_rco_pngs(const uint8_t *data, size_t len,
                        umd_rco_image **out_imgs, int *out_count);

/* Decode ATRAC3+ PSMF packet header: 0x0F 0xD0 B2 B3 00 00 00 00.
 * Returns 0 on success, -1 if not a valid header. */
int  umd_parse_atrac3p_hdr(const uint8_t *p, int *sample_rate,
                           int *channels, int *frame_size);

/* Find the best EP seek sector for target_pts_90k (returns 0 if no EP map). */
uint32_t umd_clip_seek_sector(const umd_clip *clip, uint32_t target_pts_90k,
                              uint32_t *actual_pts_90k);

/* Helper: playlist total duration in seconds. */
double umd_playlist_duration_sec(const umd_playlist *pl);

/* Helper: find clip index by name (e.g. "00001"), or -1. */
int umd_find_clip(const umd_disc *d, const char *name);

/* ---- Streaming MPEG-PS (.MPS) demuxer ------------------------------------ */

typedef enum {
    UMD_PKT_EOF   = 0,
    UMD_PKT_VIDEO = 1,   /* H.264 ES bytes (0xE0) */
    UMD_PKT_AUDIO = 2,   /* Raw ATRAC3+ frame payload (header stripped!) */
    UMD_PKT_SUB   = 3,   /* Complete PNG subtitle overlay */
} umd_pkt_type;

typedef struct {
    umd_pkt_type type;
    uint8_t      sub_id;        /* audio: 0x00.., sub: 0x80.. */
    int64_t      pts_90k;       /* AV_NOPTS equivalent: -1 when absent */
    int64_t      dts_90k;       /* -1 when absent */
    uint32_t     dur_90k;       /* subtitle display duration */
    uint16_t     sub_x;         /* subtitle screen X (480x272 space) */
    uint16_t     sub_y;         /* subtitle screen Y (480x272 space) */
    uint16_t     sub_w;         /* subtitle hint width */
    int          sample_rate;   /* audio: e.g. 48000 */
    int          channels;      /* audio: e.g. 2 */
    int          frame_size;    /* audio: e.g. 512 or 344 */
    const uint8_t *data;        /* valid until next umd_demux_next() call */
    size_t       size;
} umd_packet;

typedef struct {
    FILE           *fp;
    FILE           *own_fp;         /* non-NULL when demuxing an extracted .MPS file */
    const umd_clip *clip;
    uint64_t        cur_sector;
    uint64_t        total_sectors;
    int             audio_sub_id;   /* active audio sub ID (0x00..0x0F), or -1 */
    int             sub_sub_id;     /* active subtitle sub ID (0x80..0x8F), or -1 */

    /* Internal buffered pack + reassembly buffers */
    uint8_t         pack[UMD_ISO_SECTOR];
    uint8_t        *read_buf;
    size_t          read_buf_cap;   /* in sectors */
    size_t          read_buf_pos;
    size_t          read_buf_len;

    uint8_t        *vid_buf;
    size_t          vid_cap;

    /* Per-packet audio accumulator (handles frames straddling 2048-byte packs) */
    uint8_t        *aud_acc;
    size_t          aud_len;
    size_t          aud_cap;
    int64_t         aud_pts;
    int             aud_sr, aud_ch, aud_fsz;

    /* Subtitle PNG reassembly */
    uint8_t        *sub_buf;
    size_t          sub_len;
    size_t          sub_expected;
    size_t          sub_cap;
    int64_t         sub_pts;
    uint32_t        sub_dur;
    uint16_t        sub_x, sub_y, sub_w;
    uint8_t         sub_cur_id;

    /* Pending packet queue inside current pack (simple scan cursor) */
    int             in_pack;
    size_t          pack_pos;
    int             pending_audio_flush;
} umd_demux;

int  umd_demux_open(umd_demux *dm, FILE *fp, const umd_clip *clip,
                    int audio_sub_id, int sub_sub_id);
void umd_demux_close(umd_demux *dm);
void umd_demux_seek_sector(umd_demux *dm, uint64_t sector);
/* Returns 1 if a packet was produced, 0 on EOF, -1 on I/O error. */
int  umd_demux_next(umd_demux *dm, umd_packet *out);

#ifdef __cplusplus
}
#endif

#endif /* PSPRECOMP_UMD_VIDEO_H */
