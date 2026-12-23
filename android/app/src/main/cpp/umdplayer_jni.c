/* JNI bridge for experimental Android UMDPlayer.
 *
 * Uses psprecomp's zero-dep C11 UMD Video parser/demuxer (src/umd_video.c)
 * + minimal LGPL libavcodec_atrac3p.so for ATRAC3+ -> S16 PCM decoding.
 * H.264 video decoding and PNG rendering are handled natively on Android via
 * hardware MediaCodec and BitmapFactory.
 */

#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64

#include "psprecomp/umd_video.h"

#include <libavcodec/avcodec.h>
#include <libavcodec/packet.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>

#include <android/bitmap.h>
#include <android/log.h>
#include <jni.h>

extern void     umd_splash_render(uint8_t *out_rgba, size_t len, float time_sec);
extern void     umd_splash_synth_audio(int16_t *out_pcm, size_t num_frames, uint32_t sample_rate);
extern void     umd_easter_egg_fanfare(int16_t *out_pcm, size_t num_frames, uint32_t sample_rate);
extern uint32_t umd_easter_egg_color(uint8_t step);
extern void     umd_credits_synth_music(int16_t *out_pcm, size_t num_frames, uint32_t sample_rate);
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "UMDPlayerJNI"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static umd_disc  g_disc;
static int       g_disc_loaded = 0;

/* Active demux + H.264 access-unit accumulator + ATRAC3+ decoder */
static umd_demux g_dm;
static int       g_dm_open = 0;
static int       g_active_clip = -1;
static double    g_base_pts_sec = 1.0;

#define PTS_Q_CAP 256
typedef struct {
    size_t  off;
    int64_t pts_90k;
} pts_tag;

static uint8_t  *g_es_buf = NULL;
static size_t    g_es_len = 0;
static size_t    g_es_cap = 0;
static double    g_cur_pts_90k = -1.0;
static double    g_ticks_per_aud = 1501.5; /* auto-calibrated from PES PTS deltas (1501.5=PAFF 59.94, 3003=29.97p) */
static int       g_tpa_calibrated = 0;
static int64_t   g_cal_anchor_pts = -1;
static int       g_cal_aud_count = 0;
static size_t    g_es_scan_pos = 0;
static pts_tag   g_pts_q[PTS_Q_CAP];
static int       g_pts_head = 0;
static int       g_pts_count = 0;

static void pts_q_clear(void) {
    g_pts_head = 0;
    g_pts_count = 0;
    g_cur_pts_90k = -1.0;
    g_cal_anchor_pts = -1;
    g_cal_aud_count = 0;
}

static void pts_q_push(size_t off, int64_t pts_90k) {
    if (g_pts_count >= PTS_Q_CAP) {
        g_pts_head = (g_pts_head + 1) % PTS_Q_CAP;
        g_pts_count--;
    }
    int idx = (g_pts_head + g_pts_count) % PTS_Q_CAP;
    g_pts_q[idx].off = off;
    g_pts_q[idx].pts_90k = pts_90k;
    g_pts_count++;
}

static int64_t pts_q_pop_for_au(size_t au_sz) {
    int64_t found = -1;
    while (g_pts_count > 0) {
        pts_tag *t = &g_pts_q[g_pts_head];
        if (t->off < au_sz) {
            if (found < 0) found = t->pts_90k;
            g_pts_head = (g_pts_head + 1) % PTS_Q_CAP;
            g_pts_count--;
        } else {
            break;
        }
    }
    /* Shift remaining tag offsets down by au_sz */
    for (int i = 0; i < g_pts_count; i++) {
        pts_tag *t = &g_pts_q[(g_pts_head + i) % PTS_Q_CAP];
        t->off = (t->off >= au_sz) ? (t->off - au_sz) : 0;
    }
    if (found >= 0) {
        /* Auto-calibrate ticks-per-AUD using real GOP PES PTS deltas! */
        if (g_cal_anchor_pts >= 0 && g_cal_aud_count >= 4) {
            double dt = (double)(found - g_cal_anchor_pts);
            double measured = dt / (double)g_cal_aud_count;
            if (measured >= 1000.0 && measured <= 4800.0) {
                /* Snap cleanly to standard rates if close */
                if (fabs(measured - 1501.5) < 120.0)      g_ticks_per_aud = 1501.5;
                else if (fabs(measured - 3003.0) < 150.0) g_ticks_per_aud = 3003.0;
                else if (fabs(measured - 3753.75) < 150.0) g_ticks_per_aud = 3753.75;
                else                                       g_ticks_per_aud = measured;
                if (!g_tpa_calibrated) {
                    g_tpa_calibrated = 1;
                    LOGI("Auto-calibrated video timing: %.2f ticks/AUD (%.3f ms/AUD, %d AUDs, dt=%.0f)",
                         g_ticks_per_aud, g_ticks_per_aud / 90.0, g_cal_aud_count, dt);
                }
            }
        }
        g_cal_anchor_pts = found;
        g_cal_aud_count = 1;
        g_cur_pts_90k = (double)found;
        return found;
    }
    if (g_cur_pts_90k >= 0.0) {
        g_cur_pts_90k += g_ticks_per_aud;
        g_cal_aud_count++;
        return (int64_t)(g_cur_pts_90k + 0.5);
    }
    return -1;
}

static void pts_q_shift_discard(size_t shift) {
    while (g_pts_count > 0 && g_pts_q[g_pts_head].off < shift) {
        g_pts_head = (g_pts_head + 1) % PTS_Q_CAP;
        g_pts_count--;
    }
    for (int i = 0; i < g_pts_count; i++) {
        pts_tag *t = &g_pts_q[(g_pts_head + i) % PTS_Q_CAP];
        t->off -= shift;
    }
}

static const AVCodec  *g_a_codec = NULL;
static AVCodecContext *g_a_ctx   = NULL;
static AVPacket       *g_a_pkt   = NULL;
static AVFrame        *g_a_fr    = NULL;
static int             g_a_sr = 0, g_a_ch = 0, g_a_fsz = 0;

/* Reusable output payload buffer returned to Java */
static uint8_t  *g_out_buf = NULL;
static size_t    g_out_cap = 0;

static int ensure_buf(uint8_t **buf, size_t *cap, size_t need) {
    if (need <= *cap) return 0;
    size_t nc = *cap ? *cap : 65536;
    while (nc < need) nc *= 2;
    uint8_t *nb = (uint8_t *)realloc(*buf, nc);
    if (!nb) return -1;
    *buf = nb;
    *cap = nc;
    return 0;
}

static void close_demux_locked(void) {
    if (g_dm_open) {
        umd_demux_close(&g_dm);
        g_dm_open = 0;
    }
    g_active_clip = -1;
    g_es_len = 0;
    g_es_scan_pos = 0;
    g_tpa_calibrated = 0;
    g_ticks_per_aud = 1501.5;
    pts_q_clear();
    if (g_a_ctx) { avcodec_free_context(&g_a_ctx); g_a_ctx = NULL; }
    g_a_sr = g_a_ch = g_a_fsz = 0;
}

