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

// This header is compiled as C by FFmpeg and as C++ by the offscreen tests.
#ifdef __cplusplus
#define VTENC_CAST(type, value) static_cast<type>(value)
#else
#define VTENC_CAST(type, value) ((type)(value))
#endif

static inline int vtenc_set_packet_timestamps(AVCodecContext* avctx, CMSampleBufferRef sample,
                                              AVPacket* pkt) {
    VTEncContext* vtctx = VTENC_CAST(VTEncContext*, avctx->priv_data);
    const CMTime pts = CMSampleBufferGetPresentationTimeStamp(sample);
    if (CMTIME_IS_INVALID(pts)) {
        av_log(avctx, AV_LOG_ERROR, "PTS is invalid.\n");
        return AVERROR_EXTERNAL;
    }

    pkt->pts = av_rescale_q(pts.value, av_make_q(1, pts.timescale), avctx->time_base);
    if (!vtctx->dts_pts) {
        pkt->dts = pkt->pts;
        return 0;
    }

    // VideoToolbox may omit DTS. Delay the submitted timeline by frames so
    // sparse holds cannot make DTS exceed PTS. Only extrapolate the prefix
    // when the clip is long enough to establish the full reorder window.
    int status;
    if (vtctx->dts_delta >= 0 && vtctx->frame_ct_out <= vtctx->has_b_frames) {
        const size_t offset = VTENC_CAST(size_t, vtctx->frame_ct_out - 1);
        status = av_fifo_peek(vtctx->dts_pts, &pkt->dts, 1, offset);
        if (status >= 0) {
            pkt->dts -= vtctx->dts_delta;
        }
    } else {
        status = av_fifo_read(vtctx->dts_pts, &pkt->dts, 1);
    }
    return status < 0 ? status : 0;
}

#undef VTENC_CAST

#endif
