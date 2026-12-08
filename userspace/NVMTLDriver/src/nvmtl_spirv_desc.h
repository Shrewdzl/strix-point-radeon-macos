#ifndef NVMTL_SPIRV_DESC_H
#define NVMTL_SPIRV_DESC_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define NVMTL_SD_NBUF 32u
#define NVMTL_SD_NTEX 128u
#define NVMTL_SD_NSAMP 32u
#define NVMTL_SD_ADDRESS_BINDING (NVMTL_SD_NBUF + NVMTL_SD_NTEX + NVMTL_SD_NSAMP)
#define NVMTL_SD_ADDRESS_BINDING_NUMBER 640u
#define NVMTL_SD_GL_UNIFORM_BINDING 641u
#define NVMTL_SD_NSTEX 128u
#define NVMTL_SD_STEX_BASE (NVMTL_SD_ADDRESS_BINDING + 1u)
#define NVMTL_SD_STEX_BINDING_NUMBER 480u
#define NVMTL_SD_NBIND (NVMTL_SD_STEX_BASE + NVMTL_SD_NSTEX)
#define NVMTL_SD_BIND_WORDS ((NVMTL_SD_NBIND + 63u) / 64u)

_Static_assert(NVMTL_SD_BIND_WORDS * 64u >= NVMTL_SD_NBIND, "dirty-slot bitmap must cover all bindings");
_Static_assert(NVMTL_SD_STEX_BASE <= 256u, "lastw[4] covers pre-storage bindings");

enum {
    NVMTL_SD_EMPTY = 0,
    NVMTL_SD_CONST,
    NVMTL_SD_ARRAY,
    NVMTL_SD_RUNTIME_ARRAY,
    NVMTL_SD_POINTER,
    NVMTL_SD_IMAGE,
    NVMTL_SD_VARIABLE
};

typedef struct {
    uint32_t objId;
    uint32_t kind;
    uint32_t primaryVal;
    uint32_t secondaryVal;
    uint32_t resolvedFlag;
    uint32_t descSet;
    uint32_t bindingNum;
    uint8_t hasSet;
    uint8_t hasBinding;
    uint8_t inUse;
} nvmtl_sd_node;

typedef struct {
    nvmtl_sd_node *nodes;
    uint32_t capacity;
    uint32_t count;
    int truncated;
    int outOfMemory;
} nvmtl_sd_map;

static inline uint32_t nvmtl_sd_hash(uint32_t objId)
{
    objId ^= objId >> 16;
    objId *= 0x7feb352du;
    objId ^= objId >> 15;
    objId *= 0x846ca68bu;
    objId ^= objId >> 16;
    return objId;
}

static inline nvmtl_sd_node *nvmtl_sd_insert(nvmtl_sd_map *mapPtr, uint32_t objId)
{
    if (!mapPtr->nodes || !mapPtr->capacity) return NULL;
    const uint32_t maskVal = mapPtr->capacity - 1u;
    uint32_t slotIdx = nvmtl_sd_hash(objId) & maskVal;
    for (uint32_t probe = 0u; probe < mapPtr->capacity; probe++) {
        nvmtl_sd_node *entry = &mapPtr->nodes[slotIdx];
        if (!entry->inUse) {
            memset(entry, 0, sizeof *entry);
            entry->inUse = 1u;
            entry->objId = objId;
            mapPtr->count++;
            return entry;
        }
        if (entry->objId == objId) return entry;
        slotIdx = (slotIdx + 1u) & maskVal;
    }
    mapPtr->outOfMemory = 1;
    return NULL;
}

static inline const nvmtl_sd_node *nvmtl_sd_lookup(const nvmtl_sd_map *mapPtr, uint32_t objId)
{
    if (!mapPtr->nodes || !mapPtr->capacity) return NULL;
    const uint32_t maskVal = mapPtr->capacity - 1u;
    uint32_t slotIdx = nvmtl_sd_hash(objId) & maskVal;
    for (uint32_t probe = 0u; probe < mapPtr->capacity; probe++) {
        const nvmtl_sd_node *entry = &mapPtr->nodes[slotIdx];
        if (!entry->inUse) return NULL;
        if (entry->objId == objId) return entry;
        slotIdx = (slotIdx + 1u) & maskVal;
    }
    return NULL;
}

