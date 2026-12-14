#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <utility>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

// Supply a session property and one completed sample without an Apple SDK or GPU.
constexpr int REORDER_DELAY = 2;
using CFBooleanRef = const bool*;
using CMSampleBufferRef = const std::int64_t*;
struct ExtraSEI {};
struct VTEncContext {
    int has_b_frames = REORDER_DELAY;
    std::int64_t dts_delta = 0;
    CMSampleBufferRef ready = nullptr;
};

bool CFBooleanGetValue(CFBooleanRef value) {
    return *value;
}

int vtenc_q_pop(VTEncContext* context, bool, CMSampleBufferRef* sample, ExtraSEI*) {
    *sample = std::exchange(context->ready, nullptr);
    return 0;
}

#include "videotoolboxtiming.h"

void declinedReorderingReleasesReadySampleBeforeEof() {
    VTEncContext context;
    context.dts_delta = -1; // Waiting for a timestamp under the original request.
    const bool allowed = false;
    vtenc_init_reordering(&context, &allowed);
    require(context.has_b_frames == 0, "Session readback must override the requested B-frames");

    const std::int64_t pts = 7;
    context.ready = &pts;
    CMSampleBufferRef sample = nullptr;
    require(vtenc_pop_ready_sample(&context, false, &sample, nullptr) == 0 && sample == &pts,
            "A ready sample must be delivered before EOF when reordering is declined");
}

void reorderedShortClipWaitsUntilEof() {
    VTEncContext context;
    const bool allowed = true;
    vtenc_init_reordering(&context, &allowed);

    const std::int64_t pts = 7;
    context.ready = &pts;
    CMSampleBufferRef sample = nullptr;
    require(vtenc_pop_ready_sample(&context, false, &sample, nullptr) == 0 && !sample,
            "A reordering session must wait for its initial timestamp window");
    require(vtenc_pop_ready_sample(&context, true, &sample, nullptr) == 0 && sample == &pts,
            "EOF must release the sample even with an incomplete reorder window");
}

} // namespace

int main() {
    declinedReorderingReleasesReadySampleBeforeEof();
    reorderedShortClipWaitsUntilEof();
}