static void close_disc_locked(void) {
    close_demux_locked();
    if (g_disc_loaded) {
        umd_disc_close(&g_disc);
        g_disc_loaded = 0;
    }
}

/* Find next H.264 AUD start code (00 00 01 09 or 00 00 00 01 09) starting from `start`.
 * Returns byte offset of the start code (preferring 4-byte 00 00 00 01), or -1 if none. */
static ssize_t find_aud(const uint8_t *b, size_t len, size_t start) {
    for (size_t i = start; i + 4 <= len; i++) {
        if (b[i] != 0) continue;
        if (b[i + 1] == 0 && b[i + 2] == 1 && (b[i + 3] & 0x1F) == 9) {
            if (i > 0 && b[i - 1] == 0) return (ssize_t)(i - 1);
            return (ssize_t)i;
        }
    }
    return -1;
}

static int au_is_keyframe(const uint8_t *b, size_t len) {
    for (size_t i = 0; i + 4 <= len; i++) {
        if (b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1) {
            uint8_t t = b[i + 3] & 0x1F;
            if (t == 5 || t == 7) return 1; /* IDR or SPS */
        }
    }
    return 0;
}

static int16_t flt_to_s16(float x) {
    if (x > 1.0f) x = 1.0f;
    else if (x < -1.0f) x = -1.0f;
    return (int16_t)(x * 32767.0f);
}

/* ---- JNI: Disc management ------------------------------------------------ */

JNIEXPORT jstring JNICALL
Java_com_psprecomp_umdplayer_UmdNative_openDiscFd(JNIEnv *env, jclass clazz, jint fd, jstring displayName) {
    (void)clazz;
    const char *name = displayName ? (*env)->GetStringUTFChars(env, displayName, NULL) : "UMD.iso";
    char err[256] = { 0 };

    pthread_mutex_lock(&g_mu);
    close_disc_locked();
    int rc = umd_disc_open_fd((int)fd, name, &g_disc, err, sizeof(err));
    if (rc == 0) {
        g_disc_loaded = 1;
        LOGI("Opened UMD Video: id=%s title=%s clips=%d playlists=%d rco=%d",
             g_disc.meta.disc_id, g_disc.meta.title,
             g_disc.n_clips, g_disc.n_playlists, g_disc.n_rco_images);
    } else {
        LOGE("openDiscFd failed: %s", err);
    }
    pthread_mutex_unlock(&g_mu);

    if (displayName) (*env)->ReleaseStringUTFChars(env, displayName, name);
    if (rc == 0) return NULL;
    return (*env)->NewStringUTF(env, err[0] ? err : "Failed to open UMD Video ISO.");
}

JNIEXPORT jstring JNICALL
Java_com_psprecomp_umdplayer_UmdNative_openDiscDir(JNIEnv *env, jclass clazz, jstring dirPath) {
    (void)clazz;
    const char *dir = dirPath ? (*env)->GetStringUTFChars(env, dirPath, NULL) : "";
    char err[256] = { 0 };

    pthread_mutex_lock(&g_mu);
    close_disc_locked();
    int rc = umd_disc_open_dir(dir, &g_disc, err, sizeof(err));
    if (rc == 0) {
        g_disc_loaded = 1;
        LOGI("Opened extracted UMD Video: id=%s title=%s clips=%d playlists=%d",
             g_disc.meta.disc_id, g_disc.meta.title, g_disc.n_clips, g_disc.n_playlists);
    } else {
        LOGE("openDiscDir failed: %s", err);
    }
    pthread_mutex_unlock(&g_mu);

    if (dirPath) (*env)->ReleaseStringUTFChars(env, dirPath, dir);
    if (rc == 0) return NULL;
    return (*env)->NewStringUTF(env, err[0] ? err : "Failed to open extracted UMD Video.");
}

typedef struct {
    JNIEnv   *env;
    jobject   callback;
    jmethodID mid;
} extract_cb_ctx;

static int on_extract_progress(uint64_t done, uint64_t total, const char *file, void *ud) {
    extract_cb_ctx *ctx = (extract_cb_ctx *)ud;
    if (!ctx || !ctx->callback || !ctx->mid) return 0;
    jstring jfile = (*ctx->env)->NewStringUTF(ctx->env, file ? file : "");
    jboolean cancel = (*ctx->env)->CallBooleanMethod(ctx->env, ctx->callback, ctx->mid,
                                                     (jlong)done, (jlong)total, jfile);
    (*ctx->env)->DeleteLocalRef(ctx->env, jfile);
    return cancel ? 1 : 0;
}

/* Returns null on success (writes extracted dir into outDir[0]),
 * "WRONG_ISO" on non-UMD-Video ISO, or error message otherwise. */
JNIEXPORT jstring JNICALL
Java_com_psprecomp_umdplayer_UmdNative_extractIsoFd(JNIEnv *env, jclass clazz,
                                                    jint fd, jstring destRoot,
                                                    jobject progressCb, jobjectArray outDir) {
    (void)clazz;
    const char *root = destRoot ? (*env)->GetStringUTFChars(env, destRoot, NULL) : "";
    char extracted[1024] = { 0 };
    char err[256] = { 0 };

    extract_cb_ctx cctx;
    memset(&cctx, 0, sizeof(cctx));
    if (progressCb) {
        jclass cls = (*env)->GetObjectClass(env, progressCb);
        cctx.env = env;
        cctx.callback = progressCb;
        cctx.mid = (*env)->GetMethodID(env, cls, "onProgress", "(JJLjava/lang/String;)Z");
        (*env)->DeleteLocalRef(env, cls);
    }

    int rc = umd_extract_iso_fd((int)fd, root, extracted, sizeof(extracted),
                                progressCb ? on_extract_progress : NULL,
                                progressCb ? &cctx : NULL,
                                err, sizeof(err));
    if (destRoot) (*env)->ReleaseStringUTFChars(env, destRoot, root);

    if (rc == 0) {
        if (outDir && (*env)->GetArrayLength(env, outDir) > 0) {
            jstring jdir = (*env)->NewStringUTF(env, extracted);
            (*env)->SetObjectArrayElement(env, outDir, 0, jdir);
            (*env)->DeleteLocalRef(env, jdir);
        }
        return NULL;
    }
    if (rc == -2) return (*env)->NewStringUTF(env, "WRONG_ISO");
    return (*env)->NewStringUTF(env, err[0] ? err : "Extraction failed.");
}

JNIEXPORT void JNICALL
Java_com_psprecomp_umdplayer_UmdNative_closeDisc(JNIEnv *env, jclass clazz) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&g_mu);
    close_disc_locked();
    pthread_mutex_unlock(&g_mu);
}

JNIEXPORT jstring JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getTitle(JNIEnv *env, jclass clazz) {
    (void)clazz;
    pthread_mutex_lock(&g_mu);
    const char *t = g_disc_loaded ? (g_disc.meta.title[0] ? g_disc.meta.title : g_disc.meta.disc_id) : "";
    jstring r = (*env)->NewStringUTF(env, t);
    pthread_mutex_unlock(&g_mu);
    return r;
}

