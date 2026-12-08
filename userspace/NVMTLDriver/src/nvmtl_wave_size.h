#ifndef NVMTL_WAVE_SIZE_H
#define NVMTL_WAVE_SIZE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    uint32_t want;
    uint32_t minSize;
    uint32_t maxSize;
    int control;
    int fullSubgroups;
} nvmtl_wave;

static inline int nvmtl_wave_supported(const nvmtl_wave *waveCfg, uint32_t targetSize)
{
    return waveCfg->control && waveCfg->minSize && targetSize >= waveCfg->minSize && targetSize <= waveCfg->maxSize;
}

static inline int nvmtl_wave_pin(const nvmtl_wave *waveCfg, const uint32_t localSize[3], int isLinearized, uint32_t *outSize, int *outFull)
{
    if (!waveCfg->want || !nvmtl_wave_supported(waveCfg, waveCfg->want)) return 0;
    const uint32_t localX = isLinearized ? localSize[0] * localSize[1] * localSize[2] : localSize[0];
    if (!localX) return 0;
    if (localX <= waveCfg->want) {
        *outSize = waveCfg->want;
        *outFull = 0;
        return 1;
    }
    if (waveCfg->fullSubgroups && (localX % waveCfg->want) == 0u) {
        *outSize = waveCfg->want;
        *outFull = 1;
        return 1;
    }
    return 0;
}

static inline uint32_t nvmtl_wave_parse(const char *envStr)
{
    if (!envStr) return 0u;
    if (!strcmp(envStr, "32")) return 32u;
    if (!strcmp(envStr, "64")) return 64u;
    return 0u;
}

static inline int nvmtl_radv_perftest_with_cswave32(const char *existingVal, char *outBuf, size_t outCap)
{
    char trimmed[256];
    if (!existingVal || !*existingVal) {
        trimmed[0] = 0;
    } else {
        const size_t existingLen = strlen(existingVal);
        if (existingLen >= sizeof trimmed) return 0;
        memcpy(trimmed, existingVal, existingLen + 1u);
        size_t endPos = existingLen;
        while (endPos && (trimmed[endPos - 1u] == ',' || trimmed[endPos - 1u] == ' ' || trimmed[endPos - 1u] == '\t')) endPos--;
        trimmed[endPos] = 0;
    }
    const size_t tokenLen = sizeof "cswave32" - 1u;
    for (const char *scanPtr = trimmed; *scanPtr;) {
        const char *commaPtr = strchr(scanPtr, ',');
        const size_t segLen = commaPtr ? (size_t)(commaPtr - scanPtr) : strlen(scanPtr);
        if (segLen == tokenLen && !memcmp(scanPtr, "cswave32", tokenLen)) {
            if (strlen(trimmed) + 1u > outCap) return 0;
            strcpy(outBuf, trimmed);
            return 1;
        }
        if (!commaPtr) break;
        scanPtr = commaPtr + 1u;
    }
    const size_t needLen = strlen(trimmed) + (trimmed[0] ? 1u : 0u) + tokenLen + 1u;
    if (needLen > outCap) return 0;
    if (trimmed[0]) {
        strcpy(outBuf, trimmed);
        strcat(outBuf, ",");
    } else {
        outBuf[0] = 0;
    }
    strcat(outBuf, "cswave32");
    return 1;
}

static inline int nvmtl_nn_allow_process(const char *allowEnv, const char *probeEnv, const char *waveEnv,
                                         const char *progName, int isAmd, int *outRefusedNoW32)
{
    if (outRefusedNoW32) *outRefusedNoW32 = 0;
    int requested = 0;
    if (allowEnv && !strcmp(allowEnv, "1")) requested = 1;
    if (!requested && allowEnv) {
        char listBuf[256];
        if (strlen(allowEnv) < sizeof listBuf) {
            strcpy(listBuf, allowEnv);
            for (char *tokPtr = strtok(listBuf, ","); tokPtr && !requested; tokPtr = strtok(NULL, ",")) {
                while (*tokPtr == ' ' || *tokPtr == '\t') tokPtr++;
                char *tokEnd = tokPtr + strlen(tokPtr);
                while (tokEnd > tokPtr && (tokEnd[-1] == ' ' || tokEnd[-1] == '\t')) tokEnd--;
                *tokEnd = 0;
                if (progName && !strcmp(tokPtr, progName)) requested = 1;
            }
        }
    }
    if (!requested && probeEnv && probeEnv[0] == '1' && progName && !strcmp(progName, "nnprobe")) requested = 1;
    if (!requested) return 0;
    if (isAmd && nvmtl_wave_parse(waveEnv) != 32u) {
        if (outRefusedNoW32) *outRefusedNoW32 = 1;
        return 0;
    }
    return 1;
}

#endif
