// Typed D3D views expose logical RGB for both RGBA and BGRA/BGRX textures.
Texture2D<float4> source : register(t0);

// The encoder signals limited-range BT.709. Convert the full-range, nonlinear
// desktop values directly, without applying another transfer function.
static const float3 weights = float3(0.2126, 0.7152, 0.0722);

float luma(float4 position : SV_Position) : SV_Target {
    float3 rgb = source.Load(int3(position.xy, 0)).rgb;
    return (16.0 + 219.0 * dot(rgb, weights)) / 255.0;
}

// Progressive left-sited 4:2:0. The sample lies on an even column, halfway
// between two rows. A symmetric [1 2 1] filter preserves both phases of thin
// strokes without shifting their color half a pixel to the left on playback.
float3 columnPair(int2 p) {
    return source.Load(int3(p, 0)).rgb + source.Load(int3(p + int2(0, 1), 0)).rgb;
}

float2 chroma(float4 position : SV_Position) : SV_Target {
    int2 p = int2(position.xy) * 2;
    // Replicate the first column. The last tap always lies inside the even width.
    int2 left = int2(max(p.x - 1, 0), p.y);
    float3 rgb = (columnPair(left) + 2.0 * columnPair(p)
                + columnPair(p + int2(1, 0))) * 0.125;
    float y = dot(rgb, weights);
    return (128.0 + 112.0 * (rgb.br - y) / (1.0 - weights.br)) / 255.0;
}