JNIEXPORT jstring JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getDiscId(JNIEnv *env, jclass clazz) {
    (void)clazz;
    pthread_mutex_lock(&g_mu);
    jstring r = (*env)->NewStringUTF(env, g_disc_loaded ? g_disc.meta.disc_id : "");
    pthread_mutex_unlock(&g_mu);
    return r;
}

JNIEXPORT jstring JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getSystemVer(JNIEnv *env, jclass clazz) {
    (void)clazz;
    pthread_mutex_lock(&g_mu);
    jstring r = (*env)->NewStringUTF(env, g_disc_loaded ? g_disc.meta.system_ver : "");
    pthread_mutex_unlock(&g_mu);
    return r;
}

JNIEXPORT jstring JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getRcoName(JNIEnv *env, jclass clazz) {
    (void)clazz;
    pthread_mutex_lock(&g_mu);
    jstring r = (*env)->NewStringUTF(env, g_disc_loaded ? g_disc.rco_name : "");
    pthread_mutex_unlock(&g_mu);
    return r;
}

JNIEXPORT jboolean JNICALL
Java_com_psprecomp_umdplayer_UmdNative_isAudioDisc(JNIEnv *env, jclass clazz) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&g_mu);
    jboolean r = (g_disc_loaded && g_disc.is_audio_disc) ? JNI_TRUE : JNI_FALSE;
    pthread_mutex_unlock(&g_mu);
    return r;
}

JNIEXPORT jbyteArray JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getIcon0Png(JNIEnv *env, jclass clazz) {
    (void)clazz;
    pthread_mutex_lock(&g_mu);
    jbyteArray arr = NULL;
    if (g_disc_loaded && g_disc.icon0_png && g_disc.icon0_size > 0) {
        arr = (*env)->NewByteArray(env, (jsize)g_disc.icon0_size);
        if (arr) (*env)->SetByteArrayRegion(env, arr, 0, (jsize)g_disc.icon0_size, (const jbyte *)g_disc.icon0_png);
    }
    pthread_mutex_unlock(&g_mu);
    return arr;
}

JNIEXPORT jbyteArray JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getPic1Png(JNIEnv *env, jclass clazz) {
    (void)clazz;
    pthread_mutex_lock(&g_mu);
    jbyteArray arr = NULL;
    if (g_disc_loaded && g_disc.pic1_png && g_disc.pic1_size > 0) {
        arr = (*env)->NewByteArray(env, (jsize)g_disc.pic1_size);
        if (arr) (*env)->SetByteArrayRegion(env, arr, 0, (jsize)g_disc.pic1_size, (const jbyte *)g_disc.pic1_png);
    }
    pthread_mutex_unlock(&g_mu);
    return arr;
}

JNIEXPORT jint JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getRcoImageCount(JNIEnv *env, jclass clazz) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&g_mu);
    int n = g_disc_loaded ? g_disc.n_rco_images : 0;
    pthread_mutex_unlock(&g_mu);
    return n;
}

JNIEXPORT jstring JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getRcoImageName(JNIEnv *env, jclass clazz, jint idx) {
    (void)clazz;
    pthread_mutex_lock(&g_mu);
    const char *s = (g_disc_loaded && idx >= 0 && idx < g_disc.n_rco_images) ? g_disc.rco_images[idx].name : "";
    jstring r = (*env)->NewStringUTF(env, s);
    pthread_mutex_unlock(&g_mu);
    return r;
}

JNIEXPORT jbyteArray JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getRcoImagePng(JNIEnv *env, jclass clazz, jint idx) {
    (void)clazz;
    pthread_mutex_lock(&g_mu);
    jbyteArray arr = NULL;
    if (g_disc_loaded && idx >= 0 && idx < g_disc.n_rco_images && g_disc.rco_images[idx].data) {
        size_t sz = g_disc.rco_images[idx].size;
        arr = (*env)->NewByteArray(env, (jsize)sz);
        if (arr) (*env)->SetByteArrayRegion(env, arr, 0, (jsize)sz, (const jbyte *)g_disc.rco_images[idx].data);
    }
    pthread_mutex_unlock(&g_mu);
    return arr;
}

JNIEXPORT jint JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getClipCount(JNIEnv *env, jclass clazz) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&g_mu);
    int n = g_disc_loaded ? g_disc.n_clips : 0;
    pthread_mutex_unlock(&g_mu);
    return n;
}

JNIEXPORT jint JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getMainClipIndex(JNIEnv *env, jclass clazz) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&g_mu);
    int best = 0;
    uint64_t best_sz = 0;
    if (g_disc_loaded) {
        for (int i = 0; i < g_disc.n_clips; i++) {
            if (g_disc.clips[i].mps_size > best_sz) {
                best_sz = g_disc.clips[i].mps_size;
                best = i;
            }
        }
    }
    pthread_mutex_unlock(&g_mu);
    return best;
}

JNIEXPORT jdouble JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getClipDurationSec(JNIEnv *env, jclass clazz, jint clipIdx) {
    (void)env; (void)clazz;
    double dur = 0.0;
    pthread_mutex_lock(&g_mu);
    if (g_disc_loaded && clipIdx >= 0 && clipIdx < g_disc.n_clips) {
        const umd_clip *c = &g_disc.clips[clipIdx];
        if (c->n_ep > 0)
            dur = (double)(c->ep[c->n_ep - 1].pts_90k - c->ep[0].pts_90k) / 90000.0;
    }
    pthread_mutex_unlock(&g_mu);
    return dur;
}

JNIEXPORT jstring JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getClipName(JNIEnv *env, jclass clazz, jint clipIdx) {
    (void)clazz;
    pthread_mutex_lock(&g_mu);
    const char *s = (g_disc_loaded && clipIdx >= 0 && clipIdx < g_disc.n_clips) ? g_disc.clips[clipIdx].clip_name : "";
    jstring r = (*env)->NewStringUTF(env, s);
    pthread_mutex_unlock(&g_mu);
    return r;
}

JNIEXPORT jlong JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getClipMpsSize(JNIEnv *env, jclass clazz, jint clipIdx) {
    (void)env; (void)clazz;
    jlong sz = 0;
    pthread_mutex_lock(&g_mu);
    if (g_disc_loaded && clipIdx >= 0 && clipIdx < g_disc.n_clips)
        sz = (jlong)g_disc.clips[clipIdx].mps_size;
    pthread_mutex_unlock(&g_mu);
    return sz;
}

JNIEXPORT jlong JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getClipClpSize(JNIEnv *env, jclass clazz, jint clipIdx) {
    (void)env; (void)clazz;
    jlong sz = 0;
    pthread_mutex_lock(&g_mu);
    if (g_disc_loaded && clipIdx >= 0 && clipIdx < g_disc.n_clips)
        sz = (jlong)g_disc.clips[clipIdx].clp_size;
    pthread_mutex_unlock(&g_mu);
    return sz;
}

JNIEXPORT jint JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getClipEpCount(JNIEnv *env, jclass clazz, jint clipIdx) {
    (void)env; (void)clazz;
    jint n = 0;
    pthread_mutex_lock(&g_mu);
    if (g_disc_loaded && clipIdx >= 0 && clipIdx < g_disc.n_clips)
        n = (jint)g_disc.clips[clipIdx].n_ep;
    pthread_mutex_unlock(&g_mu);
    return n;
}

