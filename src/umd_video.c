/* psprecomp — UMD Video disc container parser & MPEG-PS (.MPS) demuxer.
 * See include/psprecomp/umd_video.h. */

#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64

#include "psprecomp/umd_video.h"
#include "psprecomp/psmf_defs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define fseeko _fseeki64
#define ftello _ftelli64
#else
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#endif

/* ---- Endian helpers ------------------------------------------------------ */

static uint16_t rd16_le(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t rd32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd16_be(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
static uint32_t rd32_be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static int ieq_str(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (ca != cb) return 0;
    }
    return *a == '\0' && *b == '\0';
}

/* ---- ISO9660 walker (64-bit safe) ---------------------------------------- */

static int umd_iso_walk(FILE *fp, uint32_t lba, uint64_t size, const char *prefix,
                        umd_iso_entry *out, int max_entries, int *count, int depth) {
    if (depth > 8) return 0;
    uint64_t nsec = (size + UMD_ISO_SECTOR - 1) / UMD_ISO_SECTOR;
    if (nsec == 0 || nsec > 4096) return -1;
    size_t total = (size_t)nsec * UMD_ISO_SECTOR;
    uint8_t *buf = (uint8_t *)malloc(total);
    if (!buf) return -1;

    if (fseeko(fp, (int64_t)lba * UMD_ISO_SECTOR, SEEK_SET) != 0 ||
        fread(buf, 1, total, fp) != total) {
        free(buf);
        return -1;
    }

    size_t off = 0;
    while (off < total) {
        uint8_t rlen = buf[off];
        if (rlen == 0) {
            off = (off / UMD_ISO_SECTOR + 1) * UMD_ISO_SECTOR;
            continue;
        }
        if (off + rlen > total) break;
        const uint8_t *rec = buf + off;
        uint32_t ext_lba  = rd32_le(rec + 2);
        uint32_t ext_size = rd32_le(rec + 10);
        uint8_t  flags    = rec[25];
        uint8_t  namelen  = rec[32];
        off += rlen;

        if (namelen == 1 && (rec[33] == 0x00 || rec[33] == 0x01)) continue;
        if (namelen == 0 || namelen > 200) continue;

        char name[224];
        memcpy(name, rec + 33, namelen);
        name[namelen] = '\0';
        char *semi = strchr(name, ';');
        if (semi) *semi = '\0';

        char full[256];
        snprintf(full, sizeof full, "%s/%s", prefix, name);
        int is_dir = (flags & 0x02) != 0;

        if (out && *count < max_entries) {
            umd_iso_entry *e = &out[*count];
            snprintf(e->path, sizeof e->path, "%s", full);
            e->lba = ext_lba;
            e->size = (uint64_t)ext_size;
            e->is_dir = is_dir;
        }
        (*count)++;

        if (is_dir)
            umd_iso_walk(fp, ext_lba, ext_size, full, out, max_entries, count, depth + 1);
    }

    free(buf);
    return 0;
}

static int umd_iso_list(FILE *fp, umd_iso_entry *out, int max_entries) {
    uint8_t pvd[UMD_ISO_SECTOR];
    if (fseeko(fp, (int64_t)16 * UMD_ISO_SECTOR, SEEK_SET) != 0) return -1;
    if (fread(pvd, 1, UMD_ISO_SECTOR, fp) != UMD_ISO_SECTOR) return -1;
    if (memcmp(pvd + 1, "CD001", 5) != 0) return -1;

    uint32_t root_lba  = rd32_le(pvd + 156 + 2);
    uint32_t root_size = rd32_le(pvd + 156 + 10);
    int count = 0;
    if (umd_iso_walk(fp, root_lba, root_size, "", out, max_entries, &count, 0) != 0)
        return -1;
    return count;
}

static uint8_t *umd_iso_read_entry(FILE *fp, const umd_iso_entry *e) {
    if (!e || e->is_dir || e->size > 64u * 1024u * 1024u) return NULL;
    size_t sz = (size_t)e->size;
    uint8_t *buf = (uint8_t *)malloc(sz ? sz : 1);
    if (!buf) return NULL;
    if (fseeko(fp, (int64_t)e->lba * UMD_ISO_SECTOR, SEEK_SET) != 0 ||
        fread(buf, 1, sz, fp) != sz) {
        free(buf);
        return NULL;
    }
    return buf;
}

int umd_is_video_iso(FILE *fp) {
    if (!fp) return 0;
    umd_iso_entry entries[256];
    int n = umd_iso_list(fp, entries, 256);
    if (n < 0) return 0;
    if (n > 256) n = 256;
    for (int i = 0; i < n; i++) {
        if (entries[i].is_dir && ieq_str(entries[i].path, "/UMD_VIDEO"))
            return 1;
    }
    return 0;
}

/* ---- UMD_DATA.BIN & PARAM.SFO -------------------------------------------- */

static void parse_umd_data(const uint8_t *d, size_t len, umd_meta *m) {
    char tmp[128];
    size_t n = len < sizeof(tmp) - 1 ? len : sizeof(tmp) - 1;
    memcpy(tmp, d, n);
    tmp[n] = '\0';

    /* Format: "NFPA-64829|2B96C3A087B70804|0002|V..." */
    char *p1 = strchr(tmp, '|');
    if (p1) {
        size_t idlen = (size_t)(p1 - tmp);
        if (idlen >= sizeof(m->disc_id)) idlen = sizeof(m->disc_id) - 1;
        memcpy(m->disc_id, tmp, idlen);
        m->disc_id[idlen] = '\0';
        char *p2 = strchr(p1 + 1, '|');
        char *p3 = p2 ? strchr(p2 + 1, '|') : NULL;
        if (p3) {
            char *t = p3 + 1;
            size_t tlen = 0;
            while (t[tlen] && t[tlen] != '|' && tlen < sizeof(m->disc_type) - 1)
                tlen++;
            memcpy(m->disc_type, t, tlen);
            m->disc_type[tlen] = '\0';
        }
    }
}

static void parse_sfo(const uint8_t *d, size_t len, umd_meta *m) {
    if (len < 0x14 || rd32_le(d) != 0x46535000u) return;
    uint32_t key_off  = rd32_le(d + 0x08);
    uint32_t data_off = rd32_le(d + 0x0C);
    uint32_t count    = rd32_le(d + 0x10);
    if (count > 256) return;

    for (uint32_t i = 0; i < count; i++) {
        size_t e = 0x14 + (size_t)i * 16;
        if (e + 16 > len) break;
        uint16_t ko   = rd16_le(d + e);
        uint16_t fmt  = rd16_le(d + e + 2);
        uint32_t dlen = rd32_le(d + e + 4);
        uint32_t dof  = rd32_le(d + e + 12);
        if ((size_t)key_off + ko >= len) break;
        if ((size_t)data_off + dof + dlen > len) break;
        const char *key = (const char *)(d + key_off + ko);
        const uint8_t *val = d + data_off + dof;

        if (strcmp(key, "TITLE") == 0) {
            size_t n = dlen < sizeof(m->title) - 1 ? dlen : sizeof(m->title) - 1;
            memcpy(m->title, val, n);
            m->title[n] = '\0';
            while (n > 0 && m->title[n - 1] == '\0') n--;
            m->title[n] = '\0';
        } else if (strcmp(key, "PSP_SYSTEM_VER") == 0) {
            size_t n = dlen < sizeof(m->system_ver) - 1 ? dlen : sizeof(m->system_ver) - 1;
            memcpy(m->system_ver, val, n);
            m->system_ver[n] = '\0';
        } else if (strcmp(key, "PARENTAL_LEVEL") == 0 && fmt == 0x0404 && dlen >= 4) {
            m->parental_level = rd32_le(val);
        } else if (strcmp(key, "MUSIC_VIDEO") == 0 && fmt == 0x0404 && dlen >= 4) {
            m->music_video = rd32_le(val);
        }
    }
}

/* ---- PLAYLIST.UMD (UMDV0088) --------------------------------------------- */

int umd_parse_playlist(const uint8_t *d, size_t len,
                       umd_playlist **out_list, int *out_count) {
    *out_list = NULL;
    *out_count = 0;
    if (!d || len < 0x10 || memcmp(d, "UMDV", 4) != 0) return -1;

    uint32_t tbl = rd32_be(d + 0x08);
    if ((size_t)tbl + 6 > len) return -1;

    uint16_t num_pl = rd16_be(d + tbl + 4);
    if (num_pl == 0 || num_pl > 512) return -1;

    umd_playlist *list = (umd_playlist *)calloc(num_pl, sizeof(*list));
    if (!list) return -1;

    size_t cur = (size_t)tbl + 6;
    int parsed = 0;
    for (uint16_t i = 0; i < num_pl; i++) {
        if (cur + 8 > len) break;
        uint16_t rec_len   = rd16_be(d + cur + 2);
        uint16_t items_rel = rd16_be(d + cur + 4);
        uint16_t marks_rel = rd16_be(d + cur + 6);
        size_t next = cur + 4 + (size_t)rec_len;
        if (rec_len < 0x40 || next > len) break;

        umd_playlist *pl = &list[parsed];
        if (cur + 0x38 < next) {
            uint8_t nlen = d[cur + 0x36];
            if (nlen > sizeof(pl->name) - 1) nlen = sizeof(pl->name) - 1;
            if (cur + 0x37 + nlen <= next) {
                memcpy(pl->name, d + cur + 0x37, nlen);
                pl->name[nlen] = '\0';
            }
        }

        /* Play items at cur + 2 + items_rel */
        size_t p_base = cur + 2 + (size_t)items_rel;
        if (p_base + 6 <= next) {
            uint16_t n_items = rd16_be(d + p_base + 4);
            if (n_items > 256) n_items = 256;
            if (n_items > 0) {
                pl->items = (umd_play_item *)calloc(n_items, sizeof(umd_play_item));
                if (pl->items) {
                    size_t p = p_base + 6;
                    for (uint16_t j = 0; j < n_items; j++) {
                        if (p + 6 > next) break;
                        uint32_t ilen = rd32_be(d + p);
                        uint16_t clen = rd16_be(d + p + 4);
                        size_t item_end = p + 4 + (size_t)ilen;
                        if (ilen < (uint32_t)(clen + 2) || item_end > next) break;

                        umd_play_item *it = &pl->items[pl->n_items];
                        it->clip_index = -1;
                        size_t copy_c = clen < sizeof(it->clip_name) - 1 ? clen : sizeof(it->clip_name) - 1;
                        memcpy(it->clip_name, d + p + 6, copy_c);
                        it->clip_name[copy_c] = '\0';

                        size_t raw_off = p + 6 + clen;
                        if (raw_off + 15 <= item_end) {
                            /* raw[0..2] padding/NUL, raw[3..8] 48-bit in_time, raw[9..14] 48-bit out_time */
                            it->in_pts_90k  = rd32_be(d + raw_off + 5);
                            it->out_pts_90k = rd32_be(d + raw_off + 11);
                        }
                        pl->n_items++;
                        p = item_end;
                    }
                }
            }
        }

        /* Chapter marks at cur + marks_rel */
        size_t m_base = cur + (size_t)marks_rel;
        if (m_base + 6 <= next) {
            uint16_t n_marks = rd16_be(d + m_base + 4);
            if (n_marks > 512) n_marks = 512;
            if (n_marks > 0) {
                pl->marks = (umd_mark *)calloc(n_marks, sizeof(umd_mark));
                if (pl->marks) {
                    size_t mp = m_base + 6;
                    for (uint16_t j = 0; j < n_marks; j++) {
                        if (mp + 40 > next) break;
                        umd_mark *mk = &pl->marks[pl->n_marks];
                        mk->id = rd32_be(d + mp + 2);
                        mk->pts_90k = rd32_be(d + mp + 6);
                        memcpy(mk->name, d + mp + 16, 24);
                        mk->name[24] = '\0';
                        pl->n_marks++;
                        mp += 40;
                    }
                }
            }
        }

        parsed++;
        cur = next;
    }

    if (parsed == 0) {
        free(list);
        return -1;
    }
    *out_list = list;
    *out_count = parsed;
    return 0;
}

/* ---- CLIPINF/ .CLP (CLPI0088) -------------------------------------------- */

int umd_parse_clp(const uint8_t *d, size_t len, umd_clip *clip) {
    if (!d || len < 0x44 || memcmp(d, "CLPI", 4) != 0) return -1;

    uint32_t off_ep = rd32_be(d + 0x0C);
    uint16_t n_streams = rd16_be(d + 0x40);
    if (n_streams > 16) n_streams = 16;

    clip->n_streams = 0;
    size_t p = 0x42;
    for (uint16_t i = 0; i < n_streams; i++) {
        if (p + 14 > len) break;
        umd_stream_desc *sd = &clip->streams[clip->n_streams];
        sd->stream_id = d[p];
        sd->sub_id    = d[p + 1];
        if (sd->stream_id == 0xE0) {
            sd->kind = UMD_STREAM_VIDEO;
        } else if (sd->stream_id == 0xBD && sd->sub_id < 0x80) {
            sd->kind = UMD_STREAM_AUDIO;
        } else if (sd->stream_id == 0xBD && sd->sub_id >= 0x80) {
            sd->kind = UMD_STREAM_SUB;
        } else {
            p += 14;
            continue;
        }
        char l0 = (char)d[p + 8];
        char l1 = (char)d[p + 9];
        if (l0 >= 'a' && l0 <= 'z' && l1 >= 'a' && l1 <= 'z') {
            sd->lang[0] = l0;
            sd->lang[1] = l1;
            sd->lang[2] = '\0';
        } else {
            sd->lang[0] = '\0';
        }
        sd->codec_info = rd16_be(d + p + 10);
        clip->n_streams++;
        p += 14;
    }

    /* EP seek map for video stream 0xE0 */
    if (off_ep > 0 && (size_t)off_ep + 8 <= len) {
        uint16_t n_ep_streams = rd16_be(d + off_ep + 6);
        if (n_ep_streams > 32) n_ep_streams = 32;
        for (uint16_t s = 0; s < n_ep_streams; s++) {
            size_t so = (size_t)off_ep + 8 + (size_t)s * 10;
            if (so + 10 > len) break;
            uint8_t sid = d[so];
            uint32_t cnt = rd32_be(d + so + 2);
            uint32_t rel = rd32_be(d + so + 6);
            if (sid == 0xE0 && cnt > 0 && cnt < 200000) {
                size_t ep_start = (size_t)off_ep + (size_t)rel + 6;
                if (ep_start + (size_t)cnt * 10 <= len) {
                    umd_ep_entry *ep = (umd_ep_entry *)malloc((size_t)cnt * sizeof(umd_ep_entry));
                    if (ep) {
                        for (uint32_t k = 0; k < cnt; k++) {
                            size_t eo = ep_start + (size_t)k * 10;
                            ep[k].flags   = rd16_be(d + eo);
                            ep[k].pts_90k = rd32_be(d + eo + 2);
                            ep[k].sector  = rd32_be(d + eo + 6);
                        }
                        free(clip->ep);
                        clip->ep = ep;
                        clip->n_ep = (int)cnt;
                    }
                }
                break;
            }
        }
    }
    return 0;
}

uint32_t umd_clip_seek_sector(const umd_clip *clip, uint32_t target_pts_90k,
                              uint32_t *actual_pts_90k) {
    if (!clip || !clip->ep || clip->n_ep <= 0) {
        if (actual_pts_90k) *actual_pts_90k = 0;
        return 0;
    }
    int lo = 0, hi = clip->n_ep - 1, best = 0;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (clip->ep[mid].pts_90k <= target_pts_90k) {
            best = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    if (actual_pts_90k) *actual_pts_90k = clip->ep[best].pts_90k;
    return clip->ep[best].sector;
}

/* ---- RESOURCE/ .RCO (\0PRF) PNG extractor -------------------------------- */

int umd_parse_rco_pngs(const uint8_t *d, size_t len,
                       umd_rco_image **out_imgs, int *out_count) {
    *out_imgs = NULL;
    *out_count = 0;
    if (!d || len < 0x50 || memcmp(d, "\x00PRF", 4) != 0) return -1;

    /* Collect tex_* labels from RCO string table at header offset 0x40/0x44 */
    char tex_labels[256][48];
    int n_labels = 0;
    uint32_t str_off = rd32_le(d + 0x40);
    uint32_t str_len = rd32_le(d + 0x44);
    if ((size_t)str_off + str_len <= len && str_len > 0) {
        size_t p = str_off;
        size_t end = (size_t)str_off + str_len;
        while (p < end && n_labels < 256) {
            if (d[p] == '\0') { p++; continue; }
            size_t slen = 0;
            while (p + slen < end && d[p + slen] != '\0') slen++;
            if (slen >= 4 && memcmp(d + p, "tex_", 4) == 0) {
                size_t cp = slen < 47 ? slen : 47;
                memcpy(tex_labels[n_labels], d + p, cp);
                tex_labels[n_labels][cp] = '\0';
                n_labels++;
            }
            p += slen + 1;
        }
    }

    /* Scan embedded PNG streams */
    static const uint8_t png_sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    int cap = 32, n = 0;
    umd_rco_image *imgs = (umd_rco_image *)calloc((size_t)cap, sizeof(*imgs));
    if (!imgs) return -1;

    size_t pos = 0;
    while (pos + 24 < len) {
        if (d[pos] != 0x89 || memcmp(d + pos, png_sig, 8) != 0) {
            pos++;
            continue;
        }
        /* Walk PNG chunks to find exact IEND offset */
        size_t c = pos + 8;
        uint32_t w = 0, h = 0;
        int valid = 0;
        while (c + 12 <= len) {
            uint32_t clen = rd32_be(d + c);
            if (c + 12 + (size_t)clen > len) break;
            if (memcmp(d + c + 4, "IHDR", 4) == 0 && clen >= 8) {
                w = rd32_be(d + c + 8);
                h = rd32_be(d + c + 12);
            }
            if (memcmp(d + c + 4, "IEND", 4) == 0) {
                c += 12 + (size_t)clen;
                valid = 1;
                break;
            }
            c += 12 + (size_t)clen;
        }
        if (!valid || c <= pos) {
            pos += 8;
            continue;
        }
        if (n >= cap) {
            cap *= 2;
            umd_rco_image *ni = (umd_rco_image *)realloc(imgs, (size_t)cap * sizeof(*imgs));
            if (!ni) break;
            imgs = ni;
        }
        size_t sz = c - pos;
        umd_rco_image *im = &imgs[n];
        memset(im, 0, sizeof(*im));
        if (n < n_labels)
            snprintf(im->name, sizeof im->name, "%s", tex_labels[n]);
        else
            snprintf(im->name, sizeof im->name, "img_%02d", n);
        im->offset = (uint32_t)pos;
        im->size   = (uint32_t)sz;
        im->width  = w;
        im->height = h;
        im->data   = (uint8_t *)malloc(sz);
        if (im->data) {
            memcpy(im->data, d + pos, sz);
            n++;
        }
        pos = c;
    }

    if (n == 0) {
        free(imgs);
        return 0;
    }
    *out_imgs = imgs;
    *out_count = n;
    return 0;
}

/* ---- ATRAC3+ header helper ----------------------------------------------- */

int umd_parse_atrac3p_hdr(const uint8_t *p, int *sample_rate,
                          int *channels, int *frame_size) {
    if (!p || p[0] != 0x0F || p[1] != 0xD0) return -1;
    uint16_t cfg = rd16_be(p + 2);
    int sr_idx = (cfg >> 13) & 7;
    int ch_idx = (cfg >> 10) & 7;
    int fsz    = ((cfg & 0x3FF) + 1) * 8;
    int sr = 48000;
    if (sr_idx == 0) sr = 32000;
    else if (sr_idx == 1) sr = 44100;
    else if (sr_idx == 2) sr = 48000;
    else return -1;
    if (ch_idx < 1 || ch_idx > 6) return -1;
    if (fsz < 8 || fsz > 8192) return -1;
    if (sample_rate) *sample_rate = sr;
    if (channels)    *channels = ch_idx;
    if (frame_size)  *frame_size = fsz;
    return 0;
}

/* ---- Disc open / close --------------------------------------------------- */

static void set_err(char *errbuf, size_t errlen, const char *msg) {
    if (errbuf && errlen > 0) snprintf(errbuf, errlen, "%s", msg);
}

static void extract_stem(const char *path, char *out, size_t cap) {
    const char *slash = strrchr(path, '/');
    const char *base = slash ? slash + 1 : path;
    const char *dot = strrchr(base, '.');
    size_t n = dot ? (size_t)(dot - base) : strlen(base);
    if (n >= cap) n = cap - 1;
    memcpy(out, base, n);
    out[n] = '\0';
}

int umd_find_clip(const umd_disc *d, const char *name) {
    if (!d || !name) return -1;
    for (int i = 0; i < d->n_clips; i++) {
        if (ieq_str(d->clips[i].clip_name, name)) return i;
    }
    return -1;
}

double umd_playlist_duration_sec(const umd_playlist *pl) {
    if (!pl) return 0.0;
    double total = 0.0;
    for (int i = 0; i < pl->n_items; i++) {
        if (pl->items[i].out_pts_90k > pl->items[i].in_pts_90k)
            total += (double)(pl->items[i].out_pts_90k - pl->items[i].in_pts_90k) / 90000.0;
    }
    return total;
}

static int cmp_clip_name(const void *a, const void *b) {
    return strcmp(((const umd_clip *)a)->clip_name, ((const umd_clip *)b)->clip_name);
}

static int umd_disc_open_fp(FILE *fp, const char *iso_path, umd_disc *out, char *errbuf, size_t errlen) {
    memset(out, 0, sizeof(*out));
    snprintf(out->iso_path, sizeof out->iso_path, "%s", iso_path ? iso_path : "");
    out->fp = fp;

    umd_iso_entry *entries = (umd_iso_entry *)calloc(1024, sizeof(*entries));
    if (!entries) {
        set_err(errbuf, errlen, "Out of memory.");
        umd_disc_close(out);
        return -1;
    }

    int n = umd_iso_list(fp, entries, 1024);
    if (n < 0) {
        set_err(errbuf, errlen, "Not a valid ISO9660 disc image.");
        free(entries);
        umd_disc_close(out);
        return -1;
    }
    if (n > 1024) n = 1024;

    int found_umd_video = 0;
    int found_umd_audio = 0;
    for (int i = 0; i < n; i++) {
        if (entries[i].is_dir && ieq_str(entries[i].path, "/UMD_VIDEO"))
            found_umd_video = 1;
        else if (entries[i].is_dir && ieq_str(entries[i].path, "/UMD_AUDIO"))
            found_umd_audio = 1;
    }
    if (!found_umd_video && !found_umd_audio) {
        set_err(errbuf, errlen, "This ISO does not contain a /UMD_VIDEO or /UMD_AUDIO directory.");
        free(entries);
        umd_disc_close(out);
        return -1;
    }
    const char *media_root = found_umd_video ? "/UMD_VIDEO" : "/UMD_AUDIO";
    out->is_audio_disc = found_umd_video ? 0 : 1;

    char p_sfo[32], p_icon0[32], p_pic1[32], p_pl[32], p_stream[32], p_rco[32], p_clp[32];
    snprintf(p_sfo,    sizeof(p_sfo),    "%s/PARAM.SFO",    media_root);
    snprintf(p_icon0,  sizeof(p_icon0),  "%s/ICON0.PNG",    media_root);
    snprintf(p_pic1,   sizeof(p_pic1),   "%s/PIC1.PNG",     media_root);
    snprintf(p_pl,     sizeof(p_pl),     "%s/PLAYLIST.UMD", media_root);
    snprintf(p_stream, sizeof(p_stream), "%s/STREAM/",      media_root);
    snprintf(p_rco,    sizeof(p_rco),    "%s/RESOURCE/",    media_root);
    snprintf(p_clp,    sizeof(p_clp),    "%s/CLIPINF/",     media_root);
    size_t len_stream = strlen(p_stream);
    size_t len_rco = strlen(p_rco);
    size_t len_clp = strlen(p_clp);

    /* Count & gather clips from <media_root>/STREAM/ */
    int clip_cap = 32;
    out->clips = (umd_clip *)calloc((size_t)clip_cap, sizeof(umd_clip));
    for (int i = 0; i < n; i++) {
        if (entries[i].is_dir) continue;
        const char *p = entries[i].path;
        if (ieq_str(p, "/UMD_DATA.BIN")) {
            uint8_t *b = umd_iso_read_entry(fp, &entries[i]);
            if (b) { parse_umd_data(b, (size_t)entries[i].size, &out->meta); free(b); }
        } else if (ieq_str(p, p_sfo)) {
            uint8_t *b = umd_iso_read_entry(fp, &entries[i]);
            if (b) { parse_sfo(b, (size_t)entries[i].size, &out->meta); free(b); }
        } else if (ieq_str(p, p_icon0)) {
            out->icon0_png = umd_iso_read_entry(fp, &entries[i]);
            if (out->icon0_png) out->icon0_size = (size_t)entries[i].size;
        } else if (ieq_str(p, p_pic1)) {
            out->pic1_png = umd_iso_read_entry(fp, &entries[i]);
            if (out->pic1_png) out->pic1_size = (size_t)entries[i].size;
        } else if (ieq_str(p, p_pl)) {
            uint8_t *b = umd_iso_read_entry(fp, &entries[i]);
            if (b) {
                umd_parse_playlist(b, (size_t)entries[i].size, &out->playlists, &out->n_playlists);
                free(b);
            }
        } else if (strncmp(p, p_stream, len_stream) == 0 && strstr(p, ".MPS")) {
            if (out->n_clips >= clip_cap) {
                clip_cap *= 2;
                umd_clip *nc = (umd_clip *)realloc(out->clips, (size_t)clip_cap * sizeof(umd_clip));
                if (!nc) continue;
                out->clips = nc;
            }
            umd_clip *c = &out->clips[out->n_clips++];
            memset(c, 0, sizeof(*c));
            extract_stem(p, c->clip_name, sizeof(c->clip_name));
            c->mps_lba  = entries[i].lba;
            c->mps_size = entries[i].size;
        } else if (strncmp(p, p_rco, len_rco) == 0 && strstr(p, ".RCO") &&
                   out->n_rco_images == 0) {
            uint8_t *b = umd_iso_read_entry(fp, &entries[i]);
            if (b) {
                const char *sl = strrchr(p, '/');
                snprintf(out->rco_name, sizeof out->rco_name, "%s", sl ? sl + 1 : p);
                umd_parse_rco_pngs(b, (size_t)entries[i].size, &out->rco_images, &out->n_rco_images);
                free(b);
            }
        }
    }

    if (out->n_clips > 1)
        qsort(out->clips, (size_t)out->n_clips, sizeof(umd_clip), cmp_clip_name);
    if (out->meta.music_video != 0)
        out->is_audio_disc = 1;

    /* Attach matching CLIPINF .CLP files */
    for (int i = 0; i < n; i++) {
        if (entries[i].is_dir) continue;
        const char *p = entries[i].path;
        if (strncmp(p, p_clp, len_clp) == 0 && strstr(p, ".CLP")) {
            char stem[16];
            extract_stem(p, stem, sizeof(stem));
            int ci = umd_find_clip(out, stem);
            if (ci >= 0) {
                out->clips[ci].clp_lba  = entries[i].lba;
                out->clips[ci].clp_size = (uint32_t)entries[i].size;
                uint8_t *b = umd_iso_read_entry(fp, &entries[i]);
                if (b) {
                    umd_parse_clp(b, (size_t)entries[i].size, &out->clips[ci]);
                    free(b);
                }
            }
        }
    }

    /* Link playlist items to clip indices */
    for (int i = 0; i < out->n_playlists; i++) {
        for (int j = 0; j < out->playlists[i].n_items; j++) {
            umd_play_item *it = &out->playlists[i].items[j];
            it->clip_index = umd_find_clip(out, it->clip_name);
        }
    }

    free(entries);
    if (out->n_clips == 0) {
        set_err(errbuf, errlen, "No .MPS video streams found in /UMD_VIDEO/STREAM/.");
        umd_disc_close(out);
        return -1;
    }
    return 0;
}

int umd_disc_open(const char *iso_path, umd_disc *out, char *errbuf, size_t errlen) {
    FILE *fp = fopen(iso_path, "rb");
    if (!fp) {
        memset(out, 0, sizeof(*out));
        set_err(errbuf, errlen, "Failed to open ISO file.");
        return -1;
    }
    return umd_disc_open_fp(fp, iso_path, out, errbuf, errlen);
}

int umd_disc_open_fd(int fd, const char *display_name, umd_disc *out,
                     char *errbuf, size_t errlen) {
#ifdef _WIN32
    (void)fd; (void)display_name;
    memset(out, 0, sizeof(*out));
    set_err(errbuf, errlen, "umd_disc_open_fd is not supported on Windows.");
    return -1;
#else
    FILE *fp = fdopen(fd, "rb");
    if (!fp) {
        memset(out, 0, sizeof(*out));
        set_err(errbuf, errlen, "Failed to wrap ISO file descriptor.");
        return -1;
    }
    return umd_disc_open_fp(fp, display_name, out, errbuf, errlen);
#endif
}

#ifndef _WIN32
static int mkdir_p(const char *path) {
    char tmp[1024];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(tmp)) return -1;
    memcpy(tmp, path, n + 1);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

static uint8_t *read_whole_file(const char *path, size_t *out_size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseeko(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    int64_t sz = ftello(f);
    if (sz < 0 || sz > 64 * 1024 * 1024) { fclose(f); return NULL; }
    rewind(f);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz ? (size_t)sz : 1);
    if (!buf) { fclose(f); return NULL; }
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf); fclose(f); return NULL;
    }
    fclose(f);
    if (out_size) *out_size = (size_t)sz;
    return buf;
}

