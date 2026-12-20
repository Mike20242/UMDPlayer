/* psprecomp-umdplayer — Native Linux GUI player for PSP UMD Video ISOs.
 *
 * Flow:
 *   1. Welcome / Import screen -> prompts user to open or drag-and-drop a UMD Video .iso
 *   2. Disc Menu screen        -> shows ICON0/PIC1 artwork, title, playlists, episodes/chapters,
 *                                 audio & subtitle selectors, and extracted RCO menu sprites
 *   3. Playback screen         -> H.264 720x480 video + ATRAC3+ audio + PNG subtitle overlay,
 *                                 EP-map seeking, live track switching, fullscreen, OSD controls
 */

#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64

#include "psprecomp/umd_video.h"
#include "font_util.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/pixfmt.h>
#include <libavutil/channel_layout.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Color palette (modern cinema dark theme) ---------------------------- */

static const SDL_Color COL_BG       = {  13,  16,  23, 255 };
static const SDL_Color COL_PANEL    = {  22,  27,  38, 232 };
static const SDL_Color COL_CARD     = {  30,  37,  52, 240 };
static const SDL_Color COL_CARD_HOV = {  44,  56,  80, 250 };
static const SDL_Color COL_ACCENT   = {  56, 152, 255, 255 };
static const SDL_Color COL_ACCENT_H = {  90, 174, 255, 255 };
static const SDL_Color COL_TEXT     = { 242, 245, 252, 255 };
static const SDL_Color COL_MUTED    = { 155, 168, 192, 255 };
static const SDL_Color COL_ERR_BG   = {  72,  24,  28, 240 };
static const SDL_Color COL_ERR_TXT  = { 255, 180, 180, 255 };
static const SDL_Color COL_BORDER   = {  58,  72,  98, 255 };

/* ---- App state ----------------------------------------------------------- */

typedef enum {
    SCREEN_IMPORT = 0,
    SCREEN_MENU   = 1,
    SCREEN_PLAY   = 2,
} app_screen;

typedef enum {
    TAB_PLAYLISTS = 0,
    TAB_EPISODES  = 1,
    TAB_SETUP     = 2,
    TAB_RCO       = 3,
} menu_tab;

typedef struct {
    SDL_Texture *tex;
    int w, h;
} img_tex;

/* Decoded subtitle overlay handed from worker -> UI thread */
typedef struct {
    uint8_t *rgba;
    int      w, h;
    double   start_sec;
    double   end_sec;
    int      sub_x, sub_y;
    int      valid;
} sub_overlay;

/* Decoded video frame handed from worker -> UI thread */
#define VF_QUEUE_CAP 6

typedef struct {
    uint8_t *y, *u, *v;
    int      w, h;
    int      sar_num, sar_den;
    double   pts_sec;
} video_frame;

/* Playback worker state (shared under mutex) */
typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t  cv;
    pthread_t       thread;
    int             running;
    int             stop_req;
    int             paused;
    int             eof;

    /* Seek request (in seconds from clip start) */
    int             seek_req;
    double          seek_target_sec;

    /* Track change request */
    int             audio_sub_id;
    int             sub_sub_id;
    int             reopen_req;

    /* Active clip / playlist range */
    FILE           *iso_fp;
    const umd_clip *clip;
    double          clip_start_sec;
    double          clip_end_sec;
    double          base_pts_sec; /* e.g. 1.0s on UMD Video */

    /* Audio output (48kHz stereo S16) */
    SDL_AudioStream *audio_stream;
    int              has_audio;
    double           audio_anchor_sec;
    uint64_t         audio_samples_pushed;

    /* Video frame ring buffer */
    video_frame      vf_q[VF_QUEUE_CAP];
    int              vf_head, vf_tail, vf_count;

    /* Latest subtitle overlay */
    sub_overlay      sub;
    int              sub_dirty;

    /* Clock tracking */
    double           cur_pts_sec;
    double           wall_start_sec;
    int              wall_anchored;
    uint64_t         frames_decoded;
} player_ctx;

typedef struct {
    SDL_Window   *win;
    SDL_Renderer *ren;
    font_ctx     *font;
    int           win_w, win_h;
    int           quit;
    int           fullscreen;

    app_screen    screen;
    menu_tab      tab;
    int           scroll_y;
    char          err_msg[256];

    /* Async ISO path from SDL file dialog / drop event */
    pthread_mutex_t open_mu;
    char            pending_iso[1024];
    int             has_pending_iso;

    /* Loaded disc */
    umd_disc      disc;
    int           disc_loaded;
    img_tex       tex_icon0;
    img_tex       tex_pic1;
    img_tex      *tex_rco;
    int           n_tex_rco;

    /* Disc-wide selected tracks (default JA audio, subs OFF) */
    int           sel_audio_idx; /* index into main clip's audio tracks */
    int           sel_sub_idx;   /* -1 = Off, else index into main clip's sub tracks */

    /* Active playback */
    int           active_pl_idx;
    int           active_clip_idx;
    char          now_playing_label[128];
    player_ctx    pl;

    /* UI-side textures for live video + subtitle */
    SDL_Texture  *vid_tex;
    int           vid_w, vid_h;
    int           vid_sar_num, vid_sar_den;
    SDL_Texture  *sub_tex;
    int           sub_w, sub_h;
    int           sub_x, sub_y;
    double        sub_start_sec, sub_end_sec;
    int           sub_active;

    /* OSD & input state */
    Uint64        last_ui_activity_ms;
    int           dragging_seek;
    float         mouse_x, mouse_y;
    int           mouse_clicked;
    int           mouse_down;
} app_ctx;

/* ---- Helpers ------------------------------------------------------------- */

static void fmt_time(double sec, char *out, size_t cap) {
    if (sec < 0.0) sec = 0.0;
    int total = (int)sec;
    int h = total / 3600;
    int m = (total % 3600) / 60;
    int s = total % 60;
    if (h > 0) snprintf(out, cap, "%d:%02d:%02d", h, m, s);
    else       snprintf(out, cap, "%02d:%02d", m, s);
}

static const char *lang_label(const char *code) {
    if (!code || !code[0]) return "Unknown";
    if (strcmp(code, "ja") == 0) return "Japanese (JA)";
    if (strcmp(code, "en") == 0) return "English (EN)";
    if (strcmp(code, "fr") == 0) return "French (FR)";
    if (strcmp(code, "de") == 0) return "German (DE)";
    if (strcmp(code, "es") == 0) return "Spanish (ES)";
    if (strcmp(code, "zh") == 0) return "Chinese (ZH)";
    if (strcmp(code, "ko") == 0) return "Korean (KO)";
    return code;
}

static const char *pretty_pl_name(const char *raw, char *buf, size_t cap) {
    if (!raw || !*raw) return "Untitled";
    if (strcmp(raw, "1_Blk") == 0)     return "Spacer (Black)";
    if (strcmp(raw, "2_Pre") == 0)     return "Opening / Warning";
    if (strcmp(raw, "3_Main") == 0)    return "Play Full Feature";
    if (strcmp(raw, "4_tokuten") == 0) return "Bonus Feature (特典)";
    if (strcmp(raw, "5_Still") == 0)   return "Still Gallery";
    /* Strip leading digits + underscore, e.g. "6_Ep1" -> "Episode 1" */
    const char *ep = strstr(raw, "_Ep");
    if (ep) {
        snprintf(buf, cap, "Episode %s", ep + 3);
        return buf;
    }
    const char *us = strchr(raw, '_');
    if (us && us[1]) {
        snprintf(buf, cap, "%s", us + 1);
        return buf;
    }
    return raw;
}

static int hit_rect(const SDL_FRect *r, float mx, float my) {
    return mx >= r->x && mx <= r->x + r->w && my >= r->y && my <= r->y + r->h;
}

static void fill_rect(SDL_Renderer *r, SDL_FRect rc, SDL_Color c) {
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
    SDL_RenderFillRect(r, &rc);
}

static void stroke_rect(SDL_Renderer *r, SDL_FRect rc, SDL_Color c) {
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
    SDL_RenderRect(r, &rc);
}

/* ---- PNG decoder via FFmpeg (returns owned RGBA buffer) ------------------ */

static uint8_t *decode_png_rgba(const uint8_t *png, size_t len, int *out_w, int *out_h) {
    if (!png || len < 24) return NULL;
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_PNG);
    if (!codec) return NULL;
    AVCodecContext *cc = avcodec_alloc_context3(codec);
    if (!cc) return NULL;
    if (avcodec_open2(cc, codec, NULL) < 0) {
        avcodec_free_context(&cc);
        return NULL;
    }

    AVPacket *pkt = av_packet_alloc();
    AVFrame *fr = av_frame_alloc();
    uint8_t *rgba = NULL;
    if (pkt && fr) {
        if (av_new_packet(pkt, (int)len) == 0) {
            memcpy(pkt->data, png, len);
            if (avcodec_send_packet(cc, pkt) == 0 && avcodec_receive_frame(cc, fr) == 0) {
                int w = fr->width, h = fr->height;
                struct SwsContext *sws = sws_getContext(
                    w, h, (enum AVPixelFormat)fr->format,
                    w, h, AV_PIX_FMT_RGBA, SWS_BILINEAR, NULL, NULL, NULL);
                if (sws) {
                    rgba = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
                    if (rgba) {
                        uint8_t *dst[4] = { rgba, NULL, NULL, NULL };
                        int stride[4] = { w * 4, 0, 0, 0 };
                        sws_scale(sws, (const uint8_t *const *)fr->data, fr->linesize,
                                  0, h, dst, stride);
                        if (out_w) *out_w = w;
                        if (out_h) *out_h = h;
                    }
                    sws_freeContext(sws);
                }
            }
        }
    }
    av_frame_free(&fr);
    av_packet_free(&pkt);
    avcodec_free_context(&cc);
    return rgba;
}

