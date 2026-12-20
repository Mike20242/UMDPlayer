/* psprecomp — PSP UMD / PSMF binary constants and structures.
 *
 * Clean MIT-licensed C11 definitions matching the public Sony PSP ABI
 * documented in the sibling `../rust-psp` repository (MIT License):
 *   - psp/src/sys/umd.rs   (UmdType, UmdStateFlags)
 *   - psp/src/sys/psmf.rs  (ScePsmf_EP, ScePsmf_EntryPoint, ScePsmf_GroupStream)
 *
 * Keeping `rust-psp` external in `../rust-psp` lets UMDPlayer stay pure C11
 * with zero Rust toolchain requirements while staying aligned with PSP ABI specs.
 */
#ifndef PSPRECOMP_PSMF_DEFS_H
#define PSPRECOMP_PSMF_DEFS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* UMD disc types (matching rust-psp `psp::sys::UmdType`). */
typedef enum {
    PSP_UMD_TYPE_GAME  = 0x10,
    PSP_UMD_TYPE_VIDEO = 0x20,
    PSP_UMD_TYPE_AUDIO = 0x40,
} psp_umd_type;

/* UMD drive state flags (matching rust-psp `psp::sys::UmdStateFlags`). */
enum {
    PSP_UMD_NOT_PRESENT = 0x01,
    PSP_UMD_PRESENT     = 0x02,
    PSP_UMD_CHANGED     = 0x04,
    PSP_UMD_INITING     = 0x08,
    PSP_UMD_INITED      = 0x10,
    PSP_UMD_READY       = 0x20,
};

/* On-disc PSMF / CLPI0088 big-endian EP entry (matching `ScePsmf_EP`). */
typedef struct {
    uint8_t pic_copy_and_msb_pts[2];
    uint8_t pts_ep_start[4];
    uint8_t rpn_ep_start[4];
} psp_psmf_ep_raw;

/* Decoded EP entry (matching `ScePsmf_EntryPoint`). */
typedef struct {
    uint32_t pts_ep_start;
    uint32_t ep_start_offset;
} psp_psmf_entry_point;

/* PSMF stream descriptor IDs inside MPEG-PS private_stream_1 (0xBD). */
#define PSP_PSMF_VIDEO_SID       0xE0
#define PSP_PSMF_PRIVATE_SID     0xBD
#define PSP_PSMF_AUDIO_SUB_BASE  0x00
#define PSP_PSMF_SUB_SUB_BASE    0x80
#define PSP_PSMF_CLOCK_HZ        90000

/* Convert UMD_DATA.BIN disc type token ("G", "V", "A") to psp_umd_type. */
static inline int psp_umd_type_from_code(const char *code) {
    if (!code || !code[0]) return 0;
    if (code[0] == 'V' || code[0] == 'v') return PSP_UMD_TYPE_VIDEO;
    if (code[0] == 'G' || code[0] == 'g') return PSP_UMD_TYPE_GAME;
    if (code[0] == 'A' || code[0] == 'a') return PSP_UMD_TYPE_AUDIO;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* PSPRECOMP_PSMF_DEFS_H */