static inline int nvmtl_sd_parse(const void *codeBytes, size_t byteCount, nvmtl_sd_map *mapPtr)
{
    memset(mapPtr, 0, sizeof *mapPtr);
    const uint32_t *words = (const uint32_t *)codeBytes;
    const size_t wordCount = byteCount / 4u;
    if (!codeBytes || wordCount < 5u || words[0] != 0x07230203u) return 0;
    const uint32_t idBound = words[3];
    if (!idBound || idBound >= (1u << 24)) return 0;
    size_t wantSlots = wordCount > (1u << 21) ? (size_t)(1u << 22) : wordCount * 2u;
    uint32_t tableCap = 16u;
    while ((size_t)tableCap < wantSlots) tableCap <<= 1;
    mapPtr->nodes = (nvmtl_sd_node *)calloc(tableCap, sizeof *mapPtr->nodes);
    if (!mapPtr->nodes) return 0;
    mapPtr->capacity = tableCap;
    for (size_t cursor = 5u; cursor < wordCount;) {
        const uint32_t instWords = words[cursor] >> 16;
        const uint32_t opCode = words[cursor] & 0xffffu;
        if (!instWords || cursor + instWords > wordCount) {
            mapPtr->truncated = 1;
            break;
        }
        switch (opCode) {
        case 43:
        case 50:
            if (instWords >= 4u) {
                nvmtl_sd_node *entry = nvmtl_sd_insert(mapPtr, words[cursor + 2u]);
                if (entry && entry->kind == NVMTL_SD_EMPTY) {
                    entry->kind = NVMTL_SD_CONST;
                    entry->primaryVal = words[cursor + 3u];
                }
            }
            break;
        case 28:
            if (instWords >= 4u) {
                nvmtl_sd_node *entry = nvmtl_sd_insert(mapPtr, words[cursor + 1u]);
                if (entry && entry->kind == NVMTL_SD_EMPTY) {
                    entry->kind = NVMTL_SD_ARRAY;
                    entry->primaryVal = words[cursor + 2u];
                    entry->secondaryVal = words[cursor + 3u];
                    entry->resolvedFlag = 0u;
                }
            }
            break;
        case 29:
            if (instWords >= 3u) {
                nvmtl_sd_node *entry = nvmtl_sd_insert(mapPtr, words[cursor + 1u]);
                if (entry && entry->kind == NVMTL_SD_EMPTY) {
                    entry->kind = NVMTL_SD_RUNTIME_ARRAY;
                    entry->primaryVal = words[cursor + 2u];
                }
            }
            break;
        case 32:
            if (instWords >= 4u) {
                nvmtl_sd_node *entry = nvmtl_sd_insert(mapPtr, words[cursor + 1u]);
                if (entry && entry->kind == NVMTL_SD_EMPTY) {
                    entry->kind = NVMTL_SD_POINTER;
                    entry->primaryVal = words[cursor + 3u];
                }
            }
            break;
        case 25:
            if (instWords >= 4u) {
                nvmtl_sd_node *entry = nvmtl_sd_insert(mapPtr, words[cursor + 1u]);
                if (entry && entry->kind == NVMTL_SD_EMPTY) {
                    entry->kind = NVMTL_SD_IMAGE;
                    entry->primaryVal = words[cursor + 3u];
                }
            }
            break;
        case 59:
            if (instWords >= 4u) {
                nvmtl_sd_node *entry = nvmtl_sd_insert(mapPtr, words[cursor + 2u]);
                if (entry && entry->kind == NVMTL_SD_EMPTY) {
                    entry->kind = NVMTL_SD_VARIABLE;
                    entry->primaryVal = words[cursor + 1u];
                }
            }
            break;
        case 71:
            if (instWords == 4u && (words[cursor + 2u] == 33u || words[cursor + 2u] == 34u)) {
                nvmtl_sd_node *entry = nvmtl_sd_insert(mapPtr, words[cursor + 1u]);
                if (entry) {
                    if (words[cursor + 2u] == 33u) {
                        entry->bindingNum = words[cursor + 3u];
                        entry->hasBinding = 1u;
                    } else {
                        entry->descSet = words[cursor + 3u];
                        entry->hasSet = 1u;
                    }
                }
            }
            break;
        default:
            break;
        }
        cursor += instWords;
    }
    if (mapPtr->outOfMemory) {
        free(mapPtr->nodes);
        memset(mapPtr, 0, sizeof *mapPtr);
        return 0;
    }
    for (uint32_t nodeIdx = 0u; nodeIdx < mapPtr->capacity; nodeIdx++) {
        nvmtl_sd_node *entry = &mapPtr->nodes[nodeIdx];
        if (!entry->inUse || entry->kind != NVMTL_SD_ARRAY) continue;
        const nvmtl_sd_node *lenNode = nvmtl_sd_lookup(mapPtr, entry->secondaryVal);
        if (lenNode && lenNode->kind == NVMTL_SD_CONST && lenNode->primaryVal != 0u) {
            entry->secondaryVal = lenNode->primaryVal;
            entry->resolvedFlag = 1u;
        } else {
            entry->secondaryVal = 0u;
            entry->resolvedFlag = 0u;
        }
    }
    return 1;
}