static img_tex load_png_tex(SDL_Renderer *ren, const uint8_t *png, size_t len) {
    img_tex t = { NULL, 0, 0 };
    int w = 0, h = 0;
    uint8_t *rgba = decode_png_rgba(png, len, &w, &h);
    if (!rgba) return t;
    t.tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (t.tex) {
        SDL_SetTextureBlendMode(t.tex, SDL_BLENDMODE_BLEND);
        SDL_UpdateTexture(t.tex, NULL, rgba, w * 4);
        t.w = w;
        t.h = h;
    }
    free(rgba);
    return t;
}

static void free_img_tex(img_tex *t) {
    if (t->tex) SDL_DestroyTexture(t->tex);
    t->tex = NULL; t->w = 0; t->h = 0;
}

/* ---- Track helpers ------------------------------------------------------- */

static int clip_audio_count(const umd_clip *c) {
    int n = 0;
    for (int i = 0; i < c->n_streams; i++)
        if (c->streams[i].kind == UMD_STREAM_AUDIO) n++;
    return n;
}

static const umd_stream_desc *clip_audio_at(const umd_clip *c, int idx) {
    int n = 0;
    for (int i = 0; i < c->n_streams; i++) {
        if (c->streams[i].kind == UMD_STREAM_AUDIO) {
            if (n == idx) return &c->streams[i];
            n++;
        }
    }
    return NULL;
}

static int clip_sub_count(const umd_clip *c) {
    int n = 0;
    for (int i = 0; i < c->n_streams; i++)
        if (c->streams[i].kind == UMD_STREAM_SUB) n++;
    return n;
}

static const umd_stream_desc *clip_sub_at(const umd_clip *c, int idx) {
    int n = 0;
    for (int i = 0; i < c->n_streams; i++) {
        if (c->streams[i].kind == UMD_STREAM_SUB) {
            if (n == idx) return &c->streams[i];
            n++;
        }
    }
    return NULL;
}

static int find_main_clip_index(const umd_disc *d) {
    int best = 0;
    uint64_t best_sz = 0;
    for (int i = 0; i < d->n_clips; i++) {
        if (d->clips[i].mps_size > best_sz) {
            best_sz = d->clips[i].mps_size;
            best = i;
        }
    }
    return best;
}

/* ---- Background demux + decode worker thread ----------------------------- */

static void vf_free(video_frame *vf) {
    free(vf->y); free(vf->u); free(vf->v);
    memset(vf, 0, sizeof(*vf));
}

static void vf_queue_clear(player_ctx *pl) {
    for (int i = 0; i < VF_QUEUE_CAP; i++)
        vf_free(&pl->vf_q[i]);
    pl->vf_head = pl->vf_tail = pl->vf_count = 0;
}

static void copy_yuv_frame(const AVFrame *fr, video_frame *dst, struct SwsContext **sws_ptr,
                           int *sws_w, int *sws_h, int *sws_fmt) {
    int w = fr->width, h = fr->height;
    dst->w = w; dst->h = h;
    dst->sar_num = fr->sample_aspect_ratio.num > 0 ? fr->sample_aspect_ratio.num : 1;
    dst->sar_den = fr->sample_aspect_ratio.den > 0 ? fr->sample_aspect_ratio.den : 1;

    int cw = (w + 1) / 2, ch = (h + 1) / 2;
    dst->y = (uint8_t *)malloc((size_t)w * (size_t)h);
    dst->u = (uint8_t *)malloc((size_t)cw * (size_t)ch);
    dst->v = (uint8_t *)malloc((size_t)cw * (size_t)ch);
    if (!dst->y || !dst->u || !dst->v) return;

    if (fr->format == AV_PIX_FMT_YUV420P || fr->format == AV_PIX_FMT_YUVJ420P) {
        for (int r = 0; r < h; r++)
            memcpy(dst->y + (size_t)r * w, fr->data[0] + (size_t)r * fr->linesize[0], (size_t)w);
        for (int r = 0; r < ch; r++) {
            memcpy(dst->u + (size_t)r * cw, fr->data[1] + (size_t)r * fr->linesize[1], (size_t)cw);
            memcpy(dst->v + (size_t)r * cw, fr->data[2] + (size_t)r * fr->linesize[2], (size_t)cw);
        }
    } else {
        if (!*sws_ptr || *sws_w != w || *sws_h != h || *sws_fmt != fr->format) {
            if (*sws_ptr) sws_freeContext(*sws_ptr);
            *sws_ptr = sws_getContext(w, h, (enum AVPixelFormat)fr->format,
                                      w, h, AV_PIX_FMT_YUV420P, SWS_BILINEAR, NULL, NULL, NULL);
            *sws_w = w; *sws_h = h; *sws_fmt = fr->format;
        }
        if (*sws_ptr) {
            uint8_t *d[4] = { dst->y, dst->u, dst->v, NULL };
            int ds[4] = { w, cw, cw, 0 };
            sws_scale(*sws_ptr, (const uint8_t *const *)fr->data, fr->linesize, 0, h, d, ds);
        }
    }
}

