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

// R8：PQ（SMPTE ST 2084）EOTF 逆变换。输出 1.0 = 10000 nits（标准归一化）。
//
// 修正记录（REVIEW-R8 P0-1）：旧实现把分母写成 c3*(c1-p) 且夹了下界 1e-6。
// p > c1 时（几乎全部可见亮度，p=c1 只对应约 0.1 nits）分母趋近 0，
// pow(x, 1/m1) 的指数约 6.28 把结果放大到 1e32 量级 → Reinhard 恒返回 1.0
// → 每个非零像素都是纯白（实测 Y=16 的黑场也渲染成 R255 G255 B255）。
// 正确形式：E = ((max(p-c1,0)) / (c2 - c3*p))^(1/m1)
vec3 pqToLinear(vec3 c)
{
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;
    vec3 p = pow(max(c, 0.0), vec3(1.0 / m2));
    vec3 num = max(p - c1, 0.0);            // p < c1 → 0（黑）
    vec3 den = max(c2 - c3 * p, 1e-6);      // 恒正：p<=1 时 c2-c3*1 = 0.164
    return pow(num / den, vec3(1.0 / m1));
}

// R8：HLG（ARIB STD-B67 / BT.2100）逆 OETF + OOTF。输出 1.0 = 名义峰值 1000 nits。
//
// 修正记录（REVIEW-R8 P0-2）：旧实现两段全错——
//   低段写成 g*g*x + b*g（一次函数），而标准是 x²/3（二次）；
//   高段写成 (exp((x-b)/a) - 1)*a²/12，标准是 (exp((x-c)/a) + b)/12。
// 后果：黑电平被抬到中灰（实测全黑片渲染成 R135 G134 B134），整体发灰。
vec3 hlgToLinear(vec3 x)
{
    const float a = 0.17883277;
    const float b = 0.28466892;
    const float c = 0.55991073;
    vec3 xc = max(x, vec3(0.0));
    // 逆 OETF：E = x<=0.5 ? x²/3 : (exp((x-c)/a) + b)/12
    vec3 lo = (xc * xc) / 3.0;
    vec3 hi = (exp((xc - vec3(c)) / vec3(a)) + vec3(b)) / 12.0;
    vec3 E = mix(lo, hi, step(vec3(0.5), xc));
    // OOTF（场景光 → 显示光），参考显示器 γ=1.2
    return pow(max(E, vec3(0.0)), vec3(1.2));
}

// BT.2020 → BT.709（HDR 源的色域多为 2020）
vec3 bt2020To709(vec3 rgb)
{
    return mat3(
        1.6605, -0.1246, -0.0182,
       -0.5876,  1.1329, -0.1006,
       -0.0728, -0.0083,  1.1187) * rgb;
}

// 简单 Reinhard 变体压缩到 SDR（0~1），保肤色亮度层次。
// 入参约定：lin 已归一化到"1.0 = 源峰值亮度 srcPeak"（见 main 里的换算）
vec3 tonemapSDR(vec3 lin, float srcPeak)
{
    // R54：白点用流侧真实元数据（MaxCLL/mastering，nits），未知时按 1000 兜底
    // R81：HDR 亮度=曝光——tonemap 前缩放线性光（±1 档），高光经 Reinhard 缓滚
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
        const float srcPeak = ci.maxLum > 0.0 ? ci.maxLum : 1000.0;
        vec3 lin;
        if (ci.hdrMode > 1.5) {
            // HLG：OOTF 后 1.0 = 1000 nits → 归一化到 1.0 = srcPeak
            lin = hlgToLinear(rgb) * (1000.0 / srcPeak);
        } else {
            // PQ：EOTF 后 1.0 = 10000 nits → 归一化到 1.0 = srcPeak
            lin = pqToLinear(rgb) * (10000.0 / srcPeak);
        }
        rgb = bt2020To709(lin);              // 色域 2020 → 709
        rgb = tonemapSDR(rgb, srcPeak);      // 亮度压缩进 SDR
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
