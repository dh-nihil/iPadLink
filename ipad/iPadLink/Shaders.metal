#include <metal_stdlib>
using namespace metal;

struct VertexOut {
    float4 position [[position]];
    float2 texCoord;
};

struct RenderUniforms {
    float2 scale;
    int fullRange;
    int pad;
};

vertex VertexOut vertexFullscreen(uint vertexId [[vertex_id]],
                                  constant RenderUniforms &u [[buffer(0)]]) {
    const float2 positions[4] = {
        float2(-1.0, -1.0),
        float2( 1.0, -1.0),
        float2(-1.0,  1.0),
        float2( 1.0,  1.0),
    };
    const float2 uvs[4] = {
        float2(0.0, 1.0),
        float2(1.0, 1.0),
        float2(0.0, 0.0),
        float2(1.0, 0.0),
    };

    VertexOut out;
    out.position = float4(positions[vertexId] * u.scale, 0.0, 1.0);
    out.texCoord = uvs[vertexId];
    return out;
}

fragment float4 fragmentNV12(VertexOut in [[stage_in]],
                             texture2d<float> yTex [[texture(0)]],
                             texture2d<float> uvTex [[texture(1)]],
                             constant RenderUniforms &u [[buffer(0)]]) {
    constexpr sampler s(mag_filter::linear, min_filter::linear, address::clamp_to_edge);
    float y = yTex.sample(s, in.texCoord).r;
    float2 uv = uvTex.sample(s, in.texCoord).rg - float2(0.5, 0.5);

    float3 rgb;
    if (u.fullRange != 0) {
        // BT.709 Full Range
        rgb.r = y + 1.5748 * uv.y;
        rgb.g = y - 0.1873 * uv.x - 0.4681 * uv.y;
        rgb.b = y + 1.8556 * uv.x;
    } else {
        // BT.709 Video Range
        float yf = 1.164383 * (y - 16.0 / 255.0);
        rgb.r = yf + 1.792741 * uv.y;
        rgb.g = yf - 0.213249 * uv.x - 0.532909 * uv.y;
        rgb.b = yf + 2.112402 * uv.x;
    }
    return float4(clamp(rgb, 0.0, 1.0), 1.0);
}
