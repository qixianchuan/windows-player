// AssCompose.h — R25：ASS 位图合成与时间码的纯逻辑（不依赖 libass，便于单测与变异验证）
//
// 为什么单独成文件：libass 的 ASS_Image 只在有 DLL 的环境下才能跑，而"时间码格式化"
// 与"alpha-mask 按色混合"这两件事是纯算术，抽出来才能做到零依赖单测 + 变异验证。
//
// 字段语义来自对 libass 0.17.5 的实测（third_party/libass/include/ass.h 的注释
// 只写了 "Bitmap color and alpha, RGBA"，藏了两个坑，实测记录如下）：
//
//   1) ASS_Image::color 的实际布局是 0xRRGGBBAA（不是 0xAABBGGRR 也不是 0xRRGGBBAA 之外的形态）
//      实测：ASS 样式 PrimaryColour=&H00A1B2C3（AA=00 BB=A1 GG=B2 RR=C3）
//            render 后 color == 0xC3B2A100，即 R=(c>>24) G=(c>>16) B=(c>>8) A=c&0xFF
//   2) alpha 沿用 ASS 的反向语义：0x00 = 完全不透明，0xFF = 完全透明
//      实测：&H00... -> A=0x00（不透明）; &H80... -> A=0x80（半透明）
//      所以"真实不透明度" = 255 - A
//   3) bitmap 是每像素 1 字节的**覆盖度**（0..255），不是 RGBA 像素
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace core {

// 一块 libass 位图（对应一个 ASS_Image 节点）的几何 + 颜色 + 覆盖度指针。
// mask 指向的长度应满足 libass 的分配保证：stride*(h-1) + w
// （注意：最后一行可能没有 padding 到 stride，按 stride*h 读会越界）
struct AssImageBlock
{
    int x = 0, y = 0;      // 在视频帧内的左上角
    int w = 0, h = 0;
    int stride = 0;
    uint32_t rgba = 0;     // 已是 0xRRGGBBAA
    const uint8_t* mask = nullptr;
    // 该块的 mask 实际可读字节数，等于 stride*(h-1)+w；调用方负责按此长度准备
    int maskBytes() const { return h > 0 ? stride * (h - 1) + w : 0; }
};

// 秒 -> ASS 时间码 "H:MM:SS.cc"（百分秒，四舍五入）。
// 必须四舍五入：截断会把 12.34s（浮点表示为 12.339999...）算成 .33，字幕整体偏移 10ms。
std::string assTimecode(double seconds);

// libass 的 ASS_Image::color 布局是 0xRRGGBBAA：R 在**最高**字节、A 在最低字节。
// 注意它与 ASS 文本里的 &HAABBGGRR 顺序**相反**（后者 RR 在最低字节）。
// 实测锚点：ASS 样式 PrimaryColour=&H00A1B2C3 渲染出的 color == 0xC3B2A100。
//
// 推论（踩过的坑）：**从 libass 拿到的 color 可以直接当 0xRRGGBBAA 用，不需要任何字节重排**。
// 早期实现在 AssRenderer 里多做了一次"ASS 整数 -> RGBA"的转置，等价于把颜色再旋 8 位，
// 结果红字(R=0xFF000000)被解成 (0,0,0,255) 显示为**黑色**、绿字(0x00FF0000)被解成
// (0,0,255) 显示为**蓝色** —— 不报错、不崩，只是所有颜色都错，靠肉眼比对截图才发现的。
struct AssColor
{
    uint8_t r = 0, g = 0, b = 0, a = 0;
};

inline AssColor unpackAssColor(uint32_t c)
{
    return AssColor{ (uint8_t)((c >> 24) & 0xFFu), (uint8_t)((c >> 16) & 0xFFu),
                     (uint8_t)((c >> 8) & 0xFFu), (uint8_t)(c & 0xFFu) };
}

// 把一块 mask+color 以 src-over 方式合成到目标缓冲（**预乘 alpha 的 RGBA8**）。
// dst 为 dw*dh*4 字节；blk 会被平移到 dstYOffset 指定的垂直偏移处并裁剪到边界。
// blk.rgba 即 libass 原样给出的 color（0xRRGGBBAA），不要预先转置。
//
// 为什么用预乘 alpha：libass 的字形边缘靠 mask 的覆盖度表达，非预乘缓冲在 GPU 缩放
// 采样时会出现"透明区有黑色 RGB"导致的暗边；预乘后 outC = srcC*sa + dstC*(1-sa)
// 直接是像素真值，多层（阴影/描边/本体）叠加也不需要再做除法。
void blendBlock(uint8_t* dst, int dw, int dh, const AssImageBlock& blk, int dstYOffset);

// 把若干块依次合成（libass 的链表顺序 = 从底到顶的绘制顺序），返回实际处理的块数。
// 调用方负责把 dst 清零（零 = 全透明）。
int composeBlocks(uint8_t* dst, int dw, int dh,
                  const std::vector<AssImageBlock>& blocks, int dstYOffset);

} // namespace core
