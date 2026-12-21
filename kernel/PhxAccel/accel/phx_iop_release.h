// Display surface release pacing for copied frames returned to WindowServer (debug.nvaccel_iop_release).
// Legacy (overlap pipeline 3): a transaction completes on the first VBL tick after it was performed, whether or not its
// own SDMA copy has run; the surface performed before it is released then. With the hardware LUT (debug.phxagdc_lut)
// WindowServer composites straight into the two display surfaces the pipe sees, so its next frame waits for that
// release: tick-late release previously cost 2-4 refreshes per frame (~40 fps in Mission Control).
// Release mode: a transaction completes as soon as its own copy has finished reading the surface (so the surface before
// it, already read, goes back at once), at most once per VBL interval. A surface is never handed back before the copy
// that reads it has finished: the copy of transaction N finishes before N completes, and the surface of N is released
// only when N+1 completes. Early variant (debug.nvaccel_iop_rel_early=1): N completes once every copy submitted before
// its own has finished (generation N-1, copies run in submission order), which is all the surface released by N's
// completion needs; N's own copy is then waited for by N+1. Pure integer code shared by the kext and the tests.
#ifndef PHX_IOP_RELEASE_H
#define PHX_IOP_RELEASE_H

#include <stdint.h>

enum {
    PHX_REL_WAIT_COPY = 0,   // its copy has not finished reading the surface
    PHX_REL_WAIT_VBL  = 1,   // a transaction already completed in this VBL interval
    PHX_REL_DONE      = 2,
    PHX_REL_DONE_LATE = 3,   // no VBL tick for two refreshes since the last completion: complete regardless
};

struct PhxRelIn {
    uint64_t myGen;       // generation of this transaction's copy (or of the copy it was folded into)
    uint64_t finishGen;   // generation of the newest copy that has finished
    uint64_t seqNow;      // VBL tick count now
    uint64_t lastSeq;     // VBL tick count at the last release-mode completion on this head
    uint64_t nowAbs, lastAbs, frameAbs;
    int pace;             // debug.nvaccel_iop_rel_pace
    int vsync;            // debug.nvaccel_iop_vsync
};

static inline int phxRelWanted(int mode, int lutActive)
{
    if (mode <= 0) return 0;
    if (mode >= 2) return 1;
    return lutActive ? 1 : 0;
}

// The copy generation a release-mode transaction waits for. gen: its copy's generation; fresh: gen was allocated for
// this transaction (0 when the frame was dropped while an older copy was busy and gen names that copy).
static inline uint64_t phxRelNeedGen(uint64_t gen, int fresh, int early)
{
    if (early && fresh && gen > 0) return gen - 1;
    return gen;
}

static inline int phxRelDecide(const struct PhxRelIn *in)
{
    if (in->finishGen < in->myGen) return PHX_REL_WAIT_COPY;
    if (!in->pace || !in->vsync || !in->frameAbs || !in->seqNow || !in->lastAbs) return PHX_REL_DONE;
    if (in->seqNow != in->lastSeq) return PHX_REL_DONE;
    if (in->nowAbs >= in->lastAbs && in->nowAbs - in->lastAbs > 2u * in->frameAbs) return PHX_REL_DONE_LATE;
    return PHX_REL_WAIT_VBL;
}

#endif
