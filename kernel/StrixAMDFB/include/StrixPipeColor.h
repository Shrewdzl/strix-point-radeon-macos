// Hardware colour for the transactions CoreDisplay sends once the LUT capability is answered (PhxAccel
// debug.phxagdc_lut). Pure integer code (-mno-sse kernel, also built by tests/test_pipe_color.cpp).
//
// DPP0 order: PRE_DEGAM (ROM gamma 2.2, kept 0x11: the hardware cursor joins after it) -> CM_GAMCOR -> CM_GAMUT_REMAP
// (panel -> BT.2020, Route-B) -> HDR_MULT -> MPCC0 OGAM (PQ, untouched). CoreDisplay asks for out = Post(M * Lin(x)) in
// the encoded domain. Observed on macOS: steady state Post = identity, M = identity; Night Shift Post = x^(1/2.2)
// with a 3x3 M. Classes:
//   identity Post            -> GAMCOR bypass; GAMUT_REMAP = P * M (M = I: the Route-B words, bit for bit)
//   Post = x^(1/2.2)         -> Lin is the matching decode, so out_linear = M * y: GAMCOR bypass, GAMUT_REMAP = P * M
//   anything else            -> GAMCOR = G(y) = Post(y^(1/2.2))^2.2 (RAM A/B), GAMUT_REMAP = P * M (exact for M = I)
// Night Shift toe handling (debug.strix_enc22_mode 1): Night Shift's Post is x^(1/2.2) sampled at uniform linear points (a table of
// ~160 entries resampled to 256); linear interpolation of that table sits up to 1168 Q16 under the curve at the first
// indices (x < 3%), so the strict test (every index within 256) sent it to "anything else", whose G(y) assumes an
// identity linearisation and turns a gamma-1/2.2 Post into y^(1/2.2). kLutEnc22Toe accepts a curve that is within 256
// of x^(1/2.2) from index kEnc22ToeEnd on and, below it, stays between 0 and the curve (a chord) and does not fall: it
// takes the gamma-1/2.2 path. Reproducing the toe itself through GAMCOR would darken every output below (1/N)^(1/2.2)
// of the range (N the table size): the toe is the sampling, not the curve CoreDisplay means.
#pragma once
#include <stdint.h>
#include "strix_pipe_color_abi.h"
#include "StrixPipeColorTables.h"

