// Typed D3D views expose logical RGB for both RGBA and BGRA/BGRX textures.
Texture2D<float4> source : register(t0);

// The encoder signals limited-range BT.709. Convert the full-range, nonlinear
// desktop values directly, without applying another transfer function.
static const float3 weights = float3(0.2126, 0.7152, 0.0722);

// Match CPU padding before subsampling, including tiny HEVC canvases.
float3 readEdge(int2 p) {
    uint width, height;
    source.GetDimensions(width, height);
    return source.Load(int3(clamp(p, int2(0, 0), int2(width, height) - 1), 0)).rgb;
}

float luma(float4 position : SV_Position) : SV_Target {
    float3 rgb = readEdge(int2(position.xy));
    return (16.0 + 219.0 * dot(rgb, weights)) / 255.0;
}

// Progressive left-sited 4:2:0. The sample lies on an even column, halfway
// between two rows. A symmetric [1 2 1] filter preserves both phases of thin
// strokes without shifting their color half a pixel to the left on playback.
float3 columnPair(int2 p) {
    return readEdge(p) + readEdge(p + int2(0, 1));
}

float2 chroma(float4 position : SV_Position) : SV_Target {
    int2 p = int2(position.xy) * 2;
    float3 rgb = (columnPair(p - int2(1, 0)) + 2.0 * columnPair(p)
                + columnPair(p + int2(1, 0))) * 0.125;
    float y = dot(rgb, weights);
    return (128.0 + 112.0 * (rgb.br - y) / (1.0 - weights.br)) / 255.0;
}