static void *player_thread_main(void *arg) {
    player_ctx *pl = (player_ctx *)arg;

    const AVCodec *v_codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    AVCodecContext *v_ctx = v_codec ? avcodec_alloc_context3(v_codec) : NULL;
    AVCodecParserContext *v_parser = av_parser_init(AV_CODEC_ID_H264);
    if (v_ctx) {
        v_ctx->thread_count = 2;
        avcodec_open2(v_ctx, v_codec, NULL);
    }

    const AVCodec *a_codec = avcodec_find_decoder(AV_CODEC_ID_ATRAC3P);
    AVCodecContext *a_ctx = NULL;
    SwrContext *swr = NULL;
    int a_opened_sr = 0, a_opened_ch = 0, a_opened_fsz = 0;

    struct SwsContext *sws_v = NULL;
    int sws_w = 0, sws_h = 0, sws_fmt = -1;

    AVPacket *pkt = av_packet_alloc();
    AVFrame  *v_fr = av_frame_alloc();
    AVFrame  *a_fr = av_frame_alloc();

    umd_demux dm;
    int dm_open = 0;
    double last_v_pts = pl->clip_start_sec;
    int drop_until_pts = 0;
    double target_drop_sec = 0.0;

    pthread_mutex_lock(&pl->mu);
    const umd_clip *clip = pl->clip;
    FILE *fp = pl->iso_fp;
    int a_sub = pl->audio_sub_id;
    int s_sub = pl->sub_sub_id;
    double start_sec = pl->clip_start_sec;
    double base_pts = pl->base_pts_sec;
    pthread_mutex_unlock(&pl->mu);

    if (fp && clip && umd_demux_open(&dm, fp, clip, a_sub, s_sub) == 0) {
        dm_open = 1;
        uint32_t actual_pts = 0;
        uint32_t sec = umd_clip_seek_sector(clip, (uint32_t)((start_sec + base_pts) * 90000.0), &actual_pts);
        umd_demux_seek_sector(&dm, sec);
        if (start_sec > 0.5) {
            drop_until_pts = 1;
            target_drop_sec = start_sec;
        }
        last_v_pts = start_sec;
    }

    for (;;) {
        pthread_mutex_lock(&pl->mu);
        if (pl->stop_req) {
            pthread_mutex_unlock(&pl->mu);
            break;
        }
        if (pl->seek_req || pl->reopen_req) {
            double seek_s = pl->seek_target_sec;
            int do_seek = pl->seek_req;
            a_sub = pl->audio_sub_id;
            s_sub = pl->sub_sub_id;
            pl->seek_req = 0;
            pl->reopen_req = 0;
            pl->eof = 0;
            vf_queue_clear(pl);
            free(pl->sub.rgba);
            memset(&pl->sub, 0, sizeof(pl->sub));
            pl->sub_dirty = 1;
            pl->audio_samples_pushed = 0;
            pl->audio_anchor_sec = do_seek ? seek_s : pl->cur_pts_sec;
            pl->cur_pts_sec = pl->audio_anchor_sec;
            pl->wall_anchored = 0;
            if (pl->audio_stream) SDL_ClearAudioStream(pl->audio_stream);
            pthread_mutex_unlock(&pl->mu);

            if (dm_open) {
                dm.audio_sub_id = a_sub;
                dm.sub_sub_id = s_sub;
                double tgt = do_seek ? seek_s : pl->cur_pts_sec;
                uint32_t actual_pts = 0;
                uint32_t sector = umd_clip_seek_sector(clip, (uint32_t)((tgt + base_pts) * 90000.0), &actual_pts);
                umd_demux_seek_sector(&dm, sector);
                if (v_ctx) avcodec_flush_buffers(v_ctx);
                if (v_parser) {
                    av_parser_close(v_parser);
                    v_parser = av_parser_init(AV_CODEC_ID_H264);
                }
                if (a_ctx) avcodec_flush_buffers(a_ctx);
                last_v_pts = tgt;
                drop_until_pts = (tgt > 0.25) ? 1 : 0;
                target_drop_sec = tgt;
            }
            continue;
        }
        /* Backpressure: wait if paused or video queue is full */
        if (pl->paused || pl->vf_count >= VF_QUEUE_CAP) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 15 * 1000 * 1000;
            if (ts.tv_nsec >= 1000000000) { ts.tv_sec += 1; ts.tv_nsec -= 1000000000; }
            pthread_cond_timedwait(&pl->cv, &pl->mu, &ts);
            pthread_mutex_unlock(&pl->mu);
            continue;
        }
        pthread_mutex_unlock(&pl->mu);

        if (!dm_open) break;

        umd_packet up;
        int rr = umd_demux_next(&dm, &up);
        if (rr <= 0) {
            pthread_mutex_lock(&pl->mu);
            pl->eof = 1;
            pthread_mutex_unlock(&pl->mu);
            SDL_Delay(20);
            continue;
        }

        if (up.type == UMD_PKT_VIDEO && v_ctx && v_parser) {
            const uint8_t *in_p = up.data;
            int in_sz = (int)up.size;
            int64_t pkt_pts = (up.pts_90k >= 0) ? up.pts_90k : AV_NOPTS_VALUE;
            int64_t pkt_dts = (up.dts_90k >= 0) ? up.dts_90k : AV_NOPTS_VALUE;

            while (in_sz > 0) {
                uint8_t *out_p = NULL;
                int out_sz = 0;
                int used = av_parser_parse2(v_parser, v_ctx, &out_p, &out_sz,
                                            in_p, in_sz, pkt_pts, pkt_dts, 0);
                if (used < 0) break;
                in_p += used;
                in_sz -= used;
                pkt_pts = AV_NOPTS_VALUE;
                pkt_dts = AV_NOPTS_VALUE;

                if (out_sz > 0) {
                    pkt->data = out_p;
                    pkt->size = out_sz;
                    pkt->pts = v_parser->pts;
                    pkt->dts = v_parser->dts;
                    if (avcodec_send_packet(v_ctx, pkt) == 0) {
                        while (avcodec_receive_frame(v_ctx, v_fr) == 0) {
                            double fpts = last_v_pts;
                            if (v_fr->best_effort_timestamp != AV_NOPTS_VALUE) {
                                fpts = (double)v_fr->best_effort_timestamp / 90000.0 - base_pts;
                            } else if (v_fr->pts != AV_NOPTS_VALUE) {
                                fpts = (double)v_fr->pts / 90000.0 - base_pts;
                            } else {
                                fpts += 1.0 / 29.97;
                            }
                            if (fpts < 0.0) fpts = 0.0;
                            last_v_pts = fpts;

                            if (drop_until_pts && fpts + 0.15 < target_drop_sec) {
                                av_frame_unref(v_fr);
                                continue;
                            }
                            drop_until_pts = 0;

                            if (pl->clip_end_sec > pl->clip_start_sec + 1.0 &&
                                fpts > pl->clip_end_sec + 0.5) {
                                pthread_mutex_lock(&pl->mu);
                                pl->eof = 1;
                                pthread_mutex_unlock(&pl->mu);
                                av_frame_unref(v_fr);
                                break;
                            }

                            video_frame vf;
                            memset(&vf, 0, sizeof(vf));
                            vf.pts_sec = fpts;
                            copy_yuv_frame(v_fr, &vf, &sws_v, &sws_w, &sws_h, &sws_fmt);
                            av_frame_unref(v_fr);

                            pthread_mutex_lock(&pl->mu);
                            if (pl->vf_count < VF_QUEUE_CAP) {
                                pl->vf_q[pl->vf_tail] = vf;
                                pl->vf_tail = (pl->vf_tail + 1) % VF_QUEUE_CAP;
                                pl->vf_count++;
                                pl->frames_decoded++;
                            } else {
                                vf_free(&vf);
                            }
                            pthread_mutex_unlock(&pl->mu);
                        }
                    }
                }
            }
        } else if (up.type == UMD_PKT_AUDIO && a_codec) {
            double apts = (up.pts_90k >= 0) ? ((double)up.pts_90k / 90000.0 - base_pts) : last_v_pts;
            if (drop_until_pts && apts + 0.15 < target_drop_sec) continue;

            if (!a_ctx || a_opened_sr != up.sample_rate || a_opened_ch != up.channels || a_opened_fsz != up.frame_size) {
                if (a_ctx) avcodec_free_context(&a_ctx);
                if (swr) swr_free(&swr);
                a_ctx = avcodec_alloc_context3(a_codec);
                if (a_ctx) {
                    a_ctx->sample_rate = up.sample_rate;
                    av_channel_layout_default(&a_ctx->ch_layout, up.channels);
                    a_ctx->block_align = up.frame_size;
                    if (avcodec_open2(a_ctx, a_codec, NULL) < 0) {
                        avcodec_free_context(&a_ctx);
                    } else {
                        a_opened_sr = up.sample_rate;
                        a_opened_ch = up.channels;
                        a_opened_fsz = up.frame_size;
                        AVChannelLayout out_ch;
                        av_channel_layout_default(&out_ch, 2);
                        swr_alloc_set_opts2(&swr, &out_ch, AV_SAMPLE_FMT_S16, 48000,
                                            &a_ctx->ch_layout, a_ctx->sample_fmt, a_ctx->sample_rate,
                                            0, NULL);
                        if (swr) swr_init(swr);
                    }
                }
            }
            if (a_ctx && swr && av_new_packet(pkt, (int)up.size) == 0) {
                memcpy(pkt->data, up.data, up.size);
                if (avcodec_send_packet(a_ctx, pkt) == 0) {
                    while (avcodec_receive_frame(a_ctx, a_fr) == 0) {
                        int out_n = swr_get_out_samples(swr, a_fr->nb_samples);
                        if (out_n > 0) {
                            int16_t *pcm = (int16_t *)malloc((size_t)out_n * 2 * sizeof(int16_t));
                            if (pcm) {
                                uint8_t *dst[1] = { (uint8_t *)pcm };
                                int got = swr_convert(swr, dst, out_n,
                                                      (const uint8_t **)a_fr->extended_data, a_fr->nb_samples);
                                if (got > 0) {
                                    pthread_mutex_lock(&pl->mu);
                                    if (pl->audio_stream) {
                                        if (pl->audio_samples_pushed == 0) {
                                            pl->audio_anchor_sec = apts > 0.0 ? apts : 0.0;
                                            pl->has_audio = 1;
                                        }
                                        SDL_PutAudioStreamData(pl->audio_stream, pcm, got * 2 * (int)sizeof(int16_t));
                                        pl->audio_samples_pushed += (uint64_t)got;
                                    }
                                    pthread_mutex_unlock(&pl->mu);
                                }
                                free(pcm);
                            }
                        }
                        av_frame_unref(a_fr);
                    }
                }
                av_packet_unref(pkt);
            }
        } else if (up.type == UMD_PKT_SUB) {
            int sw = 0, sh = 0;
            uint8_t *rgba = decode_png_rgba(up.data, up.size, &sw, &sh);
            if (rgba) {
                double s_start = (up.pts_90k >= 0) ? ((double)up.pts_90k / 90000.0 - base_pts) : last_v_pts;
                double s_dur = (double)up.dur_90k / 90000.0;
                if (s_dur <= 0.1 || s_dur > 30.0) s_dur = 4.0;
                pthread_mutex_lock(&pl->mu);
                free(pl->sub.rgba);
                pl->sub.rgba = rgba;
                pl->sub.w = sw;
                pl->sub.h = sh;
                pl->sub.start_sec = s_start;
                pl->sub.end_sec = s_start + s_dur;
                pl->sub.sub_x = up.sub_x;
                pl->sub.sub_y = up.sub_y;
                pl->sub.valid = 1;
                pl->sub_dirty = 1;
                pthread_mutex_unlock(&pl->mu);
            }
        }
    }

    if (dm_open) umd_demux_close(&dm);
    if (sws_v) sws_freeContext(sws_v);
    if (swr) swr_free(&swr);
    if (v_parser) av_parser_close(v_parser);
    if (v_ctx) avcodec_free_context(&v_ctx);
    if (a_ctx) avcodec_free_context(&a_ctx);
    av_frame_free(&v_fr);
    av_frame_free(&a_fr);
    av_packet_free(&pkt);
    return NULL;
}

static void stop_playback(app_ctx *app) {
    player_ctx *pl = &app->pl;
    if (pl->running) {
        pthread_mutex_lock(&pl->mu);
        pl->stop_req = 1;
        pthread_cond_broadcast(&pl->cv);
        pthread_mutex_unlock(&pl->mu);
        pthread_join(pl->thread, NULL);
        pl->running = 0;
    }
    if (pl->audio_stream) {
        SDL_DestroyAudioStream(pl->audio_stream);
        pl->audio_stream = NULL;
    }
    pthread_mutex_lock(&pl->mu);
    vf_queue_clear(pl);
    free(pl->sub.rgba);
    memset(&pl->sub, 0, sizeof(pl->sub));
    pl->stop_req = 0;
    pl->paused = 0;
    pl->eof = 0;
    pl->has_audio = 0;
    pl->wall_anchored = 0;
    pthread_mutex_unlock(&pl->mu);

    if (app->vid_tex) { SDL_DestroyTexture(app->vid_tex); app->vid_tex = NULL; }
    if (app->sub_tex) { SDL_DestroyTexture(app->sub_tex); app->sub_tex = NULL; }
    app->sub_active = 0;
}