JNIEXPORT jobjectArray JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getClipStreams(JNIEnv *env, jclass clazz, jint clipIdx) {
    (void)clazz;
    jclass strCls = (*env)->FindClass(env, "java/lang/String");
    pthread_mutex_lock(&g_mu);
    if (!g_disc_loaded || clipIdx < 0 || clipIdx >= g_disc.n_clips) {
        pthread_mutex_unlock(&g_mu);
        return (*env)->NewObjectArray(env, 0, strCls, NULL);
    }
    const umd_clip *c = &g_disc.clips[clipIdx];
    jobjectArray arr = (*env)->NewObjectArray(env, c->n_streams, strCls, NULL);
    for (int i = 0; i < c->n_streams; i++) {
        const umd_stream_desc *sd = &c->streams[i];
        const char *kind = (sd->kind == UMD_STREAM_VIDEO) ? "video"
                         : (sd->kind == UMD_STREAM_AUDIO) ? "audio"
                         : (sd->kind == UMD_STREAM_SUB)   ? "sub"
                         : "other";
        char buf[64];
        snprintf(buf, sizeof buf, "%u:%u:%s:%s:%x",
                 (unsigned)sd->stream_id,
                 (unsigned)sd->sub_id,
                 kind,
                 sd->lang[0] ? sd->lang : "und",
                 (unsigned)sd->codec_info);
        jstring s = (*env)->NewStringUTF(env, buf);
        (*env)->SetObjectArrayElement(env, arr, i, s);
        (*env)->DeleteLocalRef(env, s);
    }
    pthread_mutex_unlock(&g_mu);
    return arr;
}

JNIEXPORT jobjectArray JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getClipAudioTracks(JNIEnv *env, jclass clazz, jint clipIdx) {
    (void)clazz;
    jclass strCls = (*env)->FindClass(env, "java/lang/String");
    pthread_mutex_lock(&g_mu);
    if (!g_disc_loaded || clipIdx < 0 || clipIdx >= g_disc.n_clips) {
        pthread_mutex_unlock(&g_mu);
        return (*env)->NewObjectArray(env, 0, strCls, NULL);
    }
    const umd_clip *c = &g_disc.clips[clipIdx];
    int n = 0;
    for (int i = 0; i < c->n_streams; i++)
        if (c->streams[i].kind == UMD_STREAM_AUDIO) n++;
    jobjectArray arr = (*env)->NewObjectArray(env, n, strCls, NULL);
    int k = 0;
    for (int i = 0; i < c->n_streams; i++) {
        if (c->streams[i].kind == UMD_STREAM_AUDIO) {
            char buf[32];
            snprintf(buf, sizeof buf, "%d:%s", (int)c->streams[i].sub_id,
                     c->streams[i].lang[0] ? c->streams[i].lang : "und");
            (*env)->SetObjectArrayElement(env, arr, k++, (*env)->NewStringUTF(env, buf));
        }
    }
    pthread_mutex_unlock(&g_mu);
    return arr;
}

JNIEXPORT jobjectArray JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getClipSubTracks(JNIEnv *env, jclass clazz, jint clipIdx) {
    (void)clazz;
    jclass strCls = (*env)->FindClass(env, "java/lang/String");
    pthread_mutex_lock(&g_mu);
    if (!g_disc_loaded || clipIdx < 0 || clipIdx >= g_disc.n_clips) {
        pthread_mutex_unlock(&g_mu);
        return (*env)->NewObjectArray(env, 0, strCls, NULL);
    }
    const umd_clip *c = &g_disc.clips[clipIdx];
    int n = 0;
    for (int i = 0; i < c->n_streams; i++)
        if (c->streams[i].kind == UMD_STREAM_SUB) n++;
    jobjectArray arr = (*env)->NewObjectArray(env, n, strCls, NULL);
    int k = 0;
    for (int i = 0; i < c->n_streams; i++) {
        if (c->streams[i].kind == UMD_STREAM_SUB) {
            char buf[32];
            snprintf(buf, sizeof buf, "%d:%s", (int)c->streams[i].sub_id,
                     c->streams[i].lang[0] ? c->streams[i].lang : "und");
            (*env)->SetObjectArrayElement(env, arr, k++, (*env)->NewStringUTF(env, buf));
        }
    }
    pthread_mutex_unlock(&g_mu);
    return arr;
}

JNIEXPORT jint JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getPlaylistCount(JNIEnv *env, jclass clazz) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&g_mu);
    int n = g_disc_loaded ? g_disc.n_playlists : 0;
    pthread_mutex_unlock(&g_mu);
    return n;
}

JNIEXPORT jstring JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getPlaylistName(JNIEnv *env, jclass clazz, jint idx) {
    (void)clazz;
    pthread_mutex_lock(&g_mu);
    const char *s = (g_disc_loaded && idx >= 0 && idx < g_disc.n_playlists) ? g_disc.playlists[idx].name : "";
    jstring r = (*env)->NewStringUTF(env, s);
    pthread_mutex_unlock(&g_mu);
    return r;
}

JNIEXPORT jint JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getPlaylistClipIndex(JNIEnv *env, jclass clazz, jint idx) {
    (void)env; (void)clazz;
    int ci = -1;
    pthread_mutex_lock(&g_mu);
    if (g_disc_loaded && idx >= 0 && idx < g_disc.n_playlists && g_disc.playlists[idx].n_items > 0)
        ci = g_disc.playlists[idx].items[0].clip_index;
    pthread_mutex_unlock(&g_mu);
    return ci;
}

JNIEXPORT jdouble JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getPlaylistStartSec(JNIEnv *env, jclass clazz, jint idx) {
    (void)env; (void)clazz;
    double s = 0.0;
    pthread_mutex_lock(&g_mu);
    if (g_disc_loaded && idx >= 0 && idx < g_disc.n_playlists && g_disc.playlists[idx].n_items > 0) {
        const umd_play_item *it = &g_disc.playlists[idx].items[0];
        double base = 1.0;
        if (it->clip_index >= 0 && g_disc.clips[it->clip_index].n_ep > 0)
            base = (double)g_disc.clips[it->clip_index].ep[0].pts_90k / 90000.0;
        s = (double)it->in_pts_90k / 90000.0 - base;
        if (s < 0.0) s = 0.0;
    }
    pthread_mutex_unlock(&g_mu);
    return s;
}

JNIEXPORT jdouble JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getPlaylistDurationSec(JNIEnv *env, jclass clazz, jint idx) {
    (void)env; (void)clazz;
    double d = 0.0;
    pthread_mutex_lock(&g_mu);
    if (g_disc_loaded && idx >= 0 && idx < g_disc.n_playlists)
        d = umd_playlist_duration_sec(&g_disc.playlists[idx]);
    pthread_mutex_unlock(&g_mu);
    return d;
}

JNIEXPORT jint JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getPlaylistMarkCount(JNIEnv *env, jclass clazz, jint idx) {
    (void)env; (void)clazz;
    int c = 0;
    pthread_mutex_lock(&g_mu);
    if (g_disc_loaded && idx >= 0 && idx < g_disc.n_playlists)
        c = g_disc.playlists[idx].n_marks;
    pthread_mutex_unlock(&g_mu);
    return c;
}

