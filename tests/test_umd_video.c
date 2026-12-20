/* Self-contained unit tests for psprecomp's UMD Video parsers (no game data). */

#include "psprecomp/umd_video.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); \
        g_fail++; \
    } \
} while (0)

static void wr16_be(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFF);
}
static void wr32_be(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFF);
    p[2] = (uint8_t)((v >> 8) & 0xFF);
    p[3] = (uint8_t)(v & 0xFF);
}
static void wr32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)(v >> 24);
}

static void test_atrac3p_header(void) {
    /* 0x0F 0xD0 0x48 0x3F -> 48kHz, stereo, (0x3F+1)*8 = 512 bytes */
    const uint8_t h1[8] = { 0x0F, 0xD0, 0x48, 0x3F, 0, 0, 0, 0 };
    int sr = 0, ch = 0, fsz = 0;
    CHECK(umd_parse_atrac3p_hdr(h1, &sr, &ch, &fsz) == 0, "valid 512B ATRAC3+ hdr");
    CHECK(sr == 48000, "sr == 48000");
    CHECK(ch == 2, "ch == 2");
    CHECK(fsz == 512, "fsz == 512");

    /* 0x0F 0xD0 0x48 0x2A -> 48kHz, stereo, (0x2A+1)*8 = 344 bytes */
    const uint8_t h2[8] = { 0x0F, 0xD0, 0x48, 0x2A, 0, 0, 0, 0 };
    CHECK(umd_parse_atrac3p_hdr(h2, &sr, &ch, &fsz) == 0, "valid 344B ATRAC3+ hdr");
    CHECK(fsz == 344, "fsz == 344");

    /* Invalid sync word */
    const uint8_t bad[8] = { 0x00, 0x00, 0x48, 0x3F, 0, 0, 0, 0 };
    CHECK(umd_parse_atrac3p_hdr(bad, &sr, &ch, &fsz) == -1, "reject bad sync");
}

static void test_clp_parser(void) {
    uint8_t buf[256];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, "CLPI0088", 8);
    wr32_be(buf + 0x08, 0x30);
    wr32_be(buf + 0x0C, 0x70); /* EP map at 0x70 */
    wr16_be(buf + 0x40, 3);    /* 3 streams: video, ja audio, en sub */

    /* Stream 0: video 0xE0 */
    buf[0x42] = 0xE0; buf[0x43] = 0x00;
    /* Stream 1: audio 0xBD 0x00 "ja" */
    buf[0x50] = 0xBD; buf[0x51] = 0x00; buf[0x58] = 'j'; buf[0x59] = 'a';
    wr16_be(buf + 0x5A, 0x0201);
    /* Stream 2: sub 0xBD 0x80 "en" */
    buf[0x5E] = 0xBD; buf[0x5F] = 0x80; buf[0x66] = 'e'; buf[0x67] = 'n';
    wr16_be(buf + 0x68, 0x0020);

    /* EP map: 1 stream (0xE0) with 3 entries at rel=0x0C */
    wr16_be(buf + 0x70 + 6, 1);
    buf[0x70 + 8] = 0xE0;
    wr32_be(buf + 0x70 + 10, 3);
    wr32_be(buf + 0x70 + 14, 0x0C);
    size_t ep0 = 0x70 + 0x0C + 6;
    wr16_be(buf + ep0, 0xC000); wr32_be(buf + ep0 + 2,  90000); wr32_be(buf + ep0 + 6,   0);
    wr16_be(buf + ep0 + 10, 0xC000); wr32_be(buf + ep0 + 12, 180000); wr32_be(buf + ep0 + 16, 150);
    wr16_be(buf + ep0 + 20, 0xC000); wr32_be(buf + ep0 + 22, 450000); wr32_be(buf + ep0 + 26, 900);

    umd_clip clip;
    memset(&clip, 0, sizeof(clip));
    CHECK(umd_parse_clp(buf, sizeof(buf), &clip) == 0, "parse synthetic CLP");
    CHECK(clip.n_streams == 3, "CLP n_streams == 3");
    CHECK(clip.streams[0].kind == UMD_STREAM_VIDEO, "stream 0 is video");
    CHECK(clip.streams[1].kind == UMD_STREAM_AUDIO && strcmp(clip.streams[1].lang, "ja") == 0, "stream 1 is ja audio");
    CHECK(clip.streams[2].kind == UMD_STREAM_SUB && strcmp(clip.streams[2].lang, "en") == 0, "stream 2 is en sub");
    CHECK(clip.n_ep == 3, "CLP n_ep == 3");

    uint32_t actual = 0;
    CHECK(umd_clip_seek_sector(&clip, 200000, &actual) == 150, "seek 200k -> sector 150");
    CHECK(actual == 180000, "actual pts == 180000");
    CHECK(umd_clip_seek_sector(&clip, 999999, &actual) == 900, "seek past end -> sector 900");
    free(clip.ep);
}