static void sanitize_catalog(const char *in, char *out, size_t cap) {
    size_t k = 0;
    for (size_t i = 0; in && in[i] && k + 1 < cap; i++) {
        char c = in[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out[k++] = c;
        }
    }
    out[k] = '\0';
    if (k == 0 && cap > 12) strcpy(out, "UMD_UNKNOWN");
}

static int ieq_suffix(const char *s, const char *suf) {
    size_t sl = strlen(s), fl = strlen(suf);
    if (sl < fl) return 0;
    return ieq_str(s + (sl - fl), suf);
}
#endif

int umd_extract_iso_fd(int fd, const char *dest_root,
                       char *out_dir, size_t out_dir_cap,
                       umd_extract_cb cb, void *userdata,
                       char *errbuf, size_t errlen) {
#ifdef _WIN32
    (void)fd; (void)dest_root; (void)out_dir; (void)out_dir_cap;
    (void)cb; (void)userdata;
    set_err(errbuf, errlen, "umd_extract_iso_fd is not supported on Windows.");
    return -1;
#else
    FILE *fp = fdopen(fd, "rb");
    if (!fp) {
        set_err(errbuf, errlen, "Failed to open ISO descriptor.");
        return -1;
    }

    umd_iso_entry *entries = (umd_iso_entry *)calloc(1024, sizeof(*entries));
    if (!entries) {
        fclose(fp);
        set_err(errbuf, errlen, "Out of memory.");
        return -1;
    }

    int n = umd_iso_list(fp, entries, 1024);
    if (n < 0) {
        free(entries);
        fclose(fp);
        set_err(errbuf, errlen, "Hey! That's not the correct ISO! Try again!");
        return -2;
    }
    if (n > 1024) n = 1024;

    int found_umd_video = 0;
    int found_umd_audio = 0;
    int has_mps_video = 0;
    int has_mps_audio = 0;
    umd_meta meta;
    memset(&meta, 0, sizeof(meta));
    uint64_t total_bytes = 0;

    for (int i = 0; i < n; i++) {
        if (entries[i].is_dir) {
            if (ieq_str(entries[i].path, "/UMD_VIDEO")) found_umd_video = 1;
            else if (ieq_str(entries[i].path, "/UMD_AUDIO")) found_umd_audio = 1;
            continue;
        }
        const char *p = entries[i].path;
        if (ieq_str(p, "/UMD_DATA.BIN")) {
            uint8_t *b = umd_iso_read_entry(fp, &entries[i]);
            if (b) { parse_umd_data(b, (size_t)entries[i].size, &meta); free(b); }
            total_bytes += entries[i].size;
        } else if (strncmp(p, "/UMD_VIDEO/", 11) == 0) {
            if (ieq_suffix(p, ".MPS")) has_mps_video = 1;
        } else if (strncmp(p, "/UMD_AUDIO/", 11) == 0) {
            if (ieq_suffix(p, ".MPS")) has_mps_audio = 1;
        }
    }

    int use_video = found_umd_video && has_mps_video;
    int use_audio = !use_video && found_umd_audio && has_mps_audio;
    if (!use_video && !use_audio) {
        free(entries);
        fclose(fp);
        set_err(errbuf, errlen, "Hey! That's not the correct ISO! Try again!");
        return -2;
    }
    const char *media_root = use_video ? "/UMD_VIDEO" : "/UMD_AUDIO";
    const char *media_sub  = use_video ? "/UMD_VIDEO/" : "/UMD_AUDIO/";
    size_t media_sub_len   = strlen(media_sub);
    for (int i = 0; i < n; i++) {
        if (!entries[i].is_dir && strncmp(entries[i].path, media_sub, media_sub_len) == 0) {
            total_bytes += entries[i].size;
        }
    }

    char catalog[64];
    sanitize_catalog(meta.disc_id, catalog, sizeof(catalog));

    char target_dir[1024];
    snprintf(target_dir, sizeof(target_dir), "%s/%s", dest_root, catalog);
    if (mkdir_p(target_dir) != 0) {
        free(entries);
        fclose(fp);
        set_err(errbuf, errlen, "Failed to create UMDPlayer extraction directory.");
        return -1;
    }

    const size_t chunk_sz = 256 * 1024;
    uint8_t *chunk = (uint8_t *)malloc(chunk_sz);
    if (!chunk) {
        free(entries);
        fclose(fp);
        set_err(errbuf, errlen, "Out of memory.");
        return -1;
    }

    uint64_t done_bytes = 0;
    int rc = 0;

    for (int i = 0; i < n; i++) {
        const char *p = entries[i].path;
        int want = ieq_str(p, "/UMD_DATA.BIN") || (strncmp(p, media_sub, media_sub_len) == 0) ||
                   ieq_str(p, media_root);
        if (!want) continue;

        char dst[1280];
        snprintf(dst, sizeof(dst), "%s%s", target_dir, p);

        if (entries[i].is_dir) {
            if (mkdir_p(dst) != 0) { rc = -1; break; }
            continue;
        }

        /* Ensure parent directory exists */
        char parent[1280];
        snprintf(parent, sizeof(parent), "%s", dst);
        char *sl = strrchr(parent, '/');
        if (sl) {
            *sl = '\0';
            if (mkdir_p(parent) != 0) { rc = -1; break; }
        }

        if (cb && cb(done_bytes, total_bytes, p + 1, userdata) != 0) {
            set_err(errbuf, errlen, "Import cancelled.");
            rc = -1;
            break;
        }

        if (fseeko(fp, (int64_t)entries[i].lba * UMD_ISO_SECTOR, SEEK_SET) != 0) {
            rc = -1;
            break;
        }
        FILE *of = fopen(dst, "wb");
        if (!of) {
            set_err(errbuf, errlen, "Failed to write extracted file.");
            rc = -1;
            break;
        }

        uint64_t left = entries[i].size;
        uint64_t last_report = done_bytes;
        while (left > 0) {
            size_t to_read = left < chunk_sz ? (size_t)left : chunk_sz;
            size_t got = fread(chunk, 1, to_read, fp);
            if (got != to_read || fwrite(chunk, 1, got, of) != got) {
                set_err(errbuf, errlen, "Disk read/write error during extraction.");
                rc = -1;
                break;
            }
            left -= got;
            done_bytes += got;
            if (cb && (done_bytes - last_report >= 4u * 1024u * 1024u || left == 0)) {
                last_report = done_bytes;
                if (cb(done_bytes, total_bytes, p + 1, userdata) != 0) {
                    set_err(errbuf, errlen, "Import cancelled.");
                    rc = -1;
                    break;
                }
            }
        }
        fclose(of);
        if (rc != 0) break;
    }

    free(chunk);
    free(entries);
    fclose(fp);

    if (rc == 0 && out_dir && out_dir_cap > 0) {
        snprintf(out_dir, out_dir_cap, "%s", target_dir);
    }
    return rc;
#endif
}