namespace StrixPipeColor {

enum LutClass { kLutIdentity = 0, kLutEnc22 = 1, kLutOther = 2, kLutEnc22Toe = 3 };
static constexpr int32_t kLutTolQ16 = 256;      // 1/256: one 8-bit step
static constexpr int32_t kMatTolQ16 = 256;
static constexpr uint32_t kEnc22ToeEnd = 8u;    // indices 1..7 (x < 8/255) may sit under the curve

static inline int32_t absI32(int32_t v) { return v < 0 ? -v : v; }

static inline int32_t lutMaxDiff(const int32_t lut[3][256], const uint32_t *ref /* null = identity i/255 */)
{
    int32_t worst = 0;
    for (uint32_t i = 0; i < 256u; i++) {
        const int32_t want = ref ? (int32_t)ref[i] : (int32_t)((i * 65536u + 127u) / 255u);
        for (uint32_t c = 0; c < 3u; c++) {
            const int32_t d = absI32(lut[c][i] - want);
            if (d > worst) worst = d;
        }
    }
    return worst;
}

static inline LutClass classifyLut(const int32_t lut[3][256], int32_t *diffIdent, int32_t *diffEnc)
{
    const int32_t di = lutMaxDiff(lut, nullptr);
    const int32_t de = lutMaxDiff(lut, kSpcEnc22Q16);
    if (diffIdent) *diffIdent = di;
    if (diffEnc) *diffEnc = de;
    if (di <= kLutTolQ16) return kLutIdentity;
    if (de <= kLutTolQ16) return kLutEnc22;
    return kLutOther;
}

// mode 1: as classifyLut, plus kLutEnc22Toe. bodyOut: the largest difference from x^(1/2.2) at index kEnc22ToeEnd on.
static inline LutClass classifyLutToe(const int32_t lut[3][256], int32_t *diffIdent, int32_t *diffEnc, int32_t *bodyOut)
{
    const LutClass strict = classifyLut(lut, diffIdent, diffEnc);
    int32_t body = 0;
    bool toeOk = true;
    for (uint32_t c = 0; c < 3u; c++) {
        for (uint32_t i = kEnc22ToeEnd; i < 256u; i++) {
            const int32_t d = absI32(lut[c][i] - (int32_t)kSpcEnc22Q16[i]);
            if (d > body) body = d;
        }
        if (absI32(lut[c][0]) > kLutTolQ16) toeOk = false;
        for (uint32_t i = 1u; i < kEnc22ToeEnd; i++) {
            const int32_t v = lut[c][i];
            if (v < -kLutTolQ16 || v > (int32_t)kSpcEnc22Q16[i] + kLutTolQ16 || v < lut[c][i - 1u] - kLutTolQ16) toeOk = false;
        }
    }
    if (bodyOut) *bodyOut = body;
    if (strict != kLutOther) return strict;
    return (body <= kLutTolQ16 && toeOk) ? kLutEnc22Toe : kLutOther;
}

static inline bool matrixIsIdentity(const int32_t m[12])
{
    for (uint32_t r = 0; r < 3u; r++)
        for (uint32_t c = 0; c < 4u; c++) {
            const int32_t want = (c == r) ? 65536 : 0;
            if (absI32(m[r * 4u + c] - want) > kMatTolQ16) return false;
        }
    return true;
}

static inline bool matrixHasOffset(const int32_t m[12])
{
    return absI32(m[3]) > kMatTolQ16 || absI32(m[7]) > kMatTolQ16 || absI32(m[11]) > kMatTolQ16;
}

// CM_GAMUT_REMAP words (C11_C12 .. C33_C34, S2.13) for P * M, P the panel -> BT.2020 matrix in Q20, M Q16 (3x3 part).
// With M = I this reproduces StrixPq109::buildPanelToBt2020Words(8192, 8192, 8192) exactly.
static inline void composeGamutWords(const int32_t pQ20[3][3], const int32_t mQ16[12], uint32_t outWords[6])
{
    for (int r = 0; r < 3; r++) {
        uint32_t rowS213[3];
        for (int c = 0; c < 3; c++) {
            int64_t acc = 0;
            for (int k = 0; k < 3; k++) acc += (int64_t)pQ20[r][k] * (int64_t)mQ16[k * 4 + c];
            int64_t s = (acc >= 0) ? ((acc + (1LL << 22)) >> 23) : -(((-acc) + (1LL << 22)) >> 23);
            if (s < -32768) s = -32768;
            if (s > 32767) s = 32767;
            rowS213[c] = (uint32_t)s & 0xffffu;
        }
        outWords[2 * r] = rowS213[0] | (rowS213[1] << 16);
        outWords[2 * r + 1] = rowS213[2];
    }
}

// amdgpu convert_to_custom_float_format (unsigned, mantissa floored) from a Q30 value; eb exponent bits (bias
// 2^(eb-1)-1), mb mantissa bits. 0 for 0. Like amdgpu (and b109_gen.py cf), a value of 1.0 or more whose mantissa
// exceeds (2^mb - 1) / 2^mb goes up to the next power of two.
static inline uint32_t customFloatQ30(uint64_t q30, uint32_t eb, uint32_t mb)
{
    if (q30 == 0u) return 0u;
    uint32_t p = 63u;
    while (((q30 >> p) & 1u) == 0u) p--;
    const int32_t bias = (1 << (eb - 1u)) - 1;
    int32_t e = bias + (int32_t)p - 30;
    const int32_t eMax = (1 << eb) - 1;
    if (e <= 0) return 0u;
    uint64_t frac = q30 - (1ull << p);
    uint32_t m = (p >= mb) ? (uint32_t)(frac >> (p - mb)) : (uint32_t)(frac << (mb - p));
    if (p >= 30u && p <= 48u && (frac << mb) > ((((uint64_t)1 << mb) - 1u) << p)) { e++; m = 0u; }
    if (e > eMax) { e = eMax; m = (1u << mb) - 1u; }
    return (m & ((1u << mb) - 1u)) | ((uint32_t)e << mb);
}

// x^2.2 for x in Q16 (clamped to [0, 1]) -> Q30, linear interpolation over kSpcPow22Q30
static inline uint64_t pow22Q30(int32_t xQ16)
{
    if (xQ16 <= 0) return 0u;
    if (xQ16 >= 65536) return 1ull << 30;
    const uint32_t x = (uint32_t)xQ16;
    const uint32_t idx = x >> 6, frac = x & 63u;
    const uint64_t a = kSpcPow22Q30[idx], b = kSpcPow22Q30[idx + 1u];
    return (a * (64u - frac) + b * frac + 32u) >> 6;
}

// the post gamma of one channel at an encoded input in Q16 (linear interpolation between its 256 entries)
static inline int32_t lutAtQ16(const int32_t lut[256], uint32_t xQ16)
{
    if (xQ16 >= 65536u) return lut[255];
    const uint64_t pos = (uint64_t)xQ16 * 255u;   // index in Q16
    const uint32_t idx = (uint32_t)(pos >> 16), frac = (uint32_t)(pos & 0xffffu);
    const int64_t a = lut[idx], b = lut[idx + 1u];
    return (int32_t)((a * (int64_t)(65536u - frac) + b * (int64_t)frac + 32768) >> 16);
}

// One GAMCOR RAM's contents: the 35 set-up registers of RAM A/B (START_CNTL B/G/R, START_SLOPE_CNTL B/G/R,
// START_BASE_CNTL B/G/R, END_CNTL1/2 B, G, R, OFFSET B/G/R, REGION_0_1 .. REGION_32_33, in register order) and
// 257 18-bit custom-float base values per channel (b109's verified MPCC OGAM PWL format, DCN 3.5 cm3 block).
struct GamcorPlan {
    uint32_t setup[35];
    uint32_t data[3][SPC_PWL_POINTS];   // R, G, B
};

static inline void buildGamcorPlan(const int32_t lut[3][256], GamcorPlan *plan)
{
    for (uint32_t c = 0; c < 3u; c++)
        for (uint32_t j = 0; j < SPC_PWL_POINTS; j++)
            plan->data[c][j] = customFloatQ30(pow22Q30(lutAtQ16(lut[c], kSpcXEnc22Q16[j])), 6u, 12u);
    const uint64_t x0Q30 = 1ull << (30 + SPC_PWL_START_EXP);
    uint32_t *s = plan->setup;
    for (uint32_t c = 0; c < 3u; c++) {
        const uint32_t ch = 2u - c;   // registers run B, G, R
        const uint64_t y0 = pow22Q30(lutAtQ16(lut[ch], kSpcXEnc22Q16[0]));
        const uint64_t yEnd = pow22Q30(lutAtQ16(lut[ch], 65536u));
        s[c] = customFloatQ30(x0Q30, 6u, 12u);                                   // START_CNTL: x0, segment 0
        s[3u + c] = customFloatQ30(y0 << (uint32_t)(-SPC_PWL_START_EXP), 6u, 12u); // START_SLOPE: y0 / x0
        s[6u + c] = 0u;                                                          // START_BASE
        s[9u + 2u * c] = customFloatQ30(yEnd, 6u, 12u);                          // END_CNTL1: end base
        s[10u + 2u * c] = (customFloatQ30(0u, 6u, 10u) << 16) | customFloatQ30(1ull << 30, 6u, 10u);  // END_CNTL2
        s[15u + c] = 0u;                                                         // OFFSET
    }
    uint32_t offs[34], segs[34];
    for (uint32_t i = 0; i < 34u; i++) { offs[i] = 0u; segs[i] = (i < SPC_PWL_REGIONS) ? SPC_PWL_SEG_LOG2 : 0u; }
    for (uint32_t i = 1; i < 34u; i++)
        if (i - 1u < SPC_PWL_REGIONS) offs[i] = offs[i - 1u] + (1u << SPC_PWL_SEG_LOG2);
    for (uint32_t r = 0; r < 17u; r++) {
        const uint32_t a = 2u * r, b = 2u * r + 1u;
        s[18u + r] = (offs[a] & 0x1ffu) | ((segs[a] & 7u) << 12) | ((offs[b] & 0x1ffu) << 16) | ((segs[b] & 7u) << 28);
    }
}

// what the hardware should do for one pipe-colour state
struct Decision {
    LutClass lutClass;
    bool matrixIdentity;
    bool matrixOffset;     // CoreDisplay asked for an offset column: not representable, ignored
    bool useGamcor;        // program GAMCOR (else bypass)
    bool approx;           // Post and M both non-trivial in a way the hardware order cannot express exactly
    int32_t diffIdent, diffEnc, diffEncBody;
};

static inline Decision decide(const StrixPipeColorV1 &pc, bool gamcorAllowed)
{
    Decision d;
    d.lutClass = kLutIdentity; d.diffIdent = 0; d.diffEnc = 0; d.diffEncBody = 0;
    if (pc.flags & STRIX_PIPE_COLOR_F_LUT) d.lutClass = classifyLut(pc.lutQ16, &d.diffIdent, &d.diffEnc);
    d.matrixIdentity = !(pc.flags & STRIX_PIPE_COLOR_F_MATRIX) || matrixIsIdentity(pc.matrixQ16);
    d.matrixOffset = (pc.flags & STRIX_PIPE_COLOR_F_MATRIX) && matrixHasOffset(pc.matrixQ16);
    d.useGamcor = (d.lutClass == kLutOther) && gamcorAllowed;
    d.approx = (d.lutClass == kLutOther && !d.matrixIdentity) || (d.lutClass == kLutIdentity && !d.matrixIdentity) ||
               d.matrixOffset;
    return d;
}

// debug.strix_enc22_mode: 0 = strict decide(), 1 = kLutEnc22Toe goes the gamma-1/2.2 way (GAMCOR bypass,
// GAMUT_REMAP = P * M), as a strict x^(1/2.2) does. Every other case is decided as by decide().
static inline Decision decideMode(const StrixPipeColorV1 &pc, bool gamcorAllowed, int mode)
{
    Decision d = decide(pc, gamcorAllowed);
    if (mode <= 0 || !(pc.flags & STRIX_PIPE_COLOR_F_LUT)) return d;
    d.lutClass = classifyLutToe(pc.lutQ16, &d.diffIdent, &d.diffEnc, &d.diffEncBody);
    if (d.lutClass == kLutEnc22Toe) {
        d.useGamcor = false;
        d.approx = d.matrixOffset;
    }
    return d;
}

} // namespace StrixPipeColor