static void start_playback(app_ctx *app, int pl_idx, int clip_idx,
                           double start_sec, double end_sec, const char *label) {
    stop_playback(app);
    if (!app->disc_loaded || clip_idx < 0 || clip_idx >= app->disc.n_clips) return;

    const umd_clip *c = &app->disc.clips[clip_idx];
    const umd_stream_desc *as = clip_audio_at(c, app->sel_audio_idx);
    if (!as) as = clip_audio_at(c, 0);
    const umd_stream_desc *ss = (app->sel_sub_idx >= 0) ? clip_sub_at(c, app->sel_sub_idx) : NULL;

    player_ctx *pl = &app->pl;
    pl->clip = c;
    pl->iso_fp = app->disc.fp;
    pl->audio_sub_id = as ? (int)as->sub_id : -1;
    pl->sub_sub_id   = ss ? (int)ss->sub_id : -1;
    pl->clip_start_sec = start_sec;
    pl->clip_end_sec = end_sec;
    pl->base_pts_sec = (c->n_ep > 0) ? ((double)c->ep[0].pts_90k / 90000.0) : 1.0;
    pl->cur_pts_sec = start_sec;
    pl->audio_anchor_sec = start_sec;
    pl->audio_samples_pushed = 0;
    pl->has_audio = 0;
    pl->paused = 0;
    pl->eof = 0;
    pl->stop_req = 0;
    pl->seek_req = 0;
    pl->reopen_req = 0;
    pl->wall_anchored = 0;
    pl->frames_decoded = 0;

    SDL_AudioSpec spec;
    spec.format = SDL_AUDIO_S16;
    spec.channels = 2;
    spec.freq = 48000;
    pl->audio_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (pl->audio_stream) SDL_ResumeAudioStreamDevice(pl->audio_stream);

    app->active_pl_idx = pl_idx;
    app->active_clip_idx = clip_idx;
    snprintf(app->now_playing_label, sizeof app->now_playing_label, "%s", label ? label : c->clip_name);
    app->screen = SCREEN_PLAY;
    app->last_ui_activity_ms = SDL_GetTicks();

    if (pthread_create(&pl->thread, NULL, player_thread_main, pl) == 0)
        pl->running = 1;
}

static double clip_duration_sec(const umd_clip *c);

static void request_seek(app_ctx *app, double target_sec) {
    player_ctx *pl = &app->pl;
    if (!pl->running) return;
    double max_d = (app->active_clip_idx >= 0) ? clip_duration_sec(&app->disc.clips[app->active_clip_idx]) : 3600.0;
    if (max_d < 1.0) max_d = pl->clip_end_sec > 0.0 ? pl->clip_end_sec : 3600.0;
    if (target_sec < 0.0) target_sec = 0.0;
    if (target_sec > max_d) target_sec = max_d;
    pthread_mutex_lock(&pl->mu);
    if (target_sec >= pl->clip_end_sec) pl->clip_end_sec = max_d;
    pl->seek_target_sec = target_sec;
    pl->seek_req = 1;
    pthread_cond_broadcast(&pl->cv);
    pthread_mutex_unlock(&pl->mu);
    app->sub_active = 0;
    app->last_ui_activity_ms = SDL_GetTicks();
}

static void cycle_audio_track(app_ctx *app) {
    if (!app->disc_loaded || app->active_clip_idx < 0) return;
    const umd_clip *c = &app->disc.clips[app->active_clip_idx];
    int na = clip_audio_count(c);
    if (na <= 1) return;
    app->sel_audio_idx = (app->sel_audio_idx + 1) % na;
    const umd_stream_desc *as = clip_audio_at(c, app->sel_audio_idx);
    pthread_mutex_lock(&app->pl.mu);
    app->pl.audio_sub_id = as ? (int)as->sub_id : -1;
    app->pl.reopen_req = 1;
    pthread_cond_broadcast(&app->pl.cv);
    pthread_mutex_unlock(&app->pl.mu);
    app->last_ui_activity_ms = SDL_GetTicks();
}

static void cycle_sub_track(app_ctx *app) {
    if (!app->disc_loaded || app->active_clip_idx < 0) return;
    const umd_clip *c = &app->disc.clips[app->active_clip_idx];
    int ns = clip_sub_count(c);
    if (ns <= 0) return;
    app->sel_sub_idx++;
    if (app->sel_sub_idx >= ns) app->sel_sub_idx = -1;
    const umd_stream_desc *ss = (app->sel_sub_idx >= 0) ? clip_sub_at(c, app->sel_sub_idx) : NULL;
    pthread_mutex_lock(&app->pl.mu);
    app->pl.sub_sub_id = ss ? (int)ss->sub_id : -1;
    free(app->pl.sub.rgba);
    memset(&app->pl.sub, 0, sizeof(app->pl.sub));
    app->pl.sub_dirty = 1;
    app->pl.reopen_req = 1;
    pthread_cond_broadcast(&app->pl.cv);
    pthread_mutex_unlock(&app->pl.mu);
    app->sub_active = 0;
    app->last_ui_activity_ms = SDL_GetTicks();
}

static void toggle_pause(app_ctx *app) {
    player_ctx *pl = &app->pl;
    pthread_mutex_lock(&pl->mu);
    pl->paused = !pl->paused;
    if (pl->audio_stream) {
        if (pl->paused) SDL_PauseAudioStreamDevice(pl->audio_stream);
        else            SDL_ResumeAudioStreamDevice(pl->audio_stream);
    }
    pl->wall_anchored = 0;
    pthread_cond_broadcast(&pl->cv);
    pthread_mutex_unlock(&pl->mu);
    app->last_ui_activity_ms = SDL_GetTicks();
}

/* ---- Disc loading -------------------------------------------------------- */

static void unload_disc(app_ctx *app) {
    stop_playback(app);
    free_img_tex(&app->tex_icon0);
    free_img_tex(&app->tex_pic1);
    for (int i = 0; i < app->n_tex_rco; i++) free_img_tex(&app->tex_rco[i]);
    free(app->tex_rco);
    app->tex_rco = NULL;
    app->n_tex_rco = 0;
    if (app->disc_loaded) {
        umd_disc_close(&app->disc);
        app->disc_loaded = 0;
    }
}

static void open_iso_path(app_ctx *app, const char *path) {
    if (!path || !*path) return;
    unload_disc(app);
    app->err_msg[0] = '\0';

    char err[256] = { 0 };
    if (umd_disc_open(path, &app->disc, err, sizeof err) != 0) {
        snprintf(app->err_msg, sizeof app->err_msg, "%s", err[0] ? err : "Failed to open ISO.");
        app->screen = SCREEN_IMPORT;
        return;
    }
    app->disc_loaded = 1;
    app->sel_audio_idx = 0;
    app->sel_sub_idx = -1;
    app->tab = TAB_PLAYLISTS;
    app->scroll_y = 0;
    app->screen = SCREEN_MENU;

    if (app->disc.icon0_png && app->disc.icon0_size > 0)
        app->tex_icon0 = load_png_tex(app->ren, app->disc.icon0_png, app->disc.icon0_size);
    if (app->disc.pic1_png && app->disc.pic1_size > 0)
        app->tex_pic1 = load_png_tex(app->ren, app->disc.pic1_png, app->disc.pic1_size);

    if (app->disc.n_rco_images > 0) {
        app->tex_rco = (img_tex *)calloc((size_t)app->disc.n_rco_images, sizeof(img_tex));
        if (app->tex_rco) {
            app->n_tex_rco = app->disc.n_rco_images;
            for (int i = 0; i < app->disc.n_rco_images; i++) {
                app->tex_rco[i] = load_png_tex(app->ren,
                                               app->disc.rco_images[i].data,
                                               app->disc.rco_images[i].size);
            }
        }
    }

    char wtitle[320];
    snprintf(wtitle, sizeof wtitle, "%s — psprecomp UMD Video Player",
             app->disc.meta.title[0] ? app->disc.meta.title : app->disc.meta.disc_id);
    SDL_SetWindowTitle(app->win, wtitle);
}

static void SDLCALL on_file_dialog(void *userdata, const char *const *filelist, int filter) {
    (void)filter;
    app_ctx *app = (app_ctx *)userdata;
    if (!filelist || !filelist[0]) return;
    pthread_mutex_lock(&app->open_mu);
    snprintf(app->pending_iso, sizeof app->pending_iso, "%s", filelist[0]);
    app->has_pending_iso = 1;
    pthread_mutex_unlock(&app->open_mu);
}

static void trigger_open_dialog(app_ctx *app) {
    static const SDL_DialogFileFilter filters[] = {
        { "UMD Video ISO (*.iso)", "iso" },
        { "All Files (*)",         "*"   },
    };
    SDL_ShowOpenFileDialog(on_file_dialog, app, app->win, filters, 2, NULL, false);
}

/* ---- UI Rendering helpers ------------------------------------------------ */

static int draw_button(app_ctx *app, SDL_FRect rc, const char *label, int primary, int px_size) {
    int hov = hit_rect(&rc, app->mouse_x, app->mouse_y);
    SDL_Color bg = primary ? (hov ? COL_ACCENT_H : COL_ACCENT)
                           : (hov ? COL_CARD_HOV : COL_CARD);
    fill_rect(app->ren, rc, bg);
    stroke_rect(app->ren, rc, primary ? COL_ACCENT_H : (hov ? COL_ACCENT : COL_BORDER));
    font_draw(app->font, app->ren, label,
              rc.x + rc.w * 0.5f, rc.y + (rc.h - (float)px_size * 1.45f) * 0.5f,
              px_size, COL_TEXT, 1);
    return hov && app->mouse_clicked;
}

static double clip_duration_sec(const umd_clip *c) {
    if (c && c->n_ep > 0)
        return (double)(c->ep[c->n_ep - 1].pts_90k - c->ep[0].pts_90k) / 90000.0;
    return 0.0;
}

/* ---- Screen 1: Import UMD Video ISO -------------------------------------- */