static inline int nvmtl_sd_excluded(const nvmtl_sd_node *entry, int skipFetch)
{
    return entry->hasSet && (entry->descSet == 2u || (skipFetch && entry->descSet == 3u));
}

static inline uint32_t nvmtl_sd_var_count(const nvmtl_sd_map *mapPtr, const nvmtl_sd_node *varNode, int *isKnown)
{
    *isKnown = 1;
    if (!varNode || varNode->kind != NVMTL_SD_VARIABLE) return 1u;
    const nvmtl_sd_node *typeNode = nvmtl_sd_lookup(mapPtr, varNode->primaryVal);
    if (typeNode && typeNode->kind == NVMTL_SD_POINTER) typeNode = nvmtl_sd_lookup(mapPtr, typeNode->primaryVal);
    uint64_t totalCount = 1ull;
    while (typeNode && typeNode->kind == NVMTL_SD_ARRAY) {
        if (!typeNode->resolvedFlag || !typeNode->secondaryVal) {
            *isKnown = 0;
            return 0u;
        }
        totalCount *= typeNode->secondaryVal;
        if (totalCount > 0x100000ull) {
            *isKnown = 0;
            return 0u;
        }
        typeNode = nvmtl_sd_lookup(mapPtr, typeNode->primaryVal);
    }
    if (typeNode && typeNode->kind == NVMTL_SD_RUNTIME_ARRAY) {
        *isKnown = 0;
        return 0u;
    }
    return (uint32_t)totalCount;
}

static inline int nvmtl_sd_band_span(uint32_t baseBinding, uint32_t elemCount, uint32_t *spanStart, uint32_t *spanEnd)
{
    uint32_t bandLimit = 0u;
    if (baseBinding < NVMTL_SD_NBUF) bandLimit = NVMTL_SD_NBUF;
    else if (baseBinding < NVMTL_SD_NBUF + NVMTL_SD_NTEX) bandLimit = NVMTL_SD_NBUF + NVMTL_SD_NTEX;
    else if (baseBinding < NVMTL_SD_ADDRESS_BINDING) bandLimit = NVMTL_SD_ADDRESS_BINDING;
    else if (baseBinding >= NVMTL_SD_STEX_BINDING_NUMBER && baseBinding < NVMTL_SD_STEX_BINDING_NUMBER + NVMTL_SD_NSTEX)
        bandLimit = NVMTL_SD_STEX_BINDING_NUMBER + NVMTL_SD_NSTEX;
    else return 0;
    uint64_t computedEnd = (uint64_t)baseBinding + (elemCount ? (uint64_t)elemCount : (uint64_t)(bandLimit - baseBinding));
    if (computedEnd > bandLimit) computedEnd = bandLimit;
    *spanStart = baseBinding;
    *spanEnd = (uint32_t)computedEnd;
    return 1;
}

static inline void nvmtl_sd_set_bit(uint64_t outWords[4], uint32_t bitIndex)
{
    outWords[bitIndex >> 6] |= 1ull << (bitIndex & 63u);
}