JNIEXPORT jdouble JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getPlaylistMarkSec(JNIEnv *env, jclass clazz,
                                                          jint plIdx, jint markIdx) {
    (void)env; (void)clazz;
    double s = 0.0;
    pthread_mutex_lock(&g_mu);
    if (g_disc_loaded && plIdx >= 0 && plIdx < g_disc.n_playlists) {
        const umd_playlist *pl = &g_disc.playlists[plIdx];
        if (markIdx >= 0 && markIdx < pl->n_marks) {
            double base = 1.0;
            if (pl->n_items > 0) {
                int ci = pl->items[0].clip_index;
                if (ci >= 0 && g_disc.clips[ci].n_ep > 0) {
                    base = (double)g_disc.clips[ci].ep[0].pts_90k / 90000.0;
                }
            }
            s = (double)pl->marks[markIdx].pts_90k / 90000.0 - base;
            if (s < 0.0) s = 0.0;
        }
    }
    pthread_mutex_unlock(&g_mu);
    return s;
}

JNIEXPORT jstring JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getPlaylistMarkName(JNIEnv *env, jclass clazz,
                                                           jint plIdx, jint markIdx) {
    (void)clazz;
    pthread_mutex_lock(&g_mu);
    const char *nm = "";
    if (g_disc_loaded && plIdx >= 0 && plIdx < g_disc.n_playlists) {
        const umd_playlist *pl = &g_disc.playlists[plIdx];
        if (markIdx >= 0 && markIdx < pl->n_marks) {
            nm = pl->marks[markIdx].name;
        }
    }
    jstring r = (*env)->NewStringUTF(env, nm);
    pthread_mutex_unlock(&g_mu);
    return r;
}

/* ---- JNI: Playback & demux ----------------------------------------------- */

JNIEXPORT jboolean JNICALL
Java_com_psprecomp_umdplayer_UmdNative_openStream(JNIEnv *env, jclass clazz,
                                                  jint clipIdx, jint audioSubId, jint subSubId, jdouble startSec) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&g_mu);
    close_demux_locked();
    if (!g_disc_loaded || clipIdx < 0 || clipIdx >= g_disc.n_clips) {
        pthread_mutex_unlock(&g_mu);
        return JNI_FALSE;
    }
    const umd_clip *c = &g_disc.clips[clipIdx];
    if (umd_demux_open(&g_dm, g_disc.fp, c, (int)audioSubId, (int)subSubId) != 0) {
        pthread_mutex_unlock(&g_mu);
        return JNI_FALSE;
    }
    g_dm_open = 1;
    g_active_clip = clipIdx;
    g_base_pts_sec = (c->n_ep > 0) ? ((double)c->ep[0].pts_90k / 90000.0) : 1.0;

    uint32_t act = 0;
    uint32_t sec = umd_clip_seek_sector(c, (uint32_t)((startSec + g_base_pts_sec) * 90000.0), &act);
    umd_demux_seek_sector(&g_dm, sec);

    if (!g_a_codec) g_a_codec = avcodec_find_decoder(AV_CODEC_ID_ATRAC3P);
    if (!g_a_pkt) g_a_pkt = av_packet_alloc();
    if (!g_a_fr)  g_a_fr  = av_frame_alloc();

    pthread_mutex_unlock(&g_mu);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_psprecomp_umdplayer_UmdNative_closeStream(JNIEnv *env, jclass clazz) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&g_mu);
    close_demux_locked();
    pthread_mutex_unlock(&g_mu);
}

JNIEXPORT jdouble JNICALL
Java_com_psprecomp_umdplayer_UmdNative_seekStream(JNIEnv *env, jclass clazz, jdouble targetSec) {
    (void)env; (void)clazz;
    double landed = targetSec;
    pthread_mutex_lock(&g_mu);
    if (g_dm_open && g_active_clip >= 0) {
        const umd_clip *c = &g_disc.clips[g_active_clip];
        if (targetSec < 0.0) targetSec = 0.0;
        uint32_t act = 0;
        uint32_t sec = umd_clip_seek_sector(c, (uint32_t)((targetSec + g_base_pts_sec) * 90000.0), &act);
        umd_demux_seek_sector(&g_dm, sec);
        g_es_len = 0;
        g_es_scan_pos = 0;
        pts_q_clear();
        if (g_a_ctx) avcodec_flush_buffers(g_a_ctx);
        landed = (double)act / 90000.0 - g_base_pts_sec;
        if (landed < 0.0) landed = 0.0;
    }
    pthread_mutex_unlock(&g_mu);
    return landed;
}

JNIEXPORT void JNICALL
Java_com_psprecomp_umdplayer_UmdNative_setTracks(JNIEnv *env, jclass clazz, jint audioSubId, jint subSubId) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&g_mu);
    if (g_dm_open) {
        g_dm.audio_sub_id = (int)audioSubId;
        g_dm.sub_sub_id   = (int)subSubId;
        g_dm.aud_len = 0;
        g_dm.aud_pts = -1;
        g_dm.sub_len = 0;
        g_dm.sub_expected = 0;
        if (g_a_ctx) avcodec_flush_buffers(g_a_ctx);
    }
    pthread_mutex_unlock(&g_mu);
}

/* Read next decoded packet into outMeta[0..5]:
 *   outMeta[0] = type (0=EOF, 1=H264 AU, 2=PCM S16 stereo 48kHz, 3=PNG sub)
 *   outMeta[1] = ptsUs
 *   outMeta[2] = flags (video: isKey; sub: durUs)
 *   outMeta[3] = extra1 (audio: sampleRate; sub: subX)
 *   outMeta[4] = extra2 (audio: channels; sub: subY)
 */
/* Core O(N) demux + ATRAC3+ decode step.
 * If out_direct is non-NULL with capacity out_cap, copies payload into it and returns
 * byte count (>=0). If payload exceeds out_cap, leaves internal state intact? Actually
 * caller allocates >= 512 KB for direct buffer so video AUs fit comfortably.
 * Otherwise allocates a fresh jbyteArray into *out_arr. */
