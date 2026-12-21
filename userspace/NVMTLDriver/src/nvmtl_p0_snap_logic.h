#ifndef NVMTL_P0_SNAP_LOGIC_H
#define NVMTL_P0_SNAP_LOGIC_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#ifndef NVMTL_SNAP_DIRTY_MAX
#define NVMTL_SNAP_DIRTY_MAX 16u
#endif

#define NVMTL_SNAP_DIRTY_PSO     (1u << 0)
#define NVMTL_SNAP_DIRTY_SCISSOR (1u << 1)
#define NVMTL_SNAP_DIRTY_VBUF    (1u << 2)
#define NVMTL_SNAP_DIRTY_FBUF    (1u << 3)
#define NVMTL_SNAP_DIRTY_FTEX    (1u << 4)
#define NVMTL_SNAP_DIRTY_VTEX    (1u << 5)
#define NVMTL_SNAP_DIRTY_FSAMP   (1u << 6)
#define NVMTL_SNAP_DIRTY_VSAMP   (1u << 7)
#define NVMTL_SNAP_DIRTY_DYN     (1u << 8)
#define NVMTL_SNAP_DIRTY_SELF    (1u << 9)
#define NVMTL_SNAP_DIRTY_ALL     0x3ffu

typedef struct nvmtl_snap_sync_state {
    void *snapImg;
    void *srcImg;
    uint32_t colIndex;
    uint8_t validFull;
    uint8_t dirtyOverflow;
    uint8_t dirtyCount;
    uint8_t validPartial;
    nvk_copy_rect validRect;
    nvk_copy_rect dirtyBBox;
    nvk_copy_rect dirtyRects[NVMTL_SNAP_DIRTY_MAX];
} nvmtl_snap_sync_state;

static inline int nvmtl_p0_rects_disjoint(nvk_copy_rect a, nvk_copy_rect b) {
    if (a.width == 0u || a.height == 0u || b.width == 0u || b.height == 0u) return 1;
    const uint64_t ax0 = (uint64_t)a.origin_x;
    const uint64_t ay0 = (uint64_t)a.origin_y;
    const uint64_t ax1 = ax0 + (uint64_t)a.width;
    const uint64_t ay1 = ay0 + (uint64_t)a.height;
    const uint64_t bx0 = (uint64_t)b.origin_x;
    const uint64_t by0 = (uint64_t)b.origin_y;
    const uint64_t bx1 = bx0 + (uint64_t)b.width;
    const uint64_t by1 = by0 + (uint64_t)b.height;
    return (ax1 <= bx0) || (bx1 <= ax0) || (ay1 <= by0) || (by1 <= ay0);
}

static inline int nvmtl_p0_rects_touch_or_overlap(nvk_copy_rect a, nvk_copy_rect b) {
    if (a.width == 0u || a.height == 0u || b.width == 0u || b.height == 0u) return 0;
    const uint64_t ax0 = (uint64_t)a.origin_x;
    const uint64_t ay0 = (uint64_t)a.origin_y;
    const uint64_t ax1 = ax0 + (uint64_t)a.width;
    const uint64_t ay1 = ay0 + (uint64_t)a.height;
    const uint64_t bx0 = (uint64_t)b.origin_x;
    const uint64_t by0 = (uint64_t)b.origin_y;
    const uint64_t bx1 = bx0 + (uint64_t)b.width;
    const uint64_t by1 = by0 + (uint64_t)b.height;
    return (ax0 <= bx1 && bx0 <= ax1 && ay0 <= by1 && by0 <= ay1) ? 1 : 0;
}

static inline int nvmtl_p0_rect_contains(nvk_copy_rect outer, nvk_copy_rect inner) {
    if (inner.width == 0u || inner.height == 0u) return 0;
    const uint64_t ox0 = (uint64_t)outer.origin_x, oy0 = (uint64_t)outer.origin_y;
    const uint64_t ox1 = ox0 + (uint64_t)outer.width, oy1 = oy0 + (uint64_t)outer.height;
    const uint64_t ix0 = (uint64_t)inner.origin_x, iy0 = (uint64_t)inner.origin_y;
    const uint64_t ix1 = ix0 + (uint64_t)inner.width, iy1 = iy0 + (uint64_t)inner.height;
    return (ix0 >= ox0 && iy0 >= oy0 && ix1 <= ox1 && iy1 <= oy1) ? 1 : 0;
}