static void render_import_screen(app_ctx *app) {
    float W = (float)app->win_w, H = (float)app->win_h;
    SDL_SetRenderDrawColor(app->ren, COL_BG.r, COL_BG.g, COL_BG.b, 255);
    SDL_RenderClear(app->ren);

    /* Subtle top accent bar */
    fill_rect(app->ren, (SDL_FRect){ 0, 0, W, 4 }, COL_ACCENT);

    float card_w = fminf(680.0f, W - 80.0f);
    float card_h = 390.0f;
    float cx = (W - card_w) * 0.5f;
    float cy = (H - card_h) * 0.5f;
    SDL_FRect card = { cx, cy, card_w, card_h };
    fill_rect(app->ren, card, COL_PANEL);
    stroke_rect(app->ren, card, COL_BORDER);

    /* Stylized UMD disc badge */
    SDL_FRect disc_outer = { W * 0.5f - 48.0f, cy + 36.0f, 96.0f, 64.0f };
    fill_rect(app->ren, disc_outer, (SDL_Color){ 28, 36, 54, 255 });
    stroke_rect(app->ren, disc_outer, COL_ACCENT);
    font_draw(app->font, app->ren, "UMD", W * 0.5f, cy + 52.0f, 22, COL_ACCENT, 1);

    font_draw(app->font, app->ren, "psprecomp UMD Video Player",
              W * 0.5f, cy + 122.0f, 28, COL_TEXT, 1);
    font_draw(app->font, app->ren,
              "Import a PSP UMD Video disc image (.iso) to browse its menus and watch",
              W * 0.5f, cy + 166.0f, 15, COL_MUTED, 1);
    font_draw(app->font, app->ren,
              "Supports 720x480 H.264 video  •  ATRAC3+ audio  •  PNG subtitles  •  RCO assets",
              W * 0.5f, cy + 194.0f, 13, (SDL_Color){ 120, 138, 170, 255 }, 1);

    SDL_FRect btn = { W * 0.5f - 140.0f, cy + 244.0f, 280.0f, 52.0f };
    if (draw_button(app, btn, "Open UMD Video ISO...", 1, 17)) {
        trigger_open_dialog(app);
    }

    font_draw(app->font, app->ren, "or drag and drop an .iso file anywhere onto this window",
              W * 0.5f, cy + 314.0f, 13, COL_MUTED, 1);

    if (app->err_msg[0]) {
        SDL_FRect er = { cx + 32.0f, cy + card_h + 18.0f, card_w - 64.0f, 44.0f };
        fill_rect(app->ren, er, COL_ERR_BG);
        stroke_rect(app->ren, er, (SDL_Color){ 200, 70, 70, 255 });
        font_draw(app->font, app->ren, app->err_msg, W * 0.5f, er.y + 11.0f, 14, COL_ERR_TXT, 1);
    }
}

/* ---- Screen 2: Disc Menu ------------------------------------------------- */