static jint read_next_packet_locked(JNIEnv *env, uint8_t *out_direct, size_t out_cap,
                                    jbyteArray *out_arr, jlong meta[5]) {
    meta[0] = 0; meta[1] = 0; meta[2] = 0; meta[3] = 0; meta[4] = 0;
    if (out_arr) *out_arr = NULL;
    if (!g_dm_open) return 0;

    for (;;) {
        /* 1. Check if g_es_buf already holds a complete H.264 access unit between two AUDs.
         * Uses g_es_scan_pos so finding a1 is strictly O(N) instead of O(N^2). */
        if (g_es_len >= 8) {
            ssize_t a0 = find_aud(g_es_buf, g_es_len, 0);
            if (a0 >= 0) {
                if (a0 > 0) {
                    memmove(g_es_buf, g_es_buf + a0, g_es_len - (size_t)a0);
                    g_es_len -= (size_t)a0;
                    pts_q_shift_discard((size_t)a0);
                    g_es_scan_pos = 4;
                } else if (g_es_scan_pos < 4) {
                    g_es_scan_pos = 4;
                }
                ssize_t a1 = (g_es_scan_pos < g_es_len)
                    ? find_aud(g_es_buf, g_es_len, g_es_scan_pos)
                    : -1;
                if (a1 > 0) {
                    size_t au_sz = (size_t)a1;
                    int is_key = au_is_keyframe(g_es_buf, au_sz);
                    int64_t au_pts_90k = pts_q_pop_for_au(au_sz);
                    int64_t pts_us = (au_pts_90k >= 0)
                        ? (int64_t)(((double)au_pts_90k / 90000.0 - g_base_pts_sec) * 1000000.0)
                        : 0;

                    if (out_direct && au_sz <= out_cap) {
                        memcpy(out_direct, g_es_buf, au_sz);
                    } else if (out_arr) {
                        jbyteArray arr = (*env)->NewByteArray(env, (jsize)au_sz);
                        if (arr) (*env)->SetByteArrayRegion(env, arr, 0, (jsize)au_sz, (const jbyte *)g_es_buf);
                        *out_arr = arr;
                    } else {
                        /* Direct buffer too small: tell caller required size without dropping AU */
                        return -(jint)au_sz;
                    }
                    memmove(g_es_buf, g_es_buf + au_sz, g_es_len - au_sz);
                    g_es_len -= au_sz;
                    g_es_scan_pos = 4;

                    meta[0] = 1;
                    meta[1] = pts_us;
                    meta[2] = is_key ? 1 : 0;
                    return (jint)au_sz;
                } else {
                    g_es_scan_pos = (g_es_len > 4) ? (g_es_len - 4) : 4;
                }
            } else {
                pts_q_shift_discard(g_es_len);
                g_es_len = 0;
                g_es_scan_pos = 0;
            }
        }

        /* 2. Read next demuxed packet from ISO */
        umd_packet up;
        int rr = umd_demux_next(&g_dm, &up);
        if (rr <= 0) {
            meta[0] = 0;
            return 0;
        }

        if (up.type == UMD_PKT_VIDEO) {
            if (up.pts_90k >= 0) {
                pts_q_push(g_es_len, up.pts_90k);
            }
            if (ensure_buf(&g_es_buf, &g_es_cap, g_es_len + up.size) == 0) {
                memcpy(g_es_buf + g_es_len, up.data, up.size);
                g_es_len += up.size;
            }
            continue;
        }

        if (up.type == UMD_PKT_AUDIO && g_a_codec && g_a_pkt && g_a_fr) {
            if (!g_a_ctx || g_a_sr != up.sample_rate || g_a_ch != up.channels || g_a_fsz != up.frame_size) {
                if (g_a_ctx) avcodec_free_context(&g_a_ctx);
                g_a_ctx = avcodec_alloc_context3(g_a_codec);
                if (g_a_ctx) {
                    g_a_ctx->sample_rate = up.sample_rate;
                    av_channel_layout_default(&g_a_ctx->ch_layout, up.channels);
                    g_a_ctx->block_align = up.frame_size;
                    if (avcodec_open2(g_a_ctx, g_a_codec, NULL) < 0) {
                        LOGE("Failed to open ATRAC3+ decoder");
                        avcodec_free_context(&g_a_ctx);
                    } else {
                        g_a_sr = up.sample_rate;
                        g_a_ch = up.channels;
                        g_a_fsz = up.frame_size;
                    }
                }
            }
            if (g_a_ctx && av_new_packet(g_a_pkt, (int)up.size) == 0) {
                memcpy(g_a_pkt->data, up.data, up.size);
                if (avcodec_send_packet(g_a_ctx, g_a_pkt) == 0) {
                    if (avcodec_receive_frame(g_a_ctx, g_a_fr) == 0) {
                        int nb = g_a_fr->nb_samples;
                        int ch = g_a_fr->ch_layout.nb_channels;
                        if (ch < 1) ch = 1;
                        int out_ch = 2;
                        size_t nbytes = (size_t)nb * (size_t)out_ch * sizeof(int16_t);
                        if (ensure_buf(&g_out_buf, &g_out_cap, nbytes) == 0) {
                            int16_t *dst = (int16_t *)g_out_buf;
                            if (g_a_fr->format == AV_SAMPLE_FMT_FLTP) {
                                const float *l = (const float *)g_a_fr->extended_data[0];
                                const float *r = (ch > 1) ? (const float *)g_a_fr->extended_data[1] : l;
                                for (int i = 0; i < nb; i++) {
                                    dst[i * 2]     = flt_to_s16(l[i]);
                                    dst[i * 2 + 1] = flt_to_s16(r[i]);
                                }
                            } else if (g_a_fr->format == AV_SAMPLE_FMT_FLT) {
                                const float *s = (const float *)g_a_fr->extended_data[0];
                                for (int i = 0; i < nb; i++) {
                                    dst[i * 2]     = flt_to_s16(s[i * ch]);
                                    dst[i * 2 + 1] = flt_to_s16(s[i * ch + (ch > 1 ? 1 : 0)]);
                                }
                            } else {
                                memset(dst, 0, nbytes);
                            }
                            if (out_direct && nbytes <= out_cap) {
                                memcpy(out_direct, dst, nbytes);
                            } else if (out_arr) {
                                jbyteArray arr = (*env)->NewByteArray(env, (jsize)nbytes);
                                if (arr) (*env)->SetByteArrayRegion(env, arr, 0, (jsize)nbytes, (const jbyte *)dst);
                                *out_arr = arr;
                            }
                            int64_t pts_us = (up.pts_90k >= 0)
                                ? (int64_t)(((double)up.pts_90k / 90000.0 - g_base_pts_sec) * 1000000.0)
                                : 0;
                            meta[0] = 2;
                            meta[1] = pts_us;
                            meta[3] = g_a_fr->sample_rate;
                            meta[4] = out_ch;
                            av_frame_unref(g_a_fr);
                            av_packet_unref(g_a_pkt);
                            return (jint)nbytes;
                        }
                        av_frame_unref(g_a_fr);
                    }
                }
                av_packet_unref(g_a_pkt);
            }
            continue;
        }

        if (up.type == UMD_PKT_SUB && up.data && up.size > 0) {
            int64_t pts_us = (up.pts_90k >= 0)
                ? (int64_t)(((double)up.pts_90k / 90000.0 - g_base_pts_sec) * 1000000.0)
                : 0;
            if (pts_us < 0) pts_us = 0;
            int64_t dur_us = (int64_t)((double)up.dur_90k / 90000.0 * 1000000.0);
            if (dur_us <= 100000 || dur_us > 30000000) dur_us = 4000000;

            if (out_direct && up.size <= out_cap) {
                memcpy(out_direct, up.data, up.size);
            } else if (out_arr) {
                jbyteArray arr = (*env)->NewByteArray(env, (jsize)up.size);
                if (arr) (*env)->SetByteArrayRegion(env, arr, 0, (jsize)up.size, (const jbyte *)up.data);
                *out_arr = arr;
            }
            meta[0] = 3;
            meta[1] = pts_us;
            meta[2] = dur_us;
            meta[3] = up.sub_x;
            meta[4] = up.sub_y;
            return (jint)up.size;
        }
    }
}