static inline nvk_copy_rect nvmtl_p0_rect_union(nvk_copy_rect a, nvk_copy_rect b) {
    if (a.width == 0u || a.height == 0u) return b;
    if (b.width == 0u || b.height == 0u) return a;
    const uint32_t x0 = a.origin_x < b.origin_x ? a.origin_x : b.origin_x;
    const uint32_t y0 = a.origin_y < b.origin_y ? a.origin_y : b.origin_y;
    const uint64_t ax1 = (uint64_t)a.origin_x + (uint64_t)a.width;
    const uint64_t ay1 = (uint64_t)a.origin_y + (uint64_t)a.height;
    const uint64_t bx1 = (uint64_t)b.origin_x + (uint64_t)b.width;
    const uint64_t by1 = (uint64_t)b.origin_y + (uint64_t)b.height;
    const uint64_t x1 = ax1 > bx1 ? ax1 : bx1;
    const uint64_t y1 = ay1 > by1 ? ay1 : by1;
    nvk_copy_rect out = { x0, y0, (uint32_t)(x1 - (uint64_t)x0), (uint32_t)(y1 - (uint64_t)y0) };
    return out;
}

static inline int nvmtl_p0_compute_exact_write_rect(uint32_t colW, uint32_t colH,
                                                    int hasScissor, const uint32_t sc[4],
                                                    int hasViewport, const float vp[6],
                                                    nvk_copy_rect *outRect) {
    if (!outRect || !colW || !colH || !hasScissor || !sc) return 0;
    const uint32_t sx0 = sc[0] > colW ? colW : sc[0];
    const uint32_t sy0 = sc[1] > colH ? colH : sc[1];
    const uint32_t sx1 = sc[2] > colW - sx0 ? colW : sx0 + sc[2];
    const uint32_t sy1 = sc[3] > colH - sy0 ? colH : sy0 + sc[3];
    uint32_t x0 = sx0, y0 = sy0, x1 = sx1, y1 = sy1;
    if (hasViewport && vp) {
        const double vx0 = fmin((double)vp[0], (double)vp[0] + (double)vp[2]);
        const double vx1 = fmax((double)vp[0], (double)vp[0] + (double)vp[2]);
        const double vy0 = fmin((double)vp[1], (double)vp[1] + (double)vp[3]);
        const double vy1 = fmax((double)vp[1], (double)vp[1] + (double)vp[3]);
        if (isfinite(vx0) && isfinite(vx1) && isfinite(vy0) && isfinite(vy1)) {
            const double fv0 = floor(vx0) - 1.0, fv1 = ceil(vx1) + 1.0;
            const double fy0 = floor(vy0) - 1.0, fy1 = ceil(vy1) + 1.0;
            const uint32_t ux0 = fv0 <= 0.0 ? 0u : (fv0 >= (double)colW ? colW : (uint32_t)fv0);
            const uint32_t uy0 = fy0 <= 0.0 ? 0u : (fy0 >= (double)colH ? colH : (uint32_t)fy0);
            const uint32_t ux1 = fv1 <= 0.0 ? 0u : (fv1 >= (double)colW ? colW : (uint32_t)fv1);
            const uint32_t uy1 = fy1 <= 0.0 ? 0u : (fy1 >= (double)colH ? colH : (uint32_t)fy1);
            if (ux0 > x0) x0 = ux0;
            if (uy0 > y0) y0 = uy0;
            if (ux1 < x1) x1 = ux1;
            if (uy1 < y1) y1 = uy1;
        }
    }
    if (x1 <= x0 || y1 <= y0) {
        outRect->origin_x = 0u;
        outRect->origin_y = 0u;
        outRect->width = 0u;
        outRect->height = 0u;
        return 0;
    }
    outRect->origin_x = x0;
    outRect->origin_y = y0;
    outRect->width = x1 - x0;
    outRect->height = y1 - y0;
    return 1;
}