static void render_menu_screen(app_ctx *app) {
    float W = (float)app->win_w, H = (float)app->win_h;
    SDL_SetRenderDrawColor(app->ren, COL_BG.r, COL_BG.g, COL_BG.b, 255);
    SDL_RenderClear(app->ren);

    /* Background PIC1.PNG stretched subtly with dark gradient scrim */
    if (app->tex_pic1.tex) {
        SDL_SetTextureAlphaMod(app->tex_pic1.tex, 95);
        SDL_FRect bg = { 0, 0, W, H };
        SDL_RenderTexture(app->ren, app->tex_pic1.tex, NULL, &bg);
        SDL_SetTextureAlphaMod(app->tex_pic1.tex, 255);
    }
    fill_rect(app->ren, (SDL_FRect){ 0, 0, W, H }, (SDL_Color){ 10, 14, 22, 185 });

    /* Header bar */
    float pad = 28.0f;
    float hdr_h = 112.0f;
    fill_rect(app->ren, (SDL_FRect){ 0, 0, W, hdr_h }, (SDL_Color){ 12, 16, 26, 225 });
    fill_rect(app->ren, (SDL_FRect){ 0, hdr_h - 1, W, 1 }, COL_BORDER);

    float tx = pad;
    if (app->tex_icon0.tex) {
        SDL_FRect ir = { pad, 16.0f, 144.0f, 80.0f };
        SDL_RenderTexture(app->ren, app->tex_icon0.tex, NULL, &ir);
        stroke_rect(app->ren, ir, COL_BORDER);
        tx = pad + 164.0f;
    }

    const char *title = app->disc.meta.title[0] ? app->disc.meta.title : app->disc.meta.disc_id;
    font_draw(app->font, app->ren, title, tx, 20.0f, 26, COL_TEXT, 0);

    char sub[256];
    snprintf(sub, sizeof sub, "UMD Video  •  %s  •  Sys %s  •  %d Playlists  •  %d Streams%s%s",
             app->disc.meta.disc_id[0] ? app->disc.meta.disc_id : "Unknown ID",
             app->disc.meta.system_ver[0] ? app->disc.meta.system_ver : "?",
             app->disc.n_playlists, app->disc.n_clips,
             app->disc.rco_name[0] ? "  •  " : "",
             app->disc.rco_name[0] ? app->disc.rco_name : "");
    font_draw(app->font, app->ren, sub, tx, 64.0f, 13, COL_MUTED, 0);

    SDL_FRect open_btn = { W - pad - 148.0f, 36.0f, 148.0f, 40.0f };
    if (draw_button(app, open_btn, "Open ISO...", 0, 14)) {
        trigger_open_dialog(app);
    }

    /* Navigation tabs */
    float tab_y = hdr_h + 14.0f;
    const char *tab_names[4] = { "Playlists", "Episodes / Chapters", "Audio & Subtitles", "Menu Art (RCO)" };
    float tab_x = pad;
    for (int i = 0; i < 4; i++) {
        SDL_FRect tr = { tab_x, tab_y, 178.0f, 38.0f };
        int active = (app->tab == (menu_tab)i);
        int hov = hit_rect(&tr, app->mouse_x, app->mouse_y);
        fill_rect(app->ren, tr, active ? COL_ACCENT : (hov ? COL_CARD_HOV : COL_PANEL));
        stroke_rect(app->ren, tr, active ? COL_ACCENT_H : COL_BORDER);
        font_draw(app->font, app->ren, tab_names[i], tr.x + tr.w * 0.5f, tr.y + 8.0f, 14, COL_TEXT, 1);
        if (hov && app->mouse_clicked) {
            app->tab = (menu_tab)i;
            app->scroll_y = 0;
        }
        tab_x += 188.0f;
    }

    /* Quick Play Feature button on right of tabs */
    int main_pl = -1;
    for (int i = 0; i < app->disc.n_playlists; i++) {
        if (strstr(app->disc.playlists[i].name, "Main") || strstr(app->disc.playlists[i].name, "main")) {
            main_pl = i;
            break;
        }
    }
    if (main_pl >= 0) {
        SDL_FRect qp = { W - pad - 180.0f, tab_y, 180.0f, 38.0f };
        if (draw_button(app, qp, "▶  Play Feature", 1, 15)) {
            const umd_playlist *pl = &app->disc.playlists[main_pl];
            if (pl->n_items > 0 && pl->items[0].clip_index >= 0) {
                const umd_clip *c = &app->disc.clips[pl->items[0].clip_index];
                start_playback(app, main_pl, pl->items[0].clip_index,
                               0.0, clip_duration_sec(c), "Full Feature");
                return;
            }
        }
    }

    /* Content area */
    SDL_FRect content = { pad, tab_y + 54.0f, W - pad * 2.0f, H - (tab_y + 54.0f) - 24.0f };
    SDL_Rect clip_rect = { (int)content.x, (int)content.y, (int)content.w, (int)content.h };
    SDL_SetRenderClipRect(app->ren, &clip_rect);

    if (app->tab == TAB_PLAYLISTS) {
        float y = content.y - (float)app->scroll_y;
        char nbuf[64], meta_buf[128], dur_buf[32];
        for (int i = 0; i < app->disc.n_playlists; i++) {
            const umd_playlist *pl = &app->disc.playlists[i];
            if (strstr(pl->name, "_Ep") || strcmp(pl->name, "1_Blk") == 0) continue;
            if (pl->n_items == 0 || pl->items[0].clip_index < 0) continue;

            SDL_FRect row = { content.x, y, content.w, 68.0f };
            int hov = hit_rect(&row, app->mouse_x, app->mouse_y) &&
                      app->mouse_y >= content.y && app->mouse_y <= content.y + content.h;
            fill_rect(app->ren, row, hov ? COL_CARD_HOV : COL_PANEL);
            stroke_rect(app->ren, row, hov ? COL_ACCENT : COL_BORDER);

            const char *disp = pretty_pl_name(pl->name, nbuf, sizeof nbuf);
            const umd_clip *c = &app->disc.clips[pl->items[0].clip_index];
            double dur = umd_playlist_duration_sec(pl);
            if (dur < 0.5) dur = clip_duration_sec(c);
            fmt_time(dur, dur_buf, sizeof dur_buf);

            font_draw(app->font, app->ren, disp, row.x + 20.0f, row.y + 12.0f, 18, COL_TEXT, 0);
            snprintf(meta_buf, sizeof meta_buf, "%s.MPS  •  Duration %s  •  %d chapter marks",
                     pl->items[0].clip_name, dur_buf, pl->n_marks);
            font_draw(app->font, app->ren, meta_buf, row.x + 20.0f, row.y + 40.0f, 13, COL_MUTED, 0);

            font_draw(app->font, app->ren, "▶  Play", row.x + row.w - 24.0f, row.y + 22.0f, 15,
                      hov ? COL_ACCENT_H : COL_ACCENT, 2);

            if (hov && app->mouse_clicked) {
                double base = (c->n_ep > 0) ? ((double)c->ep[0].pts_90k / 90000.0) : 1.0;
                double s_sec = (double)pl->items[0].in_pts_90k / 90000.0 - base;
                double e_sec = (double)pl->items[0].out_pts_90k / 90000.0 - base;
                if (s_sec < 0.0) s_sec = 0.0;
                if (e_sec <= s_sec) e_sec = clip_duration_sec(c);
                start_playback(app, i, pl->items[0].clip_index, s_sec, e_sec, disp);
                SDL_SetRenderClipRect(app->ren, NULL);
                return;
            }
            y += 78.0f;
        }
    } else if (app->tab == TAB_EPISODES) {
        int cols = content.w >= 960.0f ? 3 : 2;
        float gap = 14.0f;
        float cw = (content.w - gap * (float)(cols - 1)) / (float)cols;
        float ch = 78.0f;
        int idx = 0;
        char nbuf[64], dur_buf[32], info_buf[96];

        for (int i = 0; i < app->disc.n_playlists; i++) {
            const umd_playlist *pl = &app->disc.playlists[i];
            if (!strstr(pl->name, "_Ep")) continue;
            if (pl->n_items == 0 || pl->items[0].clip_index < 0) continue;

            int col = idx % cols, row_i = idx / cols;
            SDL_FRect card = {
                content.x + (float)col * (cw + gap),
                content.y + (float)row_i * (ch + gap) - (float)app->scroll_y,
                cw, ch
            };
            int hov = hit_rect(&card, app->mouse_x, app->mouse_y) &&
                      app->mouse_y >= content.y && app->mouse_y <= content.y + content.h;
            fill_rect(app->ren, card, hov ? COL_CARD_HOV : COL_PANEL);
            stroke_rect(app->ren, card, hov ? COL_ACCENT : COL_BORDER);

            const umd_clip *c = &app->disc.clips[pl->items[0].clip_index];
            double base = (c->n_ep > 0) ? ((double)c->ep[0].pts_90k / 90000.0) : 1.0;
            double s_sec = (double)pl->items[0].in_pts_90k / 90000.0 - base;
            double e_sec = (double)pl->items[0].out_pts_90k / 90000.0 - base;
            if (s_sec < 0.0) s_sec = 0.0;
            if (e_sec <= s_sec) e_sec = clip_duration_sec(c);
            fmt_time(s_sec, dur_buf, sizeof dur_buf);
            char len_buf[32];
            fmt_time(e_sec - s_sec, len_buf, sizeof len_buf);

            const char *disp = pretty_pl_name(pl->name, nbuf, sizeof nbuf);
            font_draw(app->font, app->ren, disp, card.x + 16.0f, card.y + 14.0f, 18, COL_TEXT, 0);
            snprintf(info_buf, sizeof info_buf, "Starts %s  •  Length %s", dur_buf, len_buf);
            font_draw(app->font, app->ren, info_buf, card.x + 16.0f, card.y + 44.0f, 13, COL_MUTED, 0);

            if (hov && app->mouse_clicked) {
                start_playback(app, i, pl->items[0].clip_index, s_sec, e_sec, disp);
                SDL_SetRenderClipRect(app->ren, NULL);
                return;
            }
            idx++;
        }

        if (idx == 0 && main_pl >= 0) {
            const umd_playlist *pl = &app->disc.playlists[main_pl];
            const umd_clip *c = &app->disc.clips[pl->items[0].clip_index];
            double base = (c->n_ep > 0) ? ((double)c->ep[0].pts_90k / 90000.0) : 1.0;
            for (int m = 0; m < pl->n_marks; m++) {
                int col = m % cols, row_i = m / cols;
                SDL_FRect card = {
                    content.x + (float)col * (cw + gap),
                    content.y + (float)row_i * (ch + gap) - (float)app->scroll_y,
                    cw, ch
                };
                int hov = hit_rect(&card, app->mouse_x, app->mouse_y);
                fill_rect(app->ren, card, hov ? COL_CARD_HOV : COL_PANEL);
                stroke_rect(app->ren, card, hov ? COL_ACCENT : COL_BORDER);
                double s_sec = (double)pl->marks[m].pts_90k / 90000.0 - base;
                if (s_sec < 0.0) s_sec = 0.0;
                fmt_time(s_sec, dur_buf, sizeof dur_buf);
                snprintf(nbuf, sizeof nbuf, "Chapter %d", m + 1);
                font_draw(app->font, app->ren, nbuf, card.x + 16.0f, card.y + 14.0f, 18, COL_TEXT, 0);
                snprintf(info_buf, sizeof info_buf, "Starts at %s", dur_buf);
                font_draw(app->font, app->ren, info_buf, card.x + 16.0f, card.y + 44.0f, 13, COL_MUTED, 0);
                if (hov && app->mouse_clicked) {
                    start_playback(app, main_pl, pl->items[0].clip_index, s_sec, clip_duration_sec(c), nbuf);
                    SDL_SetRenderClipRect(app->ren, NULL);
                    return;
                }
            }
        }
    } else if (app->tab == TAB_SETUP) {
        int mc = find_main_clip_index(&app->disc);
        const umd_clip *c = &app->disc.clips[mc];
        float y = content.y + 10.0f;

        font_draw(app->font, app->ren, "Audio Track (ATRAC3+)", content.x, y, 20, COL_TEXT, 0);
        y += 38.0f;
        int na = clip_audio_count(c);
        float px = content.x;
        for (int i = 0; i < na; i++) {
            const umd_stream_desc *sd = clip_audio_at(c, i);
            char lbl[64];
            snprintf(lbl, sizeof lbl, "Track %d: %s", i + 1, lang_label(sd->lang));
            SDL_FRect pill = { px, y, 220.0f, 46.0f };
            int sel = (app->sel_audio_idx == i);
            int hov = hit_rect(&pill, app->mouse_x, app->mouse_y);
            fill_rect(app->ren, pill, sel ? COL_ACCENT : (hov ? COL_CARD_HOV : COL_PANEL));
            stroke_rect(app->ren, pill, sel ? COL_ACCENT_H : COL_BORDER);
            font_draw(app->font, app->ren, lbl, pill.x + pill.w * 0.5f, pill.y + 12.0f, 15, COL_TEXT, 1);
            if (hov && app->mouse_clicked) app->sel_audio_idx = i;
            px += 234.0f;
        }

        y += 78.0f;
        font_draw(app->font, app->ren, "Subtitle Track (Embedded PNG)", content.x, y, 20, COL_TEXT, 0);
        y += 38.0f;
        px = content.x;
        {
            SDL_FRect off = { px, y, 140.0f, 46.0f };
            int sel = (app->sel_sub_idx < 0);
            int hov = hit_rect(&off, app->mouse_x, app->mouse_y);
            fill_rect(app->ren, off, sel ? COL_ACCENT : (hov ? COL_CARD_HOV : COL_PANEL));
            stroke_rect(app->ren, off, sel ? COL_ACCENT_H : COL_BORDER);
            font_draw(app->font, app->ren, "Off", off.x + off.w * 0.5f, off.y + 12.0f, 15, COL_TEXT, 1);
            if (hov && app->mouse_clicked) app->sel_sub_idx = -1;
            px += 154.0f;
        }
        int ns = clip_sub_count(c);
        for (int i = 0; i < ns; i++) {
            const umd_stream_desc *sd = clip_sub_at(c, i);
            char lbl[64];
            snprintf(lbl, sizeof lbl, "Sub %d: %s", i + 1, lang_label(sd->lang));
            SDL_FRect pill = { px, y, 210.0f, 46.0f };
            int sel = (app->sel_sub_idx == i);
            int hov = hit_rect(&pill, app->mouse_x, app->mouse_y);
            fill_rect(app->ren, pill, sel ? COL_ACCENT : (hov ? COL_CARD_HOV : COL_PANEL));
            stroke_rect(app->ren, pill, sel ? COL_ACCENT_H : COL_BORDER);
            font_draw(app->font, app->ren, lbl, pill.x + pill.w * 0.5f, pill.y + 12.0f, 15, COL_TEXT, 1);
            if (hov && app->mouse_clicked) app->sel_sub_idx = i;
            px += 224.0f;
        }

        y += 86.0f;
        font_draw(app->font, app->ren, "Keyboard Shortcuts During Playback", content.x, y, 18, COL_TEXT, 0);
        y += 34.0f;
        const char *tips[] = {
            "Space  —  Play / Pause          ← / →  —  Seek -10s / +10s          [ / ]  —  Previous / Next Episode",
            "A  —  Switch Audio Track        S  —  Cycle Subtitles               F  —  Toggle Fullscreen",
            "M / Esc  —  Return to Disc Menu                                     O  —  Open Another ISO"
        };
        for (int i = 0; i < 3; i++) {
            font_draw(app->font, app->ren, tips[i], content.x, y, 14, COL_MUTED, 0);
            y += 26.0f;
        }
    } else if (app->tab == TAB_RCO) {
        if (app->n_tex_rco == 0) {
            font_draw(app->font, app->ren, "No embedded PNG textures found in this disc's RCO archive.",
                      content.x, content.y + 24.0f, 16, COL_MUTED, 0);
        } else {
            char hdr[160];
            snprintf(hdr, sizeof hdr, "Extracted from %s (%d embedded PNG menu textures)",
                     app->disc.rco_name, app->n_tex_rco);
            font_draw(app->font, app->ren, hdr, content.x, content.y - (float)app->scroll_y, 14, COL_MUTED, 0);

            int cols = content.w >= 960.0f ? 4 : 3;
            float gap = 12.0f;
            float cw = (content.w - gap * (float)(cols - 1)) / (float)cols;
            float ch = 96.0f;
            for (int i = 0; i < app->n_tex_rco; i++) {
                int col = i % cols, row_i = i / cols;
                SDL_FRect tile = {
                    content.x + (float)col * (cw + gap),
                    content.y + 30.0f + (float)row_i * (ch + gap) - (float)app->scroll_y,
                    cw, ch
                };
                if (tile.y + tile.h < content.y - 20.0f || tile.y > content.y + content.h + 20.0f) continue;
                fill_rect(app->ren, tile, (SDL_Color){ 28, 34, 48, 255 });
                stroke_rect(app->ren, tile, COL_BORDER);
                if (app->tex_rco[i].tex) {
                    float tw = (float)app->tex_rco[i].w, th = (float)app->tex_rco[i].h;
                    float max_w = cw - 16.0f, max_h = ch - 34.0f;
                    float sc = fminf(max_w / tw, max_h / th);
                    if (sc > 2.0f) sc = 2.0f;
                    float dw = tw * sc, dh = th * sc;
                    SDL_FRect dst = { tile.x + (cw - dw) * 0.5f, tile.y + 8.0f + (max_h - dh) * 0.5f, dw, dh };
                    SDL_RenderTexture(app->ren, app->tex_rco[i].tex, NULL, &dst);
                }
                font_draw(app->font, app->ren, app->disc.rco_images[i].name,
                          tile.x + cw * 0.5f, tile.y + ch - 22.0f, 11, COL_MUTED, 1);
            }
        }
    }

    SDL_SetRenderClipRect(app->ren, NULL);
}