JNIEXPORT jbyteArray JNICALL
Java_com_psprecomp_umdplayer_UmdNative_nextPacket(JNIEnv *env, jclass clazz, jlongArray outMeta) {
    (void)clazz;
    jlong meta[5] = { 0, 0, 0, 0, 0 };
    jbyteArray result = NULL;
    pthread_mutex_lock(&g_mu);
    read_next_packet_locked(env, NULL, 0, &result, meta);
    pthread_mutex_unlock(&g_mu);
    (*env)->SetLongArrayRegion(env, outMeta, 0, 5, meta);
    return result;
}

JNIEXPORT jint JNICALL
Java_com_psprecomp_umdplayer_UmdNative_nextPacketDirect(JNIEnv *env, jclass clazz,
                                                        jobject directBuf, jlongArray outMeta) {
    (void)clazz;
    jlong meta[5] = { 0, 0, 0, 0, 0 };
    uint8_t *ptr = (uint8_t *)(*env)->GetDirectBufferAddress(env, directBuf);
    jlong cap = (*env)->GetDirectBufferCapacity(env, directBuf);
    jint n = 0;
    if (ptr && cap > 0) {
        pthread_mutex_lock(&g_mu);
        n = read_next_packet_locked(env, ptr, (size_t)cap, NULL, meta);
        pthread_mutex_unlock(&g_mu);
    }
    (*env)->SetLongArrayRegion(env, outMeta, 0, 5, meta);
    return n;
}

/* ---- Rust PSP-inspired startup animation frame renderer ---------------- */

