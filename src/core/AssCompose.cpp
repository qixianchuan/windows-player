// AssCompose.cpp — R25：ASS 时间码与位图合成的纯实现（不依赖 libass）
#include "AssCompose.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace core {

std::string assTimecode(double seconds)
{
    // NaN / 负数一律当 0：ASS 的事件时间是有符号的，但负时间在 ASS 里无意义
    if (!(seconds > 0.0))
        seconds = 0.0;
    // 关键：先换算成"百分秒整数"再拆分，不能直接对小数部分截断。
    // 12.34 的 double 表示是 12.3399999999999999，截断成 .33 会让整行字幕早 10ms 出现；
    // 上下界用 llround 保证 12.34 -> 1234、12.35 -> 1235
    const long long cs = (long long)std::llround(seconds * 100.0);
    const long long h = cs / 360000;
    const long long m = (cs / 6000) % 60;
    const long long s = (cs / 100) % 60;
    const long long c = cs % 100;
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld.%02lld", h, m, s, c);
    return std::string(buf);
}

void blendBlock(uint8_t* dst, int dw, int dh, const AssImageBlock& blk, int dstYOffset)
{
    if (!dst || !blk.mask || blk.w <= 0 || blk.h <= 0)
        return;
    // stride 必须 >= w：逐行步进用的是 stride，若小于 w 就会跨行读到相邻行的数据。
    // libass 保证 stride >= w，这里挡的是调用方拼错几何的情况（宁可整块不画，
    // 也不要把错位的覆盖度画到画面上）。
    if (blk.stride < blk.w)
        return;
    const AssColor col = unpackAssColor(blk.rgba); // 0xRRGGBBAA，libass 原样给出
    const uint32_t realA = 255u - col.a;           // ASS 反向 alpha：0=不透明
    if (realA == 0)
        return;
    const uint32_t sr = col.r, sg = col.g, sb = col.b;
    // 最大读取下标 = (h-1)*stride + (w-1)，正好落在 libass 的保证分配
    // (stride*(h-1)+w) 之内，所以逐像素循环天然不会越界
    for (int dy = 0; dy < blk.h; ++dy) {
        const int ty = blk.y + dstYOffset + dy;
        if (ty < 0 || ty >= dh)
            continue;
        const int rowOff = dy * blk.stride;
        for (int dx = 0; dx < blk.w; ++dx) {
            const int tx = blk.x + dx;
            if (tx < 0 || tx >= dw)
                continue;
            const uint32_t cov = blk.mask[rowOff + dx];
            if (cov == 0)
                continue;
            const uint32_t sa = (cov * realA) / 255u;
            if (sa == 0)
                continue;
            uint8_t* p = dst + (size_t)(ty * dw + tx) * 4u;
            const uint32_t da = p[3];
            const uint32_t inv = 255u - sa;
            const uint32_t outA = sa + da * inv / 255u;
            if (outA == 0)
                continue;
            // 预乘 alpha 的 src-over：outC = srcC*sa + dstC*(1-sa)
            // （dstC 已是预乘值，所以这里是直接加权，不需要除以 outA）
            auto mix = [&](uint32_t sc, uint32_t dc) -> uint8_t {
                const uint32_t sp = sc * sa / 255u;
                return (uint8_t)std::min(255u, sp + dc * inv / 255u);
            };
            const uint32_t r0 = p[0], g0 = p[1], b0 = p[2];
            p[0] = mix(sr, r0);
            p[1] = mix(sg, g0);
            p[2] = mix(sb, b0);
            p[3] = (uint8_t)outA;
        }
    }
}

int composeBlocks(uint8_t* dst, int dw, int dh,
                  const std::vector<AssImageBlock>& blocks, int dstYOffset)
{
    if (!dst || dw <= 0 || dh <= 0)
        return 0;
    // libass 的链表顺序就是绘制顺序（底 -> 顶），逐个 src-over 即可得到正确结果
    int n = 0;
    for (const auto& b : blocks) {
        blendBlock(dst, dw, dh, b, dstYOffset);
        ++n;
    }
    return n;
}

} // namespace core