/* ---- Screen 3: Video Playback -------------------------------------------- */

static double get_playback_clock(app_ctx *app) {
    player_ctx *pl = &app->pl;
    pthread_mutex_lock(&pl->mu);
    double now = pl->cur_pts_sec;
    if (pl->has_audio && pl->audio_stream) {
        int queued_bytes = SDL_GetAudioStreamQueued(pl->audio_stream);
        double queued_sec = (double)queued_bytes / (48000.0 * 2.0 * 2.0);
        double pushed_sec = (double)pl->audio_samples_pushed / 48000.0;
        double played = pushed_sec - queued_sec;
        if (played < 0.0) played = 0.0;
        now = pl->audio_anchor_sec + played;
        pl->cur_pts_sec = now;
    } else if (!pl->paused && pl->wall_anchored) {
        double elapsed = (double)SDL_GetTicks() / 1000.0 - pl->wall_start_sec;
        now = pl->audio_anchor_sec + elapsed;
        pl->cur_pts_sec = now;
    }
    pthread_mutex_unlock(&pl->mu);
    return now;
}

static void render_play_screen(app_ctx *app) {
    float W = (float)app->win_w, H = (float)app->win_h;
    SDL_SetRenderDrawColor(app->ren, 0, 0, 0, 255);
    SDL_RenderClear(app->ren);

    double clk = get_playback_clock(app);

    /* Pull next video frame whose PTS <= clk (or first frame immediately) */
    player_ctx *pl = &app->pl;
    pthread_mutex_lock(&pl->mu);
    if (pl->vf_count > 0) {
        int pop = (!app->vid_tex) || (pl->vf_q[pl->vf_head].pts_sec <= clk + 0.02);
        if (!pl->has_audio && !pl->wall_anchored && pop) {
            pl->audio_anchor_sec = pl->vf_q[pl->vf_head].pts_sec;
            pl->wall_start_sec = (double)SDL_GetTicks() / 1000.0;
            pl->wall_anchored = 1;
        }
        if (pop) {
            video_frame vf = pl->vf_q[pl->vf_head];
            pl->vf_head = (pl->vf_head + 1) % VF_QUEUE_CAP;
            pl->vf_count--;
            pthread_cond_broadcast(&pl->cv);
            pthread_mutex_unlock(&pl->mu);

            if (!app->vid_tex || app->vid_w != vf.w || app->vid_h != vf.h) {
                if (app->vid_tex) SDL_DestroyTexture(app->vid_tex);
                app->vid_tex = SDL_CreateTexture(app->ren, SDL_PIXELFORMAT_IYUV,
                                                 SDL_TEXTUREACCESS_STREAMING, vf.w, vf.h);
                if (app->vid_tex) SDL_SetTextureScaleMode(app->vid_tex, SDL_SCALEMODE_LINEAR);
                app->vid_w = vf.w; app->vid_h = vf.h;
            }
            if (app->vid_tex && vf.y && vf.u && vf.v) {
                SDL_UpdateYUVTexture(app->vid_tex, NULL,
                                     vf.y, vf.w,
                                     vf.u, (vf.w + 1) / 2,
                                     vf.v, (vf.w + 1) / 2);
                app->vid_sar_num = vf.sar_num;
                app->vid_sar_den = vf.sar_den;
            }
            vf_free(&vf);
        } else {
            pthread_mutex_unlock(&pl->mu);
        }
    } else {
        pthread_mutex_unlock(&pl->mu);
    }

    /* Pull any newly decoded subtitle PNG */
    pthread_mutex_lock(&pl->mu);
    if (pl->sub_dirty) {
        pl->sub_dirty = 0;
        if (pl->sub.valid && pl->sub.rgba) {
            if (app->sub_tex) SDL_DestroyTexture(app->sub_tex);
            app->sub_tex = SDL_CreateTexture(app->ren, SDL_PIXELFORMAT_RGBA32,
                                             SDL_TEXTUREACCESS_STATIC, pl->sub.w, pl->sub.h);
            if (app->sub_tex) {
                SDL_SetTextureBlendMode(app->sub_tex, SDL_BLENDMODE_BLEND);
                SDL_UpdateTexture(app->sub_tex, NULL, pl->sub.rgba, pl->sub.w * 4);
                app->sub_w = pl->sub.w; app->sub_h = pl->sub.h;
                app->sub_x = pl->sub.sub_x; app->sub_y = pl->sub.sub_y;
                app->sub_start_sec = pl->sub.start_sec;
                app->sub_end_sec = pl->sub.end_sec;
                app->sub_active = 1;
            }
        } else {
            app->sub_active = 0;
        }
    }
    int is_paused = pl->paused;
    int is_eof = pl->eof;
    double clip_dur = (app->active_clip_idx >= 0) ? clip_duration_sec(&app->disc.clips[app->active_clip_idx]) : 0.0;
    pthread_mutex_unlock(&pl->mu);

    /* Compute display rectangle respecting stream SAR (e.g. 10:11 -> 4:3, 40:33 -> 16:9) */
    SDL_FRect dst = { 0, 0, W, H };
    if (app->vid_tex && app->vid_w > 0 && app->vid_h > 0) {
        float sar = (app->vid_sar_den > 0) ? ((float)app->vid_sar_num / (float)app->vid_sar_den) : 1.0f;
        float dar = ((float)app->vid_w * sar) / (float)app->vid_h;
        float win_ar = W / H;
        if (win_ar > dar) {
            dst.h = H;
            dst.w = H * dar;
            dst.x = (W - dst.w) * 0.5f;
            dst.y = 0;
        } else {
            dst.w = W;
            dst.h = W / dar;
            dst.x = 0;
            dst.y = (H - dst.h) * 0.5f;
        }
        SDL_RenderTexture(app->ren, app->vid_tex, NULL, &dst);

        /* Composite PNG subtitle overlay (scaled from PSP 480x272 screen space) */
        if (app->sub_active && app->sub_tex && clk >= app->sub_start_sec - 0.1 && clk <= app->sub_end_sec) {
            float sx = dst.w / 480.0f;
            float sy = dst.h / 272.0f;
            float dw = (float)app->sub_w * sx;
            float dh = (float)app->sub_h * sy;
            float dx = dst.x + (dst.w - dw) * 0.5f;
            float dy = dst.y + (float)app->sub_y * sy;
            if (dy + dh > dst.y + dst.h - 10.0f) dy = dst.y + dst.h - dh - 14.0f;
            SDL_FRect sr = { dx, dy, dw, dh };
            SDL_RenderTexture(app->ren, app->sub_tex, NULL, &sr);
        }
    } else {
        font_draw(app->font, app->ren, is_eof ? "Playback finished" : "Buffering stream...",
                  W * 0.5f, H * 0.5f - 12.0f, 18, COL_MUTED, 1);
    }

    /* Translucent OSD control bar (auto-hides after 3s idle during playback) */
    Uint64 idle_ms = SDL_GetTicks() - app->last_ui_activity_ms;
    int show_osd = (idle_ms < 3000) || is_paused || is_eof || app->dragging_seek || (app->mouse_y > H - 100.0f);
    if (!show_osd) return;

    /* Top bar */
    fill_rect(app->ren, (SDL_FRect){ 0, 0, W, 56.0f }, (SDL_Color){ 8, 10, 16, 190 });
    SDL_FRect menu_btn = { 16.0f, 11.0f, 110.0f, 34.0f };
    if (draw_button(app, menu_btn, "← Menu", 0, 14)) {
        stop_playback(app);
        app->screen = SCREEN_MENU;
        return;
    }
    font_draw(app->font, app->ren, app->now_playing_label, 142.0f, 16.0f, 17, COL_TEXT, 0);

    const umd_clip *c = &app->disc.clips[app->active_clip_idx];
    const umd_stream_desc *as = clip_audio_at(c, app->sel_audio_idx);
    const umd_stream_desc *ss = (app->sel_sub_idx >= 0) ? clip_sub_at(c, app->sel_sub_idx) : NULL;
    char abuf[48], sbuf[48];
    snprintf(abuf, sizeof abuf, "Audio: %s", as && as->lang[0] ? as->lang : "—");
    snprintf(sbuf, sizeof sbuf, "Sub: %s", ss && ss->lang[0] ? ss->lang : "Off");

    SDL_FRect sbtn = { W - 128.0f, 11.0f, 112.0f, 34.0f };
    SDL_FRect abtn = { W - 252.0f, 11.0f, 116.0f, 34.0f };
    if (draw_button(app, abtn, abuf, 0, 13)) cycle_audio_track(app);
    if (draw_button(app, sbtn, sbuf, 0, 13)) cycle_sub_track(app);

    /* Bottom bar + seek scrubber */
    float bar_y = H - 76.0f;
    fill_rect(app->ren, (SDL_FRect){ 0, bar_y, W, 76.0f }, (SDL_Color){ 8, 10, 16, 200 });

    SDL_FRect track = { 24.0f, bar_y + 16.0f, W - 48.0f, 8.0f };
    SDL_FRect track_hit = { track.x, track.y - 10.0f, track.w, 28.0f };
    fill_rect(app->ren, track, (SDL_Color){ 70, 82, 104, 220 });
    double frac = (clip_dur > 0.1) ? (clk / clip_dur) : 0.0;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    fill_rect(app->ren, (SDL_FRect){ track.x, track.y, track.w * (float)frac, track.h }, COL_ACCENT);
    fill_rect(app->ren, (SDL_FRect){ track.x + track.w * (float)frac - 5.0f, track.y - 4.0f, 10.0f, 16.0f }, COL_TEXT);

    if (hit_rect(&track_hit, app->mouse_x, app->mouse_y) && app->mouse_down) {
        app->dragging_seek = 1;
        double f = (double)(app->mouse_x - track.x) / (double)track.w;
        if (f < 0.0) f = 0.0;
        if (f > 1.0) f = 1.0;
        request_seek(app, f * clip_dur);
    }

    SDL_FRect pp_btn = { 24.0f, bar_y + 34.0f, 92.0f, 32.0f };
    if (draw_button(app, pp_btn, is_paused ? "▶ Play" : "❚❚ Pause", 1, 13)) {
        toggle_pause(app);
    }
    SDL_FRect back10 = { 126.0f, bar_y + 34.0f, 64.0f, 32.0f };
    SDL_FRect fwd10  = { 198.0f, bar_y + 34.0f, 64.0f, 32.0f };
    if (draw_button(app, back10, "-10s", 0, 13)) request_seek(app, clk - 10.0);
    if (draw_button(app, fwd10,  "+10s", 0, 13)) request_seek(app, clk + 10.0);

    char tcur[32], ttot[32], tstr[80];
    fmt_time(clk, tcur, sizeof tcur);
    fmt_time(clip_dur, ttot, sizeof ttot);
    snprintf(tstr, sizeof tstr, "%s  /  %s", tcur, ttot);
    font_draw(app->font, app->ren, tstr, 280.0f, bar_y + 40.0f, 14, COL_TEXT, 0);

    SDL_FRect fs_btn = { W - 134.0f, bar_y + 34.0f, 110.0f, 32.0f };
    if (draw_button(app, fs_btn, app->fullscreen ? "Exit FS" : "Fullscreen", 0, 13)) {
        app->fullscreen = !app->fullscreen;
        SDL_SetWindowFullscreen(app->win, app->fullscreen);
    }
}