int umd_disc_open_dir(const char *dir_path, umd_disc *out,
                      char *errbuf, size_t errlen) {
#ifdef _WIN32
    (void)dir_path;
    memset(out, 0, sizeof(*out));
    set_err(errbuf, errlen, "umd_disc_open_dir is not supported on Windows.");
    return -1;
#else
    memset(out, 0, sizeof(*out));
    if (!dir_path || !*dir_path) {
        set_err(errbuf, errlen, "Empty directory path.");
        return -1;
    }
    snprintf(out->iso_path, sizeof out->iso_path, "%s", dir_path);

    char path[1280];
    size_t sz = 0;

    /* Detect UMD_VIDEO (movie/TV) or UMD_AUDIO (Japanese UMD Music) */
    char stream_dir[1200];
    const char *media_dir = "UMD_VIDEO";
    snprintf(stream_dir, sizeof(stream_dir), "%s/UMD_VIDEO/STREAM", dir_path);
    DIR *sd = opendir(stream_dir);
    if (!sd) {
        media_dir = "UMD_AUDIO";
        out->is_audio_disc = 1;
        snprintf(stream_dir, sizeof(stream_dir), "%s/UMD_AUDIO/STREAM", dir_path);
        sd = opendir(stream_dir);
    }
    if (!sd) {
        set_err(errbuf, errlen, "Missing UMD_VIDEO/STREAM or UMD_AUDIO/STREAM directory.");
        umd_disc_close(out);
        return -1;
    }

    snprintf(path, sizeof(path), "%s/UMD_DATA.BIN", dir_path);
    uint8_t *b = read_whole_file(path, &sz);
    if (b) { parse_umd_data(b, sz, &out->meta); free(b); }

    snprintf(path, sizeof(path), "%s/%s/PARAM.SFO", dir_path, media_dir);
    b = read_whole_file(path, &sz);
    if (b) { parse_sfo(b, sz, &out->meta); free(b); }
    if (out->meta.music_video != 0) out->is_audio_disc = 1;

    snprintf(path, sizeof(path), "%s/%s/ICON0.PNG", dir_path, media_dir);
    out->icon0_png = read_whole_file(path, &out->icon0_size);

    snprintf(path, sizeof(path), "%s/%s/PIC1.PNG", dir_path, media_dir);
    out->pic1_png = read_whole_file(path, &out->pic1_size);

    snprintf(path, sizeof(path), "%s/%s/PLAYLIST.UMD", dir_path, media_dir);
    b = read_whole_file(path, &sz);
    if (b) {
        umd_parse_playlist(b, sz, &out->playlists, &out->n_playlists);
        free(b);
    }
    int clip_cap = 16;
    out->clips = (umd_clip *)calloc((size_t)clip_cap, sizeof(umd_clip));
    struct dirent *de;
    while ((de = readdir(sd)) != NULL) {
        if (de->d_name[0] == '.' || !ieq_suffix(de->d_name, ".MPS")) continue;
        char full[1024];
        snprintf(full, sizeof(full), "%s/%s", stream_dir, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (out->n_clips >= clip_cap) {
            clip_cap *= 2;
            umd_clip *nc = (umd_clip *)realloc(out->clips, (size_t)clip_cap * sizeof(umd_clip));
            if (!nc) break;
            out->clips = nc;
        }
        umd_clip *c = &out->clips[out->n_clips++];
        memset(c, 0, sizeof(*c));
        extract_stem(de->d_name, c->clip_name, sizeof(c->clip_name));
        snprintf(c->mps_path, sizeof(c->mps_path), "%s", full);
        c->mps_lba = 0;
        c->mps_size = (uint64_t)st.st_size;
    }
    closedir(sd);

    if (out->n_clips == 0) {
        set_err(errbuf, errlen, "No .MPS streams found in extracted folder.");
        umd_disc_close(out);
        return -1;
    }
    if (out->n_clips > 1)
        qsort(out->clips, (size_t)out->n_clips, sizeof(umd_clip), cmp_clip_name);
    if (out->meta.music_video != 0)
        out->is_audio_disc = 1;

    /* Attach CLIPINF .CLP files */
    char clp_dir[1200];
    snprintf(clp_dir, sizeof(clp_dir), "%s/%s/CLIPINF", dir_path, media_dir);
    DIR *cd = opendir(clp_dir);
    if (cd) {
        while ((de = readdir(cd)) != NULL) {
            if (de->d_name[0] == '.' || !ieq_suffix(de->d_name, ".CLP")) continue;
            char stem[16];
            extract_stem(de->d_name, stem, sizeof(stem));
            int ci = umd_find_clip(out, stem);
            if (ci >= 0) {
                char full[1400];
                snprintf(full, sizeof(full), "%s/%s", clp_dir, de->d_name);
                b = read_whole_file(full, &sz);
                if (b) {
                    out->clips[ci].clp_size = (uint32_t)sz;
                    umd_parse_clp(b, sz, &out->clips[ci]);
                    free(b);
                }
            }
        }
        closedir(cd);
    }

    /* Load first RESOURCE .RCO */
    char rco_dir[1200];
    snprintf(rco_dir, sizeof(rco_dir), "%s/%s/RESOURCE", dir_path, media_dir);
    DIR *rd = opendir(rco_dir);
    if (rd) {
        while ((de = readdir(rd)) != NULL) {
            if (de->d_name[0] == '.' || !ieq_suffix(de->d_name, ".RCO")) continue;
            char full[1400];
            snprintf(full, sizeof(full), "%s/%s", rco_dir, de->d_name);
            b = read_whole_file(full, &sz);
            if (b) {
                snprintf(out->rco_name, sizeof out->rco_name, "%s", de->d_name);
                umd_parse_rco_pngs(b, sz, &out->rco_images, &out->n_rco_images);
                free(b);
                break;
            }
        }
        closedir(rd);
    }

    for (int i = 0; i < out->n_playlists; i++) {
        for (int j = 0; j < out->playlists[i].n_items; j++) {
            umd_play_item *it = &out->playlists[i].items[j];
            it->clip_index = umd_find_clip(out, it->clip_name);
        }
    }
    return 0;
#endif
}

void umd_disc_close(umd_disc *d) {
    if (!d) return;
    if (d->fp) fclose(d->fp);
    free(d->icon0_png);
    free(d->pic1_png);
    for (int i = 0; i < d->n_clips; i++)
        free(d->clips[i].ep);
    free(d->clips);
    for (int i = 0; i < d->n_playlists; i++) {
        free(d->playlists[i].items);
        free(d->playlists[i].marks);
    }
    free(d->playlists);
    for (int i = 0; i < d->n_rco_images; i++)
        free(d->rco_images[i].data);
    free(d->rco_images);
    memset(d, 0, sizeof(*d));
}

/* ---- Streaming MPEG-PS (.MPS) demuxer ------------------------------------ */

static int64_t parse_pes_ts(const uint8_t *p) {
    int64_t ts = ((int64_t)((p[0] >> 1) & 0x07) << 30) |
                 ((int64_t)p[1] << 22) |
                 ((int64_t)((p[2] >> 1) & 0x7F) << 15) |
                 ((int64_t)p[3] << 7) |
                 ((int64_t)(p[4] >> 1) & 0x7F);
    return ts;
}

static int ensure_cap(uint8_t **buf, size_t *cap, size_t need) {
    if (need <= *cap) return 0;
    size_t nc = *cap ? *cap : 4096;
    while (nc < need) nc *= 2;
    uint8_t *nb = (uint8_t *)realloc(*buf, nc);
    if (!nb) return -1;
    *buf = nb;
    *cap = nc;
    return 0;
}

int umd_demux_open(umd_demux *dm, FILE *fp, const umd_clip *clip,
                   int audio_sub_id, int sub_sub_id) {
    memset(dm, 0, sizeof(*dm));
    if (clip->mps_path[0] != '\0') {
        dm->own_fp = fopen(clip->mps_path, "rb");
        if (!dm->own_fp) return -1;
        dm->fp = dm->own_fp;
    } else {
        dm->fp = fp;
    }
    dm->clip = clip;
    dm->total_sectors = (clip->mps_size + UMD_ISO_SECTOR - 1) / UMD_ISO_SECTOR;
    dm->audio_sub_id = audio_sub_id;
    dm->sub_sub_id   = sub_sub_id;
    dm->aud_pts = -1;
    dm->sub_pts = -1;
    dm->read_buf_cap = 512; /* 1 MiB read-ahead for smooth streaming (esp. Android SAF) */
    dm->read_buf = (uint8_t *)malloc(dm->read_buf_cap * UMD_ISO_SECTOR);
    if (!dm->read_buf) {
        if (dm->own_fp) { fclose(dm->own_fp); dm->own_fp = NULL; }
        return -1;
    }
    return 0;
}

void umd_demux_close(umd_demux *dm) {
    if (!dm) return;
    if (dm->own_fp) fclose(dm->own_fp);
    free(dm->read_buf);
    free(dm->vid_buf);
    free(dm->aud_acc);
    free(dm->sub_buf);
    memset(dm, 0, sizeof(*dm));
}

void umd_demux_seek_sector(umd_demux *dm, uint64_t sector) {
    if (!dm) return;
    if (sector > dm->total_sectors) sector = dm->total_sectors;
    dm->cur_sector = sector;
    dm->read_buf_pos = 0;
    dm->read_buf_len = 0;
    dm->in_pack = 0;
    dm->pack_pos = 0;
    dm->aud_len = 0;
    dm->aud_pts = -1;
    dm->aud_fsz = 0;
    dm->sub_len = 0;
    dm->sub_expected = 0;
    dm->sub_pts = -1;
    dm->pending_audio_flush = 0;
}

static int read_next_pack(umd_demux *dm) {
    if (dm->read_buf_pos >= dm->read_buf_len) {
        if (dm->cur_sector >= dm->total_sectors) return 0; /* EOF */
        uint64_t rem = dm->total_sectors - dm->cur_sector;
        size_t want = rem < dm->read_buf_cap ? (size_t)rem : dm->read_buf_cap;
        int64_t byte_off = (int64_t)(dm->clip->mps_lba + dm->cur_sector) * UMD_ISO_SECTOR;
        if (fseeko(dm->fp, byte_off, SEEK_SET) != 0) return -1;
        size_t got = fread(dm->read_buf, UMD_ISO_SECTOR, want, dm->fp);
        if (got == 0) return 0;
        dm->cur_sector += got;
        dm->read_buf_pos = 0;
        dm->read_buf_len = got;
    }
    memcpy(dm->pack, dm->read_buf + dm->read_buf_pos * UMD_ISO_SECTOR, UMD_ISO_SECTOR);
    dm->read_buf_pos++;
    return 1;
}

static int pop_audio_frame(umd_demux *dm, umd_packet *out) {
    while (dm->aud_len >= 8) {
        /* Resync on 0x0F 0xD0 */
        size_t sync = 0;
        while (sync + 1 < dm->aud_len && !(dm->aud_acc[sync] == 0x0F && dm->aud_acc[sync + 1] == 0xD0))
            sync++;
        if (sync > 0) {
            memmove(dm->aud_acc, dm->aud_acc + sync, dm->aud_len - sync);
            dm->aud_len -= sync;
            if (dm->aud_len < 8) return 0;
        }
        int sr = 48000, ch = 2, fsz = 0;
        if (umd_parse_atrac3p_hdr(dm->aud_acc, &sr, &ch, &fsz) != 0) {
            memmove(dm->aud_acc, dm->aud_acc + 2, dm->aud_len - 2);
            dm->aud_len -= 2;
            continue;
        }
        size_t need = 8 + (size_t)fsz;
        if (dm->aud_len < need) return 0;

        /* Copy payload into vid_buf? No, return direct pointer after shifting?
         * Better: copy into a temporary tail inside aud_cap? Actually just use vid_buf as scratch! */
        if (ensure_cap(&dm->vid_buf, &dm->vid_cap, (size_t)fsz) != 0) return -1;
        memcpy(dm->vid_buf, dm->aud_acc + 8, (size_t)fsz);

        int64_t pts = dm->aud_pts;
        if (dm->aud_pts >= 0) {
            /* Advance PTS by 2048 samples per ATRAC3+ frame */
            dm->aud_pts += (int64_t)(2048.0 * 90000.0 / (double)sr);
        }
        memmove(dm->aud_acc, dm->aud_acc + need, dm->aud_len - need);
        dm->aud_len -= need;

        out->type = UMD_PKT_AUDIO;
        out->sub_id = (uint8_t)dm->audio_sub_id;
        out->pts_90k = pts;
        out->dts_90k = pts;
        out->sample_rate = sr;
        out->channels = ch;
        out->frame_size = fsz;
        out->data = dm->vid_buf;
        out->size = (size_t)fsz;
        return 1;
    }
    return 0;
}

int umd_demux_next(umd_demux *dm, umd_packet *out) {
    memset(out, 0, sizeof(*out));
    out->pts_90k = -1;
    out->dts_90k = -1;

    /* Drain any complete queued ATRAC3+ frames before advancing */
    if (dm->pending_audio_flush) {
        int r = pop_audio_frame(dm, out);
        if (r == 1) return 1;
        dm->pending_audio_flush = 0;
    }

    for (;;) {
        if (!dm->in_pack) {
            int r = read_next_pack(dm);
            if (r <= 0) return r;
            if (dm->pack[0] != 0x00 || dm->pack[1] != 0x00 ||
                dm->pack[2] != 0x01 || dm->pack[3] != 0xBA) {
                continue;
            }
            size_t stuff = dm->pack[13] & 0x07;
            dm->pack_pos = 14 + stuff;
            dm->in_pack = 1;
        }

        while (dm->pack_pos + 6 <= UMD_ISO_SECTOR) {
            const uint8_t *p = dm->pack + dm->pack_pos;
            if (p[0] != 0x00 || p[1] != 0x00 || p[2] != 0x01) {
                break;
            }
            uint8_t sid = p[3];
            uint16_t plen = rd16_be(p + 4);
            size_t pe = dm->pack_pos + 6 + (size_t)plen;
            if (pe > UMD_ISO_SECTOR) pe = UMD_ISO_SECTOR;
            dm->pack_pos = pe;

            if (sid == 0xBB || sid == 0xBE || sid == 0xBF) {
                continue;
            }
            if (sid == 0xE0) {
                if (p + 9 > dm->pack + pe) continue;
                uint8_t flags = p[7];
                uint8_t hlen  = p[8];
                size_t pay_off = 9 + (size_t)hlen;
                if (p + pay_off >= dm->pack + pe) continue;

                int64_t pts = -1, dts = -1;
                if ((flags & 0x80) && hlen >= 5) pts = parse_pes_ts(p + 9);
                if ((flags & 0x40) && hlen >= 10) dts = parse_pes_ts(p + 14);

                const uint8_t *pay = p + pay_off;
                size_t pay_len = (size_t)((dm->pack + pe) - pay);
                if (pay_len == 0) continue;
                if (ensure_cap(&dm->vid_buf, &dm->vid_cap, pay_len) != 0) return -1;
                memcpy(dm->vid_buf, pay, pay_len);

                out->type = UMD_PKT_VIDEO;
                out->sub_id = 0;
                out->pts_90k = pts;
                out->dts_90k = dts;
                out->data = dm->vid_buf;
                out->size = pay_len;
                return 1;
            }
            if (sid == 0xBD) {
                if (p + 9 > dm->pack + pe) continue;
                uint8_t flags = p[7];
                uint8_t hlen  = p[8];
                size_t pay_off = 9 + (size_t)hlen;
                if (p + pay_off + 4 > dm->pack + pe) continue;

                int64_t pts = -1;
                if ((flags & 0x80) && hlen >= 5) pts = parse_pes_ts(p + 9);
                const uint8_t *pay = p + pay_off;
                size_t pay_len = (size_t)((dm->pack + pe) - pay);
                uint8_t sub_id = pay[0];

                /* Audio stream */
                if (dm->audio_sub_id >= 0 && sub_id == (uint8_t)dm->audio_sub_id && pay_len > 4) {
                    const uint8_t *ap = pay + 4;
                    size_t al = pay_len - 4;
                    if (pts >= 0) {
                        /* Only reset anchor PTS if we're close to a frame start or buffer is empty */
                        if (dm->aud_len == 0 || (al >= 2 && ap[0] == 0x0F && ap[1] == 0xD0))
                            dm->aud_pts = pts;
                    }
                    if (ensure_cap(&dm->aud_acc, &dm->aud_cap, dm->aud_len + al) != 0) return -1;
                    memcpy(dm->aud_acc + dm->aud_len, ap, al);
                    dm->aud_len += al;
                    int r = pop_audio_frame(dm, out);
                    if (r == 1) {
                        dm->pending_audio_flush = 1;
                        return 1;
                    }
                    continue;
                }

                /* Subtitle PNG stream */
                if (dm->sub_sub_id >= 0 && sub_id == (uint8_t)dm->sub_sub_id && pay_len > 2) {
                    /* Start packet:  4-byte header (sub_id, 00, 00, 00) + len(2) + "0088"(4) + dur(4) + x(2) + y(2) + w(2) + pad(2) + PNG
                     * Cont. packet:  2-byte header (sub_id, 00) + raw PNG continuation bytes! */
                    if (pay_len >= 22 && memcmp(pay + 6, "0088", 4) == 0) {
                        uint16_t sub_len = rd16_be(pay + 4);
                        dm->sub_dur = rd32_be(pay + 10);
                        dm->sub_x   = rd16_be(pay + 14);
                        dm->sub_y   = rd16_be(pay + 16);
                        dm->sub_w   = rd16_be(pay + 18);
                        dm->sub_pts = pts;
                        dm->sub_cur_id = sub_id;
                        dm->sub_len = 0;
                        dm->sub_expected = (sub_len > 16) ? (size_t)(sub_len - 16) : 0;
                        size_t png_avail = pay_len - 22;
                        if (ensure_cap(&dm->sub_buf, &dm->sub_cap, png_avail + 4096) != 0) return -1;
                        memcpy(dm->sub_buf, pay + 22, png_avail);
                        dm->sub_len = png_avail;
                    } else if (dm->sub_expected > 0 && sub_id == dm->sub_cur_id) {
                        const uint8_t *cp = pay + 2;
                        size_t cl = pay_len - 2;
                        if (ensure_cap(&dm->sub_buf, &dm->sub_cap, dm->sub_len + cl) != 0) return -1;
                        memcpy(dm->sub_buf + dm->sub_len, cp, cl);
                        dm->sub_len += cl;
                    }

                    /* Emit once we have the full PNG (verify IEND + 4-byte CRC) */
                    if (dm->sub_expected > 0 && dm->sub_len >= dm->sub_expected) {
                        size_t emit_len = dm->sub_len;
                        if (emit_len >= 16 && memcmp(dm->sub_buf, "\x89PNG\r\n\x1a\n", 8) == 0) {
                            size_t c = 8;
                            while (c + 12 <= emit_len) {
                                uint32_t cl = rd32_be(dm->sub_buf + c);
                                if (c + 12 + cl > emit_len) break;
                                if (memcmp(dm->sub_buf + c + 4, "IEND", 4) == 0) {
                                    emit_len = c + 12 + cl;
                                    break;
                                }
                                c += 12 + cl;
                            }
                            out->type = UMD_PKT_SUB;
                            out->sub_id = sub_id;
                            out->pts_90k = dm->sub_pts;
                            out->dur_90k = dm->sub_dur;
                            out->sub_x = dm->sub_x;
                            out->sub_y = dm->sub_y;
                            out->sub_w = dm->sub_w;
                            out->data = dm->sub_buf;
                            out->size = emit_len;
                            dm->sub_expected = 0;
                            dm->sub_len = 0;
                            return 1;
                        }
                        dm->sub_expected = 0;
                        dm->sub_len = 0;
                    }
                    continue;
                }
            }
        }
        dm->in_pack = 0;
    }
}