static inline void nvmtl_p0_snap_sync_invalidate(nvmtl_snap_sync_state *sync) {
    if (!sync) return;
    sync->validFull = 0u;
    sync->validPartial = 0u;
    sync->dirtyOverflow = 0u;
    sync->dirtyCount = 0u;
    sync->snapImg = NULL;
    sync->srcImg = NULL;
    memset(&sync->validRect, 0, sizeof(sync->validRect));
    memset(&sync->dirtyBBox, 0, sizeof(sync->dirtyBBox));
}

static inline void nvmtl_p0_snap_sync_on_full_copy(nvmtl_snap_sync_state *sync,
                                                   void *snapImg, void *srcImg, uint32_t colIndex) {
    if (!sync) return;
    sync->snapImg = snapImg;
    sync->srcImg = srcImg;
    sync->colIndex = colIndex;
    sync->validFull = (snapImg && srcImg) ? 1u : 0u;
    sync->validPartial = 0u;
    sync->dirtyOverflow = 0u;
    sync->dirtyCount = 0u;
    memset(&sync->validRect, 0, sizeof(sync->validRect));
    memset(&sync->dirtyBBox, 0, sizeof(sync->dirtyBBox));
}

static inline void nvmtl_p0_snap_sync_on_crop_copy(nvmtl_snap_sync_state *sync,
                                                   void *snapImg, void *srcImg, uint32_t colIndex,
                                                   uint32_t colW, uint32_t colH, nvk_copy_rect cropRect) {
    if (!sync || !snapImg || !srcImg || !cropRect.width || !cropRect.height) return;
    if (cropRect.origin_x == 0u && cropRect.origin_y == 0u &&
        cropRect.width >= colW && cropRect.height >= colH) {
        nvmtl_p0_snap_sync_on_full_copy(sync, snapImg, srcImg, colIndex);
        return;
    }
    if (sync->validFull && sync->snapImg == snapImg && sync->srcImg == srcImg && sync->colIndex == colIndex) {
        if (!sync->dirtyOverflow && sync->dirtyCount > 0u && nvmtl_p0_rect_contains(cropRect, sync->dirtyBBox)) {
            sync->dirtyCount = 0u;
            memset(&sync->dirtyBBox, 0, sizeof(sync->dirtyBBox));
        }
        return;
    }
    sync->snapImg = snapImg;
    sync->srcImg = srcImg;
    sync->colIndex = colIndex;
    sync->validFull = 0u;
    sync->validPartial = 1u;
    sync->validRect = cropRect;
    sync->dirtyOverflow = 0u;
    sync->dirtyCount = 0u;
    memset(&sync->dirtyBBox, 0, sizeof(sync->dirtyBBox));
}

static inline void nvmtl_p0_snap_sync_on_patch_copy(nvmtl_snap_sync_state *sync) {
    if (!sync || !sync->validFull) return;
    sync->dirtyOverflow = 0u;
    sync->dirtyCount = 0u;
    memset(&sync->dirtyBBox, 0, sizeof(sync->dirtyBBox));
}

