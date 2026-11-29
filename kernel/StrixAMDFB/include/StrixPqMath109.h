#pragma once
#include <stdint.h>
#include "StrixPqPipe109.h"

namespace StrixPq109 {

static constexpr uint32_t kMaxLinear109        = 65535U;
static constexpr uint32_t kMaxHdrMillinits109  = 1107000U;
static constexpr uint32_t kMinSdrMillinits109  = 4000U;
static constexpr uint32_t kMinUsableLinear109  = 237U;     // round(4000 / 1107000 * 65535) == 237 (4.00 nits)
static constexpr uint32_t kHdrMultIdentity     = 0x0001f000U;

static inline uint32_t linearToMillinits(uint32_t lin)
{
    if (lin == 0U) return 0U;
    if (lin >= kMaxLinear109) return kMaxHdrMillinits109;
    return (uint32_t)(((uint64_t)lin * (uint64_t)kMaxHdrMillinits109 + 32767ULL) / 65535ULL);
}

static inline uint32_t millinitsToLinear(uint32_t mn)
{
    if (mn == 0U) return 0U;
    if (mn >= kMaxHdrMillinits109) return kMaxLinear109;
    return (uint32_t)(((uint64_t)mn * 65535ULL + (uint64_t)(kMaxHdrMillinits109 / 2U)) / (uint64_t)kMaxHdrMillinits109);
}

// Encode (mn / 80000.0) into DCN CM_HDR_MULT_COEF unsigned custom float (6-bit exp bias 31, 12-bit mantissa).
// Pure 64-bit rational arithmetic (-mno-sse safe): 80000 mNits == 1.0 -> 0x1f000.
static inline uint32_t cfU6M12FromMillinits(uint32_t mn)
{
    if (mn == 0U) return 0U;
    if (mn >= 80000U) {
        uint32_t k = 0U;
        while (k < 31U && (80000ULL << (k + 1U)) <= (uint64_t)mn) {
            k++;
        }
        uint64_t q = ((uint64_t)mn * 256ULL) / (5000ULL << k);
        uint32_t m = (q > 4096ULL) ? (uint32_t)(q - 4096ULL) : 0U;
        if (m > 4095U) m = 4095U;
        return (((31U + k) & 0x3fU) << 12) | m;
    } else {
        uint32_t j = 1U;
        while (j < 31U && ((uint64_t)mn << j) < 80000ULL) {
            j++;
        }
        if (j >= 31U) return 0U;
        uint64_t q = (((uint64_t)mn << j) * 256ULL) / 5000ULL;
        uint32_t m = (q > 4096ULL) ? (uint32_t)(q - 4096ULL) : 0U;
        if (m > 4095U) m = 4095U;
        return (((31U - j) & 0x3fU) << 12) | m;
    }
}

// Exact rational encoding of (lin / 65535) * (1107 / 80) == (lin * 369) / 1747600 into FP0.6.12.
// Matches b109_gen.py mult(lin) across all 0..65535 without intermediate millinit rounding.
static inline uint32_t cfU6M12FromLinear(uint32_t lin)
{
    if (lin == 0U) return 0U;
    if (lin > kMaxLinear109) lin = kMaxLinear109;
    const uint64_t num = (uint64_t)lin * 369ULL;
    const uint64_t den = 1747600ULL; // 21845 * 80; note 1747600 / 16 == 109225, 4096 / 16 == 256
    if (num >= den) {
        uint32_t k = 0U;
        while (k < 31U && (den << (k + 1U)) <= num) {
            k++;
        }
        uint64_t q = (num * 256ULL) / (109225ULL << k);
        uint32_t m = (q > 4096ULL) ? (uint32_t)(q - 4096ULL) : 0U;
        if (m > 4095U) m = 4095U;
        return (((31U + k) & 0x3fU) << 12) | m;
    } else {
        uint32_t j = 1U;
        while (j < 31U && (num << j) < den) {
            j++;
        }
        if (j >= 31U) return 0U;
        uint64_t q = ((num << j) * 256ULL) / 109225ULL;
        uint32_t m = (q > 4096ULL) ? (uint32_t)(q - 4096ULL) : 0U;
        if (m > 4095U) m = 4095U;
        return (((31U - j) & 0x3fU) << 12) | m;
    }
}

// Convert gamma-2.2 encoded white-point endpoint (peak / maxVal) to linear gain in S2.13 (8192 == 1.0).
static inline uint32_t gamma22GainS213(uint32_t peak, uint32_t maxVal)
{
    if (maxVal == 0U || peak >= maxVal) return 8192U;
    if (peak == 0U) return 0U;
    uint32_t t = (uint32_t)(((uint64_t)peak * 65536ULL + (uint64_t)(maxVal >> 1)) / (uint64_t)maxVal);
    if (t >= 65536U) return 8192U;
    uint32_t idx = t >> 8;
    uint32_t frac = t & 0xffU;
    return ((uint32_t)kStrixPow22Lut[idx] * (256U - frac) +
            (uint32_t)kStrixPow22Lut[idx + 1U] * frac + 128U) >> 8;
}

// Build the 6 DWORD registers (C11_C12 .. C33_C34) for CM0_CM_GAMUT_REMAP = M_panel_to_bt2020 * diag(gR, gG, gB).
// gR, gG, gB are linear gains in S2.13 (8192 == 1.0).
static inline void buildPanelToBt2020Words(uint32_t gR, uint32_t gG, uint32_t gB, uint32_t outWords[6])
{
    const uint32_t gCol[3] = { gR, gG, gB };
    for (int r = 0; r < 3; r++) {
        uint32_t rowS213[3];
        for (int c = 0; c < 3; c++) {
            int64_t prod = (int64_t)kPanelToBt2020Q20[r][c] * (int64_t)gCol[c];
            int32_t s = (int32_t)((prod >= 0) ? ((prod + (1LL << 19)) >> 20)
                                              : -(((-prod) + (1LL << 19)) >> 20));
            if (s < -32768) s = -32768;
            if (s > 32767)  s = 32767;
            rowS213[c] = (uint32_t)s & 0xffffU;
        }
        outWords[2 * r]     = rowS213[0] | (rowS213[1] << 16);
        outWords[2 * r + 1] = rowS213[2];
    }
}

} // namespace StrixPq109