static void test_playlist_parser(void) {
    uint8_t buf[256];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, "UMDV0088", 8);
    wr32_be(buf + 0x08, 0x20);  /* table at 0x20 */
    wr16_be(buf + 0x24, 1);     /* 1 playlist */

    size_t cur = 0x26;
    wr16_be(buf + cur + 2, 0x90); /* rec_len */
    wr16_be(buf + cur + 4, 0x46); /* items_rel */
    wr16_be(buf + cur + 6, 0x66); /* marks_rel */

    /* Name at cur + 0x36 */
    buf[cur + 0x36] = 6;
    memcpy(buf + cur + 0x37, "3_Main", 6);

    /* Play item at cur + 2 + 0x46 */
    size_t pb = cur + 2 + 0x46;
    wr16_be(buf + pb + 4, 1);
    size_t pi = pb + 6;
    wr32_be(buf + pi, 22);
    wr16_be(buf + pi + 4, 5);
    memcpy(buf + pi + 6, "00001", 5);
    wr32_be(buf + pi + 11 + 5, 90000);   /* in = 1.0s */
    wr32_be(buf + pi + 11 + 11, 990000); /* out = 11.0s */

    /* Mark at cur + 0x66 */
    size_t mb = cur + 0x66;
    wr16_be(buf + mb + 4, 1);
    wr32_be(buf + mb + 8, 0);
    wr32_be(buf + mb + 12, 540000); /* 6.0s */
    memcpy(buf + mb + 22, "Mark1", 5);

    umd_playlist *pls = NULL;
    int count = 0;
    CHECK(umd_parse_playlist(buf, sizeof(buf), &pls, &count) == 0, "parse synthetic playlist");
    CHECK(count == 1, "count == 1");
    if (pls && count == 1) {
        CHECK(strcmp(pls[0].name, "3_Main") == 0, "name == 3_Main");
        CHECK(pls[0].n_items == 1, "n_items == 1");
        CHECK(strcmp(pls[0].items[0].clip_name, "00001") == 0, "clip == 00001");
        double dur = umd_playlist_duration_sec(&pls[0]);
        CHECK(dur > 9.99 && dur < 10.01, "duration == 10.0s");
        CHECK(pls[0].n_marks == 1 && pls[0].marks[0].pts_90k == 540000, "mark pts == 540000");
        free(pls[0].items);
        free(pls[0].marks);
    }
    free(pls);
}

static void test_rco_parser(void) {
    uint8_t buf[256];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, "\x00PRF", 4);
    wr32_le(buf + 0x40, 0x60); /* str table */
    wr32_le(buf + 0x44, 12);
    memcpy(buf + 0x60, "tex_demo\0\0\0\0", 12);

    /* Minimal fake PNG (sig + IHDR + IEND) at 0x80 */
    static const uint8_t png[] = {
        0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A,
        0,0,0,13,'I','H','D','R', 0,0,0,16, 0,0,0,8, 8,6,0,0,0, 0,0,0,0,
        0,0,0,0,'I','E','N','D', 0,0,0,0
    };
    memcpy(buf + 0x80, png, sizeof(png));

    umd_rco_image *imgs = NULL;
    int n = 0;
    CHECK(umd_parse_rco_pngs(buf, sizeof(buf), &imgs, &n) == 0, "parse synthetic RCO");
    CHECK(n == 1, "found 1 PNG");
    if (imgs && n == 1) {
        CHECK(strcmp(imgs[0].name, "tex_demo") == 0, "label == tex_demo");
        CHECK(imgs[0].width == 16 && imgs[0].height == 8, "dims == 16x8");
        CHECK(imgs[0].size == sizeof(png), "size matches");
        free(imgs[0].data);
    }
    free(imgs);
}

int main(void) {
    test_atrac3p_header();
    test_clp_parser();
    test_playlist_parser();
    test_rco_parser();
    if (g_fail) {
        fprintf(stderr, "umd_video: %d failure(s)\n", g_fail);
        return 1;
    }
    printf("umd_video: all tests passed\n");
    return 0;
}