static inline void nvmtl_p0_snap_sync_mark_dirty(nvmtl_snap_sync_state *sync,
                                                 int hasExactRect, nvk_copy_rect rect) {
    if (!sync || (!sync->validFull && !sync->validPartial) || sync->dirtyOverflow) return;
    if (!hasExactRect) {
        sync->dirtyOverflow = 1u;
        return;
    }
    if (rect.width == 0u || rect.height == 0u) return;
    if (sync->dirtyCount == 0u) {
        sync->dirtyRects[0] = rect;
        sync->dirtyCount = 1u;
        sync->dirtyBBox = rect;
        return;
    }
    sync->dirtyBBox = nvmtl_p0_rect_union(sync->dirtyBBox, rect);
    /* Try coalescing with any touching/overlapping dirty rect to keep list compact */
    for (uint8_t i = 0u; i < sync->dirtyCount; i++) {
        if (nvmtl_p0_rects_touch_or_overlap(sync->dirtyRects[i], rect)) {
            sync->dirtyRects[i] = nvmtl_p0_rect_union(sync->dirtyRects[i], rect);
            /* Secondary pass: collapse newly overlapping entries */
            uint8_t j = (uint8_t)(i + 1u);
            while (j < sync->dirtyCount) {
                if (nvmtl_p0_rects_touch_or_overlap(sync->dirtyRects[i], sync->dirtyRects[j])) {
                    sync->dirtyRects[i] = nvmtl_p0_rect_union(sync->dirtyRects[i], sync->dirtyRects[j]);
                    sync->dirtyRects[j] = sync->dirtyRects[--sync->dirtyCount];
                } else {
                    j++;
                }
            }
            return;
        }
    }
    if (sync->dirtyCount < NVMTL_SNAP_DIRTY_MAX) {
        sync->dirtyRects[sync->dirtyCount++] = rect;
        return;
    }
    sync->dirtyOverflow = 1u;
}

static inline int nvmtl_p0_snap_sync_can_reuse(const nvmtl_snap_sync_state *sync,
                                               const void *srcImg, uint32_t colIndex,
                                               int exactFc, int hasExactRect, nvk_copy_rect writeRect) {
    if (!sync || (!sync->validFull && !sync->validPartial) || sync->dirtyOverflow) return 0;
    if (!sync->snapImg || sync->srcImg != srcImg || sync->colIndex != colIndex) return 0;
    if (!sync->validFull) {
        if (!exactFc || !hasExactRect || !nvmtl_p0_rect_contains(sync->validRect, writeRect)) return 0;
        if (sync->dirtyCount == 0u) return 1;
        if (nvmtl_p0_rects_disjoint(sync->dirtyBBox, writeRect)) return 1;
        for (uint8_t i = 0u; i < sync->dirtyCount; i++) {
            if (!nvmtl_p0_rects_disjoint(sync->dirtyRects[i], writeRect)) return 0;
        }
        return 1;
    }
    if (sync->dirtyCount == 0u) return 1;
    if (!exactFc) return 0;
    if (!hasExactRect || writeRect.width == 0u || writeRect.height == 0u) return 0;
    if (nvmtl_p0_rects_disjoint(sync->dirtyBBox, writeRect)) return 1;
    for (uint8_t i = 0u; i < sync->dirtyCount; i++) {
        if (!nvmtl_p0_rects_disjoint(sync->dirtyRects[i], writeRect)) return 0;
    }
    return 1;
}

static inline int nvmtl_p0_snap_sync_collect_patch(const nvmtl_snap_sync_state *sync,
                                                   uint32_t colW, uint32_t colH,
                                                   nvk_copy_rect outRects[NVMTL_SNAP_DIRTY_MAX],
                                                   uint32_t *outCount) {
    if (!sync || !sync->validFull || sync->dirtyOverflow || sync->dirtyCount == 0u || !colW || !colH) return 0;
    uint64_t areaSum = 0ull;
    const uint64_t fullPx = (uint64_t)colW * (uint64_t)colH;
    uint32_t cnt = 0u;
    for (uint8_t i = 0u; i < sync->dirtyCount && cnt < NVMTL_SNAP_DIRTY_MAX; i++) {
        nvk_copy_rect r = sync->dirtyRects[i];
        if (r.origin_x >= colW || r.origin_y >= colH || !r.width || !r.height) continue;
        if (r.width > colW - r.origin_x) r.width = colW - r.origin_x;
        if (r.height > colH - r.origin_y) r.height = colH - r.origin_y;
        if (!r.width || !r.height) continue;
        areaSum += (uint64_t)r.width * (uint64_t)r.height;
        outRects[cnt++] = r;
    }
    if (cnt == 0u) return 0;
    if (areaSum * 100ull >= 65ull * fullPx) return 0;
    *outCount = cnt;
    return 1;
}

#endif
