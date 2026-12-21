#ifndef PHXAGDC_LUT_H
#define PHXAGDC_LUT_H

#include <stdint.h>

#define PHXAGDC_LUT_MASK_CSC           0x1u
#define PHXAGDC_LUT_MASK_GAMMA         0x2u
#define PHXAGDC_LUT_MASK_LINEARIZATION 0x4u
#define PHXAGDC_LUT_MASK_ALL           0x7u

#define PHXAGDC_DIRTY_PLANE0_GAMMA     (1ull << 2)
#define PHXAGDC_DIRTY_PLANE1_GAMMA     (1ull << 3)
#define PHXAGDC_DIRTY_PRE_GAMMA        (1ull << 5)
#define PHXAGDC_DIRTY_COLOR_MATRIX     (1ull << 6)
#define PHXAGDC_DIRTY_POST_GAMMA       (1ull << 7)
#define PHXAGDC_DIRTY_PRE_CSC_LIN_VID  (1ull << 9)
#define PHXAGDC_DIRTY_POST_CSC_GAM_VID (1ull << 10)
#define PHXAGDC_DIRTY_COLOR_ALL        (PHXAGDC_DIRTY_PLANE0_GAMMA | PHXAGDC_DIRTY_PLANE1_GAMMA | \
                                        PHXAGDC_DIRTY_PRE_GAMMA | PHXAGDC_DIRTY_COLOR_MATRIX | \
                                        PHXAGDC_DIRTY_POST_GAMMA | PHXAGDC_DIRTY_PRE_CSC_LIN_VID | \
                                        PHXAGDC_DIRTY_POST_CSC_GAM_VID)

struct PhxGammaSummary {
    uint32_t valid;
    uint32_t entryCount;
    uint32_t minBits;
    uint32_t maxBits;
    int32_t  minQ16;
    int32_t  maxQ16;
    uint32_t isIdentity;
    int32_t  maxDiffQ16;
    uint32_t fnvHash;
    int32_t  sampleRedQ16[5];
    int32_t  sampleGreenQ16[5];
    int32_t  sampleBlueQ16[5];
};

struct PhxVidSummary {
    uint32_t valid;
    uint32_t planeIndex;
    uint64_t vidType;
    uint64_t vidFormat;
    uint64_t configId;
    uint64_t dataBytes;
    uint32_t minBits;
    uint32_t maxBits;
    int32_t  minQ16;
    int32_t  maxQ16;
    uint32_t fnvHash;
    uint32_t firstWords[4];
};

struct PhxMatrixSummary {
    uint32_t valid;
    uint32_t isIdentity;
    int32_t  cellsQ16[12];
    uint32_t rawWords[12];
    uint64_t argsWords[3];
};

struct PhxAgdcTxnColorSnapshot {
    uint32_t headIndex;
    uint32_t txnId;
    uint32_t txnOptions;
    uint32_t hasSurface;
    uint64_t dirtyBits;
    struct PhxGammaSummary postGamma;
    struct PhxGammaSummary preGamma;
    struct PhxGammaSummary planeGamma;
    struct PhxMatrixSummary matrix;
    struct PhxVidSummary postGammaVid;
    struct PhxVidSummary preLinVid;
};

int phxAgdcLutTraceEnabled(void);
int phxAgdcLutActive(void);
void phxAgdcRecordTxnTotals(uint32_t headIndex, uint64_t dirtyBits, uint32_t hasSurface);
void phxAgdcRecordColorSnapshot(const struct PhxAgdcTxnColorSnapshot *snapPtr);

#endif
