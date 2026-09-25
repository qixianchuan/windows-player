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
    float hdrMode;     // R28：0=SDR，1=PQ(HDR10)，2=HLG
    float maxLum;      // HDR 源参考亮度（nits），PQ 解码用
    vec4 adjust;       // R29：x=亮度(-1~1 加减) y=对比度(0~2, 1=原样) z=饱和度(0~2, 1=原样) w=色温(-1~1, >0 偏暖)
} ci;

// R28：PQ（SMPTE ST 2084）EOTF 逆变换——HDR10 传递函数，归一化到绝对亮度/10000
vec3 pqToLinear(vec3 c)
{
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;
    vec3 p = pow(max(c, 0.0), vec3(1.0 / m2));
    vec3 d = max(c1 - p, 1e-6);
    vec3 num = max(p - c1, 0.0) * c2; // p < c1 时为 0（黑）
    return pow(num / (c3 * d), vec3(1.0 / m1));
}

// R28：HLG（ARIB STD-B67）OOTF——先逆 OETF，再按场景光近似 OOTF（γ=1.2 常规值）
vec3 hlgToLinear(vec3 x)
{
    const float a = 0.17883277;
    const float b = 0.28466892;
    const float g = 0.55991073;
    vec3 lo = g * g * max(x, vec3(0.0)) + b * g;
    vec3 hi = (exp((x - b) / a) + vec3(-1.0)) * a * a / 12.0;
    vec3 lin = mix(lo, hi, step(vec3(0.5), x));
    return pow(lin, vec3(1.2)); // 近似 OOTF（参考显示器 γ）
}

// BT.2020 → BT.709（HDR 源的色域多为 2020）
vec3 bt2020To709(vec3 rgb)
{
    return mat3(
        1.6605, -0.1246, -0.0182,
       -0.5876,  1.1329, -0.1006,
       -0.0728, -0.0083,  1.1187) * rgb;
}

// 简单 Reinhard 变体压缩到 SDR（0~1），保肤色亮度层次
vec3 tonemapSDR(vec3 lin)
{
    // R54：白点用流侧真实元数据（MaxCLL/mastering，nits），未知时按 1000 兜底
    // （流媒体 HDR10 常见母版白点）；R28 的固定 ×2（≈200nit 目标）对高亮场景
    // 高光压缩过猛、对暗场景又提不动，真白点让映射随内容自适应
    float srcPeak = ci.maxLum > 0.0 ? ci.maxLum : 1000.0;
    // R81：HDR 亮度=曝光——tonemap 前缩放线性光（±1 档），高光经 Reinhard 缓滚
    // 不被裁平；SDR 路径维持汇合后的加法（见 main 里的分派）
    lin *= pow(2.0, ci.adjust.x);
    lin *= srcPeak / 100.0; // 压到 SDR 参考白 ~100nit
    return lin / (1.0 + lin); // Reinhard
}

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

    // R28：HDR 传递函数 → 线性光 → 色域收敛 → 压缩回 SDR
    if (ci.hdrMode > 0.5) {
        vec3 lin;
        if (ci.hdrMode > 1.5) {
            lin = hlgToLinear(rgb);          // HLG：OETF 逆 + OOTF 近似
        } else {
            lin = pqToLinear(rgb);           // PQ：直接到绝对亮度（/10000 nits）
        }
        rgb = bt2020To709(lin);              // 色域 2020 → 709
        rgb = tonemapSDR(rgb);               // 亮度压缩进 SDR
    }

    // R29：亮度/对比度/饱和度/色温（SDR 与 HDR 汇合后的最终 RGB 上做，实时生效）。
    // R81：亮度分双语义——SDR 走加法；HDR 的亮度已在 tonemap 前作曝光（tonemap 后
    // 再加法会把已压到 1.0 的高光直接裁平），此处对 HDR 跳过亮度项
    rgb = (rgb - 0.5) * ci.adjust.y + 0.5
        + (ci.hdrMode > 0.5 ? 0.0 : ci.adjust.x);              // 对比度 + 亮度（HDR 亮度=曝光）
    rgb = clamp(rgb, 0.0, 1.0);
    float gray = dot(rgb, vec3(0.299, 0.587, 0.114));
    rgb = clamp(mix(vec3(gray), rgb, ci.adjust.z), 0.0, 1.0); // 饱和度
    // 色温：>0 偏暖（升 R 压 B），<0 偏冷；幅度温和避免破色
    rgb *= vec3(1.0 + 0.10 * ci.adjust.w, 1.0, 1.0 - 0.10 * ci.adjust.w);
    rgb = clamp(rgb, 0.0, 1.0);

    fragColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
