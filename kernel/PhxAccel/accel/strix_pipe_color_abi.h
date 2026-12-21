// PhxAccel -> StrixAMDFB pipe colour, callPlatformFunction("strixSetPipeColor", &StrixPipeColorV1, ...).
// PhxAccel sends it only while the hardware LUT gate is on (debug.phxagdc_lut), once per transaction that changes the
// post gamma or the colour matrix, with the whole current state (CoreDisplay sends only what changed). Integers only:
// both kexts build with -mno-sse. Kept byte-identical in both trees (PhxAccel accel/, StrixAMDFB include/).
#ifndef STRIX_PIPE_COLOR_ABI_H
#define STRIX_PIPE_COLOR_ABI_H

#include <stdint.h>

#define STRIX_PIPE_COLOR_MAGIC    0x31435053u   /* 'SPC1' */
#define STRIX_PIPE_COLOR_LUT_N    256u
#define STRIX_PIPE_COLOR_F_MATRIX 0x1u          /* matrixQ16 holds a matrix CoreDisplay sent */
#define STRIX_PIPE_COLOR_F_LUT    0x2u          /* lutQ16 holds a post gamma CoreDisplay sent */

struct StrixPipeColorV1 {
    uint32_t magic;
    uint32_t size;                 /* sizeof(struct StrixPipeColorV1) */
    uint32_t head;
    uint32_t flags;
    uint32_t txnId;
    uint32_t reserved;
    int32_t  matrixQ16[12];        /* 3x4 row-major: out_r = m0 r + m1 g + m2 b + m3 (Q16, 65536 = 1.0) */
    int32_t  lutQ16[3][256];       /* post gamma per channel at input i/255, Q16 */
};

#endif