JNIEXPORT void JNICALL
Java_com_psprecomp_umdplayer_UmdNative_renderSplashFrame(JNIEnv *env, jclass clazz,
                                                         jobject bitmap, jfloat timeSec) {
    (void)clazz;
    if (!bitmap) return;

    AndroidBitmapInfo info;
    if (AndroidBitmap_getInfo(env, bitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS) return;
    if (info.format != ANDROID_BITMAP_FORMAT_RGBA_8888) return;
    if (info.width != 480 || info.height != 272) return;

    void *pixels = NULL;
    if (AndroidBitmap_lockPixels(env, bitmap, &pixels) != ANDROID_BITMAP_RESULT_SUCCESS || !pixels) {
        return;
    }

    size_t byte_len = (size_t)info.stride * (size_t)info.height;
    if (info.stride == 480u * 4u) {
        umd_splash_render((uint8_t *)pixels, byte_len, (float)timeSec);
    }

    AndroidBitmap_unlockPixels(env, bitmap);
}

JNIEXPORT jshortArray JNICALL
Java_com_psprecomp_umdplayer_UmdNative_synthSplashAudio(JNIEnv *env, jclass clazz,
                                                        jint numFrames, jint sampleRate) {
    (void)clazz;
    if (numFrames <= 0 || numFrames > 480000 || sampleRate < 8000 || sampleRate > 96000) {
        return NULL;
    }
    size_t nsamples = (size_t)numFrames * 2u;
    int16_t *pcm = (int16_t *)malloc(nsamples * sizeof(int16_t));
    if (!pcm) return NULL;

    umd_splash_synth_audio(pcm, (size_t)numFrames, (uint32_t)sampleRate);

    jshortArray arr = (*env)->NewShortArray(env, (jsize)nsamples);
    if (arr) {
        (*env)->SetShortArrayRegion(env, arr, 0, (jsize)nsamples, (const jshort *)pcm);
    }
    free(pcm);
    return arr;
}

/* ---- Rust-PSP easter egg fanfare & rainbow color wheel ---------------- */

JNIEXPORT jshortArray JNICALL
Java_com_psprecomp_umdplayer_UmdNative_synthEasterEggFanfare(JNIEnv *env, jclass clazz,
                                                             jint numFrames, jint sampleRate) {
    (void)clazz;
    if (numFrames <= 0 || numFrames > 480000 || sampleRate < 8000 || sampleRate > 96000) {
        return NULL;
    }
    size_t nsamples = (size_t)numFrames * 2u;
    int16_t *pcm = (int16_t *)malloc(nsamples * sizeof(int16_t));
    if (!pcm) return NULL;

    umd_easter_egg_fanfare(pcm, (size_t)numFrames, (uint32_t)sampleRate);

    jshortArray arr = (*env)->NewShortArray(env, (jsize)nsamples);
    if (arr) {
        (*env)->SetShortArrayRegion(env, arr, 0, (jsize)nsamples, (const jshort *)pcm);
    }
    free(pcm);
    return arr;
}

JNIEXPORT jint JNICALL
Java_com_psprecomp_umdplayer_UmdNative_getEasterEggColor(JNIEnv *env, jclass clazz, jint step) {
    (void)env; (void)clazz;
    return (jint)umd_easter_egg_color((uint8_t)(step & 0xFF));
}

/* ---- Rust ambient credits music loop (About screen) --------------------- */

JNIEXPORT jshortArray JNICALL
Java_com_psprecomp_umdplayer_UmdNative_synthCreditsMusic(JNIEnv *env, jclass clazz,
                                                         jint numFrames, jint sampleRate) {
    (void)clazz;
    if (numFrames <= 0 || numFrames > 1440000 || sampleRate < 8000 || sampleRate > 96000) {
        return NULL;
    }
    size_t nsamples = (size_t)numFrames * 2u;
    int16_t *pcm = (int16_t *)malloc(nsamples * sizeof(int16_t));
    if (!pcm) return NULL;

    umd_credits_synth_music(pcm, (size_t)numFrames, (uint32_t)sampleRate);

    jshortArray arr = (*env)->NewShortArray(env, (jsize)nsamples);
    if (arr) {
        (*env)->SetShortArrayRegion(env, arr, 0, (jsize)nsamples, (const jshort *)pcm);
    }
    free(pcm);
    return arr;
}

/* ---- Loopable RIFF/WAVE ATRAC3+ (SND0.AT3) decoder -------------------- */

static uint16_t rd16_le_u(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32_le_u(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

JNIEXPORT jshortArray JNICALL
Java_com_psprecomp_umdplayer_UmdNative_decodeSnd0At3(JNIEnv *env, jclass clazz,
                                                     jstring filePath, jintArray outMeta) {
    (void)clazz;
    if (!filePath) return NULL;
    const char *path = (*env)->GetStringUTFChars(env, filePath, NULL);
    if (!path) return NULL;

    FILE *fp = fopen(path, "rb");
    (*env)->ReleaseStringUTFChars(env, filePath, path);
    if (!fp) return NULL;

    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long fsz = ftell(fp);
    if (fsz < 44 || fsz > 16 * 1024 * 1024) { fclose(fp); return NULL; }
    rewind(fp);

    uint8_t *buf = (uint8_t *)malloc((size_t)fsz);
    if (!buf) { fclose(fp); return NULL; }
    size_t got = fread(buf, 1, (size_t)fsz, fp);
    fclose(fp);
    if (got < 44 || memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0) {
        free(buf);
        return NULL;
    }

    int sample_rate = 0, channels = 0, block_align = 0;
    const uint8_t *data_ptr = NULL;
    size_t data_sz = 0;
    uint32_t fact_samples = 0, fact_delay = 0;
    uint32_t smpl_start = 0, smpl_end = 0;
    int has_smpl_loop = 0;

    size_t pos = 12;
    while (pos + 8 <= got) {
        const uint8_t *cid = buf + pos;
        uint32_t csz = rd32_le_u(buf + pos + 4);
        size_t cdata = pos + 8;
        if (cdata + csz > got) break;

        if (memcmp(cid, "fmt ", 4) == 0 && csz >= 16) {
            channels = (int)rd16_le_u(buf + cdata + 2);
            sample_rate = (int)rd32_le_u(buf + cdata + 4);
            block_align = (int)rd16_le_u(buf + cdata + 12);
        } else if (memcmp(cid, "fact", 4) == 0 && csz >= 8) {
            fact_samples = rd32_le_u(buf + cdata);
            fact_delay = rd32_le_u(buf + cdata + 4);
        } else if (memcmp(cid, "smpl", 4) == 0 && csz >= 36) {
            uint32_t nloops = rd32_le_u(buf + cdata + 28);
            if (nloops > 0 && csz >= 36 + 24) {
                smpl_start = rd32_le_u(buf + cdata + 36 + 8);
                smpl_end = rd32_le_u(buf + cdata + 36 + 12);
                has_smpl_loop = 1;
            }
        } else if (memcmp(cid, "data", 4) == 0) {
            data_ptr = buf + cdata;
            data_sz = csz;
        }
        pos = cdata + csz + (csz & 1u);
    }

    if (!data_ptr || data_sz == 0 || sample_rate <= 0 || channels <= 0 || block_align <= 0) {
        free(buf);
        return NULL;
    }

    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_ATRAC3P);
    if (!codec) { free(buf); return NULL; }
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    AVPacket *pkt = av_packet_alloc();
    AVFrame *fr = av_frame_alloc();
    if (!ctx || !pkt || !fr) {
        if (fr) av_frame_free(&fr);
        if (pkt) av_packet_free(&pkt);
        if (ctx) avcodec_free_context(&ctx);
        free(buf);
        return NULL;
    }

    ctx->sample_rate = sample_rate;
    av_channel_layout_default(&ctx->ch_layout, channels);
    ctx->block_align = block_align;
    if (avcodec_open2(ctx, codec, NULL) < 0) {
        LOGE("SND0.AT3: failed to open ATRAC3+ decoder (%d Hz, %d ch, align=%d)",
             sample_rate, channels, block_align);
        av_frame_free(&fr);
        av_packet_free(&pkt);
        avcodec_free_context(&ctx);
        free(buf);
        return NULL;
    }

    size_t max_pkts = data_sz / (size_t)block_align;
    size_t pcm_cap_frames = (max_pkts + 4u) * 2048u;
    size_t pcm_len_frames = 0;
    int16_t *pcm = (int16_t *)malloc(pcm_cap_frames * 2u * sizeof(int16_t));
    if (!pcm) {
        av_frame_free(&fr);
        av_packet_free(&pkt);
        avcodec_free_context(&ctx);
        free(buf);
        return NULL;
    }

    for (size_t p = 0; p < max_pkts; p++) {
        if (av_new_packet(pkt, block_align) != 0) break;
        memcpy(pkt->data, data_ptr + p * (size_t)block_align, (size_t)block_align);
        if (avcodec_send_packet(ctx, pkt) == 0) {
            while (avcodec_receive_frame(ctx, fr) == 0) {
                int nb = fr->nb_samples;
                int ch = fr->ch_layout.nb_channels;
                if (ch < 1) ch = 1;
                if (pcm_len_frames + (size_t)nb > pcm_cap_frames) {
                    size_t ncap = pcm_cap_frames * 2u + (size_t)nb;
                    int16_t *npcm = (int16_t *)realloc(pcm, ncap * 2u * sizeof(int16_t));
                    if (!npcm) { av_frame_unref(fr); break; }
                    pcm = npcm;
                    pcm_cap_frames = ncap;
                }
                int16_t *dst = pcm + pcm_len_frames * 2u;
                if (fr->format == AV_SAMPLE_FMT_FLTP) {
                    const float *l = (const float *)fr->extended_data[0];
                    const float *r = (ch > 1) ? (const float *)fr->extended_data[1] : l;
                    for (int i = 0; i < nb; i++) {
                        dst[i * 2]     = flt_to_s16(l[i]);
                        dst[i * 2 + 1] = flt_to_s16(r[i]);
                    }
                } else if (fr->format == AV_SAMPLE_FMT_FLT) {
                    const float *s = (const float *)fr->extended_data[0];
                    for (int i = 0; i < nb; i++) {
                        dst[i * 2]     = flt_to_s16(s[i * ch]);
                        dst[i * 2 + 1] = flt_to_s16(s[i * ch + (ch > 1 ? 1 : 0)]);
                    }
                } else {
                    memset(dst, 0, (size_t)nb * 2u * sizeof(int16_t));
                }
                pcm_len_frames += (size_t)nb;
                av_frame_unref(fr);
            }
        }
        av_packet_unref(pkt);
    }

    av_frame_free(&fr);
    av_packet_free(&pkt);
    avcodec_free_context(&ctx);
    free(buf);

    if (pcm_len_frames == 0) {
        free(pcm);
        return NULL;
    }

    /* Slice cleanly using smpl loop points (or fact encoder delay/length) */
    size_t start_fr = 0;
    size_t end_fr = pcm_len_frames;
    if (has_smpl_loop && smpl_end > smpl_start && smpl_end < pcm_len_frames) {
        start_fr = (size_t)smpl_start;
        end_fr = (size_t)smpl_end + 1u;
    } else if (fact_samples > 0) {
        if ((size_t)fact_delay < pcm_len_frames) start_fr = (size_t)fact_delay;
        if (start_fr + (size_t)fact_samples <= pcm_len_frames) {
            end_fr = start_fr + (size_t)fact_samples;
        }
    }
    if (end_fr > pcm_len_frames) end_fr = pcm_len_frames;
    if (end_fr <= start_fr) { start_fr = 0; end_fr = pcm_len_frames; }

    size_t out_frames = end_fr - start_fr;
    size_t out_samples = out_frames * 2u;
    jshortArray arr = (*env)->NewShortArray(env, (jsize)out_samples);
    if (arr) {
        (*env)->SetShortArrayRegion(env, arr, 0, (jsize)out_samples,
                                    (const jshort *)(pcm + start_fr * 2u));
    }
    if (outMeta && (*env)->GetArrayLength(env, outMeta) >= 3) {
        jint m[3] = { sample_rate, 2, (jint)out_frames };
        (*env)->SetIntArrayRegion(env, outMeta, 0, 3, m);
    }
    LOGI("Decoded SND0.AT3: sr=%d raw=%zu loop=[%zu..%zu) out=%zu frames",
         sample_rate, pcm_len_frames, start_fr, end_fr, out_frames);
    free(pcm);
    return arr;
}
