#include <metal_stdlib>
using namespace metal;

// One thread per chroma sample. Input is nonlinear, full-range, opaque BGRA8Unorm.
// Use the limited-range BT.709 matrix without a second transfer function.
// Match recording_color.hlsl: left-sited chroma averages two rows and
// weights columns [1 2 1] about the even column, replicating the left edge.
kernel void to_nv12(texture2d<float, access::read> src [[texture(0)]],
                    texture2d<float, access::write> y [[texture(1)]],
                    texture2d<float, access::write> uv [[texture(2)]],
                    uint2 q [[thread_position_in_grid]]) {
    if (q.x >= uv.get_width() || q.y >= uv.get_height()) return;
    const float3 w = float3(0.2126f, 0.7152f, 0.0722f);
    const uint2 p = q * 2u;
    const uint2 last = uint2(src.get_width(), src.get_height()) - 1u;
    float3 sum = float3(0);
    for (uint row = 0; row < 2; ++row) {
        const uint2 a = p + uint2(0, row);
        const uint2 b = a + uint2(1, 0);
        const float3 left = src.read(min(uint2(a.x == 0 ? 0 : a.x - 1, a.y), last)).rgb;
        const float3 center = src.read(min(a, last)).rgb;
        const float3 right = src.read(min(b, last)).rgb;
        y.write(float4((16.f + 219.f * dot(w, center)) / 255.f), a);
        y.write(float4((16.f + 219.f * dot(w, right)) / 255.f), b);
        sum += left + 2.f * center + right;
    }
    const float3 rgb = sum * 0.125f;
    const float2 cbcr = (128.f + 112.f * (rgb.br - dot(w, rgb)) / (1.f - w.br)) / 255.f;
    uv.write(float4(cbcr, 0, 1), q);
}