static inline uint32_t nvmtl_spirv_stex_hi_impl(const void *codeBytes, size_t byteCount)
{
    nvmtl_sd_map parsedMap;
    if (!nvmtl_sd_parse(codeBytes, byteCount, &parsedMap)) return 0u;
    uint32_t highSlot = 0u;
    for (uint32_t nodeIdx = 0u; nodeIdx < parsedMap.capacity; nodeIdx++) {
        const nvmtl_sd_node *entry = &parsedMap.nodes[nodeIdx];
        if (!entry->inUse || !entry->hasBinding) continue;
        if (entry->hasSet && entry->descSet == 2u) continue;
        const uint32_t bindingVal = entry->bindingNum;
        if (bindingVal < NVMTL_SD_STEX_BINDING_NUMBER || bindingVal >= NVMTL_SD_STEX_BINDING_NUMBER + NVMTL_SD_NSTEX) continue;
        int isKnown = 1;
        const uint32_t elemCount = nvmtl_sd_var_count(&parsedMap, entry, &isKnown);
        uint32_t spanStart = 0u;
        uint32_t spanEnd = 0u;
        if (!nvmtl_sd_band_span(bindingVal, isKnown ? elemCount : 0u, &spanStart, &spanEnd)) continue;
        if (spanEnd - NVMTL_SD_STEX_BINDING_NUMBER > highSlot) highSlot = spanEnd - NVMTL_SD_STEX_BINDING_NUMBER;
    }
    free(parsedMap.nodes);
    return highSlot;
}

static inline int nvmtl_spirv_bmask_x_impl(const void *codeBytes, size_t byteCount, uint64_t outWords[4], int skipFetch)
{
    memset(outWords, 0, 4u * sizeof *outWords);
    nvmtl_sd_map parsedMap;
    if (!nvmtl_sd_parse(codeBytes, byteCount, &parsedMap)) return 0;
    if (parsedMap.truncated || parsedMap.outOfMemory) {
        free(parsedMap.nodes);
        return 0;
    }
    int statusOk = 1;
    for (uint32_t nodeIdx = 0u; nodeIdx < parsedMap.capacity; nodeIdx++) {
        const nvmtl_sd_node *entry = &parsedMap.nodes[nodeIdx];
        if (!entry->inUse || !entry->hasBinding) continue;
        if (nvmtl_sd_excluded(entry, skipFetch)) continue;
        const uint32_t bindingVal = entry->bindingNum;
        if (bindingVal == NVMTL_SD_ADDRESS_BINDING_NUMBER) {
            nvmtl_sd_set_bit(outWords, NVMTL_SD_ADDRESS_BINDING);
            continue;
        }
        if (bindingVal == NVMTL_SD_GL_UNIFORM_BINDING) continue;
        if (bindingVal >= NVMTL_SD_STEX_BINDING_NUMBER && bindingVal < NVMTL_SD_STEX_BINDING_NUMBER + NVMTL_SD_NSTEX) continue;
        int isKnown = 1;
        const uint32_t elemCount = nvmtl_sd_var_count(&parsedMap, entry, &isKnown);
        uint32_t spanStart = 0u;
        uint32_t spanEnd = 0u;
        if (!nvmtl_sd_band_span(bindingVal, isKnown ? elemCount : 0u, &spanStart, &spanEnd)) {
            statusOk = 0;
            break;
        }
        for (uint32_t slotIdx = spanStart; slotIdx < spanEnd; slotIdx++) nvmtl_sd_set_bit(outWords, slotIdx);
    }
    free(parsedMap.nodes);
    return statusOk;
}

static inline int nvmtl_sd_texel_buffer_count(const nvmtl_sd_map *mapPtr, const nvmtl_sd_node *varNode, uint32_t *outCount)
{
    *outCount = 1u;
    if (!varNode || varNode->kind != NVMTL_SD_VARIABLE) return 0;
    const nvmtl_sd_node *typeNode = nvmtl_sd_lookup(mapPtr, varNode->primaryVal);
    if (!typeNode || typeNode->kind != NVMTL_SD_POINTER) return 0;
    typeNode = nvmtl_sd_lookup(mapPtr, typeNode->primaryVal);
    uint64_t totalCount = 1ull;
    int isKnown = 1;
    while (typeNode && (typeNode->kind == NVMTL_SD_ARRAY || typeNode->kind == NVMTL_SD_RUNTIME_ARRAY)) {
        if (typeNode->kind == NVMTL_SD_RUNTIME_ARRAY || !typeNode->resolvedFlag || !typeNode->secondaryVal) isKnown = 0;
        else totalCount *= typeNode->secondaryVal;
        if (totalCount > 0x100000ull) isKnown = 0;
        typeNode = nvmtl_sd_lookup(mapPtr, typeNode->primaryVal);
    }
    if (!typeNode || typeNode->kind != NVMTL_SD_IMAGE || typeNode->primaryVal != 5u) return 0;
    *outCount = isKnown ? (uint32_t)totalCount : 0u;
    return 1;
}

