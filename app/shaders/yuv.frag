#version 440
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 fragColor;

layout(binding = 0) uniform sampler2D texY;
layout(binding = 1) uniform sampler2D texU;
layout(binding = 2) uniform sampler2D texV;

layout(std140, binding = 3) uniform ColorInfo
{
    vec2 rangeScale;   // y 通道 limited→full：x = 偏移，y = 缩放
    float isBt709;     // 1 = BT.709（HD），0 = BT.601（SD）
} ci;

void main()
{
    float y = texture(texY, v_uv).r;
    float u = texture(texU, v_uv).r - 0.5;
    float v = texture(texV, v_uv).r - 0.5;

    y = (y - ci.rangeScale.x) * ci.rangeScale.y; // limited → full

    vec3 rgb;
    if (ci.isBt709 > 0.5) {
        rgb.r = y + 1.5748 * v;
        rgb.g = y - 0.1873 * u - 0.4681 * v;
        rgb.b = y + 1.8556 * u;
    } else {
        rgb.r = y + 1.402 * v;
        rgb.g = y - 0.344136 * u - 0.714136 * v;
        rgb.b = y + 1.772 * u;
    }
    fragColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
