// The desktop is opaque. Webcam and sparse effects are premultiplied RGBA.
// Cursor colors are straight alpha or Windows AND/XOR data.
Texture2D<float4> desktop : register(t0);
Texture2D<float4> webcam : register(t1);
Texture2D<float4> mouse : register(t2);
Texture2D<float4> cursorImage : register(t3);
Texture2D<float4> keyboard : register(t4);

cbuffer Parameters : register(b0) {
    int2 contentStart;
    int2 contentEnd;
    int2 cursorOrigin;
    int2 cursorSize;
    int2 shapeSize;
    uint masked;
    uint highlightRadius;
    int2 highlightCenter;
    int2 webcamOrigin;
    uint4 highlightColor;
    uint webcamSide;
    uint hasMouse;
    uint hasKeyboard;
    uint reserved;
};

uint4 bytes(float4 pixel) {
    return (uint4)round(saturate(pixel) * 255.0);
}

// Keep byte rounding between layers, especially before a bitwise cursor operation.
uint3 over(uint3 background, float4 layer) {
    uint4 fg = bytes(layer);
    return min(255u, fg.rgb + (background * (255u - fg.a) + 127u) / 255u);
}

uint3 highlight(uint3 background, int2 offset) {
    int radius = int(highlightRadius);
    if (all(offset >= -radius) && all(offset < radius)) {
        float coverage = saturate(radius + 0.5 - length(float2(offset) + 0.5));
        uint alpha = (uint)round(highlightColor.a * coverage);
        uint3 factor = 255u * (255u - alpha) + alpha * highlightColor.rgb;
        return (background * factor + 32512u) / 65025u;
    }
    return background;
}

uint3 cursor(uint3 background, int2 offset) {
    if (all(offset >= 0) && all(offset < cursorSize)) {
        int2 source = offset * shapeSize / cursorSize;
        uint4 pixel = bytes(cursorImage.Load(int3(source, 0)));
        // Masked-color alpha is the AND mask, including exact #7f -> #80 inversion.
        if (masked != 0 && (pixel.a == 0 || pixel.a == 255)) {
            return (background & pixel.aaa) ^ pixel.rgb;
        }
        return (pixel.rgb * pixel.a + background * (255u - pixel.a) + 127u) / 255u;
    }
    return background;
}

float4 pixel(float4 screen : SV_Position) : SV_Target {
    int2 p = int2(screen.xy);
    uint3 rgb = bytes(desktop.Load(int3(p, 0))).rgb;
    int2 local = p - webcamOrigin;
    if (webcamSide != 0 && all(local >= 0) && all(local < int(webcamSide))) {
        rgb = over(rgb, webcam.Load(int3(local, 0)));
    }
    if (all(p >= contentStart) && all(p < contentEnd)) {
        if (highlightRadius != 0) {
            rgb = highlight(rgb, p - highlightCenter);
        }
        if (hasMouse != 0) {
            rgb = over(rgb, mouse.Load(int3(p, 0)));
        }
        if (cursorSize.x != 0) {
            rgb = cursor(rgb, p - cursorOrigin);
        }
    }
    if (hasKeyboard != 0) {
        rgb = over(rgb, keyboard.Load(int3(p, 0)));
    }
    return float4(rgb / 255.0, 1.0);
}
