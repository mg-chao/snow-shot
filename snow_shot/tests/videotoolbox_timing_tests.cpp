#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <utility>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/fifo.h>
}

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

// Stand in for Core Media without an Apple SDK or GPU. Samples carry only PTS.
constexpr int REORDER_DELAY = 2;
using CFBooleanRef = const bool*;
struct CMTime {
    std::int64_t value;
    int timescale;
};
constexpr CMTime kCMTimeInvalid{};
using CMSampleBufferRef = const CMTime*;
struct ExtraSEI {};
struct VTEncContext {
    int has_b_frames = REORDER_DELAY;
    std::int64_t dts_delta = 0;
    std::int64_t frame_ct_out = 0;
    AVFifo* dts_pts = nullptr;
    CMSampleBufferRef ready = nullptr;
};

bool CFBooleanGetValue(CFBooleanRef value) {
    return *value;
}

bool CMTIME_IS_INVALID(CMTime time) {
    return time.timescale == 0;
}

CMTime CMSampleBufferGetPresentationTimeStamp(CMSampleBufferRef sample) {
    return *sample;
}

[[maybe_unused]] CMTime CMSampleBufferGetDecodeTimeStamp(CMSampleBufferRef) {
    return kCMTimeInvalid;
}

int vtenc_q_pop(VTEncContext* context, bool, CMSampleBufferRef* sample, ExtraSEI*) {
    *sample = std::exchange(context->ready, nullptr);
    if (*sample) {
        ++context->frame_ct_out;
    }
    return 0;
}

#include "videotoolboxtiming.h"

void declinedReorderingReleasesReadySampleBeforeEof() {
    VTEncContext context;
    context.dts_delta = -1; // Waiting for a timestamp under the original request.
    const bool allowed = false;
    vtenc_init_reordering(&context, &allowed);
    require(context.has_b_frames == 0, "Session readback must override the requested B-frames");

    const CMTime pts{7, 30};
    context.ready = &pts;
    CMSampleBufferRef sample = nullptr;
    require(vtenc_pop_ready_sample(&context, false, &sample, nullptr) == 0 && sample == &pts,
            "A ready sample must be delivered before EOF when reordering is declined");
    AVCodecContext codec{};
    codec.priv_data = &context;
    codec.time_base = {1, 30};
    AVPacket packet{};
    require(vtenc_set_packet_timestamps(&codec, sample, &packet) == 0 && packet.pts == 7 &&
                packet.dts == 7,
            "Without reordering the sample's PTS must also be its DTS");
}

void reorderedShortClipWaitsUntilEof() {
    VTEncContext context;
    const bool allowed = true;
    vtenc_init_reordering(&context, &allowed);

    const CMTime pts{7, 30};
    context.ready = &pts;
    CMSampleBufferRef sample = nullptr;
    require(vtenc_pop_ready_sample(&context, false, &sample, nullptr) == 0 && !sample,
            "A reordering session must wait for its initial timestamp window");
    require(vtenc_pop_ready_sample(&context, true, &sample, nullptr) == 0 && sample == &pts,
            "EOF must release the sample even with an incomplete reorder window");
}

void reorderedSamplesWithoutNativeDtsUseSubmittedTimestamps() {
    VTEncContext context;
    const bool allowed = true;
    vtenc_init_reordering(&context, &allowed);
    AVCodecContext codec{};
    codec.priv_data = &context;
    codec.time_base = {1, 30};

    constexpr std::int64_t submitted[] = {0, 1, 10, 11};
    context.dts_delta = submitted[REORDER_DELAY] - submitted[0];
    context.dts_pts = av_fifo_alloc2(std::size(submitted), sizeof(submitted[0]), 0);
    require(context.dts_pts && av_fifo_write(context.dts_pts, submitted, std::size(submitted)) >= 0,
            "Could not queue the submitted timestamps");

    // The third picture is delivered before the second. Core Media uses a
    // different timescale from the encoder and supplies no decode timestamp.
    struct Expected {
        CMTime sample;
        std::int64_t pts;
        std::int64_t dts;
    };
    constexpr Expected packets[] = {
        {{0, 600}, 0, -10}, {{200, 600}, 10, -9}, {{20, 600}, 1, 0}, {{220, 600}, 11, 1}};
    for (const auto& expected : packets) {
        context.ready = &expected.sample;
        CMSampleBufferRef sample = nullptr;
        require(vtenc_pop_ready_sample(&context, false, &sample, nullptr) == 0 && sample,
                "A complete reorder window must release the sample");
        AVPacket packet{};
        require(vtenc_set_packet_timestamps(&codec, sample, &packet) == 0,
                "A missing native DTS must not reject a reordered sample");
        require(packet.pts == expected.pts && packet.dts == expected.dts,
                "Reordered packets must preserve PTS and follow the submitted decode timeline");
    }
    av_fifo_freep2(&context.dts_pts);
}

} // namespace

int main() {
    declinedReorderingReleasesReadySampleBeforeEof();
    reorderedShortClipWaitsUntilEof();
    reorderedSamplesWithoutNativeDtsUseSubmittedTimestamps();
}