static inline void nvmtl_spirv_texel_mask_impl(const void *codeBytes, size_t byteCount, uint64_t outWords[4])
{
    memset(outWords, 0, 4u * sizeof *outWords);
    nvmtl_sd_map parsedMap;
    if (!nvmtl_sd_parse(codeBytes, byteCount, &parsedMap)) return;
    for (uint32_t nodeIdx = 0u; nodeIdx < parsedMap.capacity; nodeIdx++) {
        const nvmtl_sd_node *entry = &parsedMap.nodes[nodeIdx];
        if (!entry->inUse || !entry->hasBinding) continue;
        if (entry->hasSet && entry->descSet == 2u) continue;
        uint32_t elemCount = 0u;
        if (!nvmtl_sd_texel_buffer_count(&parsedMap, entry, &elemCount)) continue;
        const uint32_t bindingVal = entry->bindingNum;
        uint32_t spanStart = 0u;
        uint32_t spanEnd = 0u;
        if (!nvmtl_sd_band_span(bindingVal, elemCount, &spanStart, &spanEnd)) continue;
        if (bindingVal >= NVMTL_SD_NBUF && bindingVal < NVMTL_SD_NBUF + NVMTL_SD_NTEX) {
            for (uint32_t slotIdx = spanStart; slotIdx < spanEnd; slotIdx++) nvmtl_sd_set_bit(outWords, slotIdx - NVMTL_SD_NBUF);
        } else if (bindingVal >= NVMTL_SD_STEX_BINDING_NUMBER && bindingVal < NVMTL_SD_STEX_BINDING_NUMBER + NVMTL_SD_NSTEX) {
            for (uint32_t slotIdx = spanStart; slotIdx < spanEnd; slotIdx++) nvmtl_sd_set_bit(outWords, 128u + (slotIdx - NVMTL_SD_STEX_BINDING_NUMBER));
        }
    }
    free(parsedMap.nodes);
}

static inline void nvmtl_sd_bind_chg_set(uint64_t chgWords[NVMTL_SD_BIND_WORDS], uint32_t bindingIdx)
{
    if (bindingIdx >= NVMTL_SD_NBIND) return;
    chgWords[bindingIdx >> 6] |= 1ull << (bindingIdx & 63u);
}

static inline int nvmtl_sd_bind_only_buffers(const uint64_t chgWords[NVMTL_SD_BIND_WORDS])
{
    if (chgWords[0] >> 32) return 0;
    for (uint32_t wordIdx = 1u; wordIdx < NVMTL_SD_BIND_WORDS; wordIdx++) {
        if (chgWords[wordIdx]) return 0;
    }
    return 1;
}

static inline int nvmtl_sd_bind_stex_changed(const uint64_t chgWords[NVMTL_SD_BIND_WORDS])
{
    if (chgWords[3] & ~1ull) return 1;
    for (uint32_t wordIdx = 4u; wordIdx < NVMTL_SD_BIND_WORDS; wordIdx++) {
        if (chgWords[wordIdx]) return 1;
    }
    return 0;
}

static inline void nvmtl_sd_bind_copym(uint64_t copyMask[NVMTL_SD_BIND_WORDS], const uint64_t lastWords[4],
                                       uint32_t lastStexHi, const uint64_t chgWords[NVMTL_SD_BIND_WORDS])
{
    memset(copyMask, 0, NVMTL_SD_BIND_WORDS * sizeof *copyMask);
    for (uint32_t wordIdx = 0u; wordIdx < 4u; wordIdx++) copyMask[wordIdx] = lastWords[wordIdx];
    for (uint32_t stexIdx = 0u; stexIdx < NVMTL_SD_NSTEX; stexIdx++) {
        const uint32_t bindIdx = NVMTL_SD_STEX_BASE + stexIdx;
        if (stexIdx < lastStexHi) copyMask[bindIdx >> 6] |= 1ull << (bindIdx & 63u);
        else copyMask[bindIdx >> 6] &= ~(1ull << (bindIdx & 63u));
    }
    for (uint32_t wordIdx = 0u; wordIdx < NVMTL_SD_BIND_WORDS; wordIdx++) copyMask[wordIdx] &= ~chgWords[wordIdx];
}

#endif
