// Included after VTEncContext and vtenc_q_pop in videotoolboxenc.c.
#ifndef AVCODEC_VIDEOTOOLBOXTIMING_H
#define AVCODEC_VIDEOTOOLBOXTIMING_H

static inline void vtenc_init_reordering(VTEncContext* vtctx, CFBooleanRef allowed) {
    // A failed property query leaves the requested depth in effect.
    if (allowed) {
        vtctx->has_b_frames = CFBooleanGetValue(allowed) ? REORDER_DELAY : 0;
    }
    // Only a session that actually reorders needs a successor timestamp.
    vtctx->dts_delta = vtctx->has_b_frames ? -1 : 0;
}

static inline int vtenc_pop_ready_sample(VTEncContext* vtctx, bool flushing, CMSampleBufferRef* buf,
                                         ExtraSEI* sei) {
    if (!flushing && vtctx->dts_delta < 0) {
        *buf = NULL;
        return 0;
    }
    return vtenc_q_pop(vtctx, flushing, buf, sei);
}

#endif