/* ---- Main loop ----------------------------------------------------------- */

int main(int argc, char **argv) {
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    app_ctx app;
    memset(&app, 0, sizeof(app));
    app.win_w = 1152;
    app.win_h = 648;
    app.sel_sub_idx = -1;
    app.active_pl_idx = -1;
    app.active_clip_idx = -1;
    pthread_mutex_init(&app.open_mu, NULL);
    pthread_mutex_init(&app.pl.mu, NULL);
    pthread_cond_init(&app.pl.cv, NULL);

    app.win = SDL_CreateWindow("psprecomp — UMD Video Player", app.win_w, app.win_h,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!app.win) {
        fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    app.ren = SDL_CreateRenderer(app.win, NULL);
    if (!app.ren) {
        fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(app.win);
        SDL_Quit();
        return 1;
    }
    SDL_SetRenderVSync(app.ren, 1);
    SDL_SetRenderDrawBlendMode(app.ren, SDL_BLENDMODE_BLEND);

    app.font = font_init();
    app.last_ui_activity_ms = SDL_GetTicks();

    if (argc >= 2 && argv[1][0]) {
        open_iso_path(&app, argv[1]);
    }

    while (!app.quit) {
        app.mouse_clicked = 0;

        /* Pick up ISO path delivered asynchronously from SDL file dialog */
        char pending[1024] = { 0 };
        pthread_mutex_lock(&app.open_mu);
        if (app.has_pending_iso) {
            snprintf(pending, sizeof pending, "%s", app.pending_iso);
            app.has_pending_iso = 0;
        }
        pthread_mutex_unlock(&app.open_mu);
        if (pending[0]) open_iso_path(&app, pending);

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
            case SDL_EVENT_QUIT:
                app.quit = 1;
                break;
            case SDL_EVENT_WINDOW_RESIZED:
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                SDL_GetWindowSize(app.win, &app.win_w, &app.win_h);
                break;
            case SDL_EVENT_MOUSE_MOTION:
                app.mouse_x = ev.motion.x;
                app.mouse_y = ev.motion.y;
                app.last_ui_activity_ms = SDL_GetTicks();
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    app.mouse_x = ev.button.x;
                    app.mouse_y = ev.button.y;
                    app.mouse_down = 1;
                    app.mouse_clicked = 1;
                    app.last_ui_activity_ms = SDL_GetTicks();
                }
                break;
            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    app.mouse_down = 0;
                    app.dragging_seek = 0;
                }
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                if (app.screen == SCREEN_MENU) {
                    app.scroll_y -= (int)(ev.wheel.y * 42.0f);
                    if (app.scroll_y < 0) app.scroll_y = 0;
                }
                break;
            case SDL_EVENT_DROP_FILE:
                if (ev.drop.data) open_iso_path(&app, ev.drop.data);
                break;
            case SDL_EVENT_KEY_DOWN: {
                SDL_Keycode k = ev.key.key;
                app.last_ui_activity_ms = SDL_GetTicks();
                if (k == SDLK_O) {
                    trigger_open_dialog(&app);
                } else if (k == SDLK_F) {
                    app.fullscreen = !app.fullscreen;
                    SDL_SetWindowFullscreen(app.win, app.fullscreen);
                } else if (app.screen == SCREEN_PLAY) {
                    if (k == SDLK_SPACE) toggle_pause(&app);
                    else if (k == SDLK_LEFT) request_seek(&app, get_playback_clock(&app) - 10.0);
                    else if (k == SDLK_RIGHT) request_seek(&app, get_playback_clock(&app) + 10.0);
                    else if (k == SDLK_A) cycle_audio_track(&app);
                    else if (k == SDLK_S) cycle_sub_track(&app);
                    else if (k == SDLK_M || k == SDLK_ESCAPE) {
                        stop_playback(&app);
                        app.screen = SCREEN_MENU;
                    } else if (k == SDLK_RIGHTBRACKET && app.active_pl_idx >= 0 &&
                               app.active_pl_idx + 1 < app.disc.n_playlists) {
                        const umd_playlist *np = &app.disc.playlists[app.active_pl_idx + 1];
                        if (np->n_items > 0 && np->items[0].clip_index >= 0) {
                            char nb[64];
                            const umd_clip *nc = &app.disc.clips[np->items[0].clip_index];
                            double base = (nc->n_ep > 0) ? ((double)nc->ep[0].pts_90k / 90000.0) : 1.0;
                            double s = (double)np->items[0].in_pts_90k / 90000.0 - base;
                            double e = (double)np->items[0].out_pts_90k / 90000.0 - base;
                            if (s < 0.0) s = 0.0;
                            if (e <= s) e = clip_duration_sec(nc);
                            start_playback(&app, app.active_pl_idx + 1, np->items[0].clip_index,
                                           s, e, pretty_pl_name(np->name, nb, sizeof nb));
                        }
                    } else if (k == SDLK_LEFTBRACKET && app.active_pl_idx > 0) {
                        const umd_playlist *pp = &app.disc.playlists[app.active_pl_idx - 1];
                        if (pp->n_items > 0 && pp->items[0].clip_index >= 0) {
                            char nb[64];
                            const umd_clip *pc = &app.disc.clips[pp->items[0].clip_index];
                            double base = (pc->n_ep > 0) ? ((double)pc->ep[0].pts_90k / 90000.0) : 1.0;
                            double s = (double)pp->items[0].in_pts_90k / 90000.0 - base;
                            double e = (double)pp->items[0].out_pts_90k / 90000.0 - base;
                            if (s < 0.0) s = 0.0;
                            if (e <= s) e = clip_duration_sec(pc);
                            start_playback(&app, app.active_pl_idx - 1, pp->items[0].clip_index,
                                           s, e, pretty_pl_name(pp->name, nb, sizeof nb));
                        }
                    }
                }
                break;
            }
            default:
                break;
            }
        }

        /* On SDL3 HiDPI displays use logical window size for layout */
        SDL_GetWindowSize(app.win, &app.win_w, &app.win_h);
        if (app.screen == SCREEN_IMPORT)    render_import_screen(&app);
        else if (app.screen == SCREEN_MENU) render_menu_screen(&app);
        else                                render_play_screen(&app);

        SDL_RenderPresent(app.ren);
    }

    unload_disc(&app);
    font_free(app.font);
    pthread_mutex_destroy(&app.open_mu);
    pthread_mutex_destroy(&app.pl.mu);
    pthread_cond_destroy(&app.pl.cv);
    SDL_DestroyRenderer(app.ren);
    SDL_DestroyWindow(app.win);
    SDL_Quit();
    return 0;
}
