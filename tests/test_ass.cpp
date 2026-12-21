// test_ass.cpp — ASS 时间码与位图合成单元测试（R25）
//
// 测的是 src/core/AssCompose.cpp 的纯逻辑。这些断言逐条对应 libass 集成里
// 已经踩过的坑，回退任一修复都应让对应断言变红：
//   1. 时间码截断（12.34 变 .33）    -> "浮点截断" 组
//   2. color 通道错位/alpha 未反转   -> "颜色布局" / "alpha 语义" 组
//   3. 非预乘 alpha 导致多层叠加错   -> "多层叠加" 组
//   4. 无裁剪导致写越界              -> "偏移与裁剪" 组
#include "core/AssCompose.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using core::AssImageBlock;

static int fails = 0;

#define CHECK(cond, msg) do { \
    if (cond) printf("  [PASS] %s\n", msg); \
    else { printf("  [FAIL] %s\n", msg); ++fails; } \
} while (0)

#define CHECK_EQ(a, b, msg) do { \
    const auto _a = (a); const auto _b = (b); \
    if (_a == _b) printf("  [PASS] %s\n", msg); \
    else { printf("  [FAIL] %s (got %lld, want %lld)\n", msg, \
                  (long long)_a, (long long)_b); ++fails; } \
} while (0)

// 造一块 mask：分配长度严格按 libass 的保证值 stride*(h-1)+w
// （最后一行不会 padding 到 stride，按 stride*h 读就越界）
static std::vector<uint8_t> makeMask(int w, int h, int stride, uint8_t value)
{
    std::vector<uint8_t> m((size_t)stride * (h - 1) + w, 0);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            m[(size_t)y * stride + x] = value;
    return m;
}

static AssImageBlock makeBlock(int w, int h, uint32_t rgba, const std::vector<uint8_t>& mask,
                               int x = 0, int y = 0, int stride = 0)
{
    AssImageBlock b;
    b.x = x; b.y = y; b.w = w; b.h = h;
    b.stride = stride > 0 ? stride : w;
    b.rgba = rgba;
    b.mask = mask.data();
    return b;
}

// 取目标缓冲某像素，输出为 (r,g,b,a)
static void px(const std::vector<uint8_t>& d, int dw, int x, int y, int out[4])
{
    const size_t i = ((size_t)y * dw + x) * 4u;
    out[0] = d[i]; out[1] = d[i + 1]; out[2] = d[i + 2]; out[3] = d[i + 3];
}

int main()
{
    printf("== 时间码：浮点截断（12.34 必须是 .34 不是 .33）==\n");
    CHECK(core::assTimecode(0.0) == "0:00:00.00", "0 秒");
    CHECK(core::assTimecode(1.5) == "0:00:01.50", "1.5 秒");
    // 12.34 的 double 是 12.3399999999999999，直接 (int)(f*100) 会得到 1233
    CHECK(core::assTimecode(12.34) == "0:00:12.34", "12.34 秒不被截断成 .33");
    CHECK(core::assTimecode(3725.99) == "1:02:05.99", "跨小时");
    CHECK(core::assTimecode(3661.005) == "1:01:01.01", "四舍五入到百分秒");
    CHECK(core::assTimecode(-5.0) == "0:00:00.00", "负秒归零");
    CHECK(core::assTimecode(59.999) == "0:01:00.00", "进位到整分");

    printf("== 颜色布局：libass 的 color 是 0xRRGGBBAA（R 在高字节、A 在低字节）==\n");
    // 实测锚点：ASS PrimaryColour=&H00A1B2C3 渲染出的 ASS_Image.color == 0xC3B2A100。
    // 它与 ASS 文本里的 &HAABBGGRR 顺序相反，所以从 libass 拿到的值**不需要**任何转置。
    // 早期实现多做了一次转置（等价再旋 8 位），导致红字变黑、绿字变蓝 —— 不报错、
    // 不崩、只是颜色全错，靠截图像素比对才发现。
    {
        const auto c = core::unpackAssColor(0xC3B2A100u);
        CHECK_EQ(c.r, 0xC3, "&H00A1B2C3 的 R 在最高字节");
        CHECK_EQ(c.g, 0xB2, "G 在次高字节");
        CHECK_EQ(c.b, 0xA1, "B 在次低字节");
        CHECK_EQ(c.a, 0x00, "A 在最低字节（ASS 反向语义：0 = 不透明）");
    }
    {
        // ASS &H0000FF00 = 绿 -> libass color 0x00FF0000
        const auto c = core::unpackAssColor(0x00FF0000u);
        CHECK_EQ(c.r, 0x00, "绿：R=0");
        CHECK_EQ(c.g, 0xFF, "绿：G=255（通道位置写反时这里会解出蓝色）");
        CHECK_EQ(c.b, 0x00, "绿：B=0");
    }
    {
        // ASS &H000000FF = 红 -> libass color 0xFF000000
        const auto c = core::unpackAssColor(0xFF000000u);
        CHECK_EQ(c.r, 0xFF, "红：R=255（取错字节时会变成 0 = 黑）");
        CHECK_EQ(c.g, 0x00, "红：G=0");
        CHECK_EQ(c.b, 0x00, "红：B=0");
    }

    printf("== alpha 语义：ASS 反向（0x00 = 不透明，0xFF = 全透明）==\n");
    {
        const int dw = 2, dh = 2;
        std::vector<uint8_t> dst(dw * dh * 4, 0);
        auto mask = makeMask(2, 2, 2, 255);
        // A=0x00 必须被当成"完全不透明"：真实不透明度 = 255-0 = 255
        auto blk = makeBlock(2, 2, 0xFF000000u, mask); // 红，A=0x00
        core::blendBlock(dst.data(), dw, dh, blk, 0);
        int p[4];
        px(dst, dw, 0, 0, p);
        CHECK_EQ(p[0], 255, "A=0x00 红：R 通道满");
        CHECK_EQ(p[3], 255, "A=0x00 红：结果不透明（若 alpha 未反转这里会是 0）");
    }
    {
        const int dw = 2, dh = 2;
        std::vector<uint8_t> dst(dw * dh * 4, 0);
        auto mask = makeMask(2, 2, 2, 255);
        // A=0x80 半透明 -> realA = 127
        auto blk = makeBlock(2, 2, 0xFF000080u, mask); // 红，A=0x80
        core::blendBlock(dst.data(), dw, dh, blk, 0);
        int p[4];
        px(dst, dw, 0, 0, p);
        CHECK_EQ(p[3], 127, "A=0x80 红：结果 alpha = 255-128 = 127");
        CHECK_EQ(p[0], 127, "预乘后 R = 255*127/255 = 127");
    }
    {
        const int dw = 2, dh = 2;
        std::vector<uint8_t> dst(dw * dh * 4, 0);
        auto mask = makeMask(2, 2, 2, 255);
        // A=0xFF 全透明 -> 什么都不该写。
        // 注意 A 是低位字节：0xFFFFFFFF 才是 A=0xFF（0xFFFFFF00 是 A=0x00 的不透明白）
        auto blk = makeBlock(2, 2, 0xFFFFFFFFu, mask);
        core::blendBlock(dst.data(), dw, dh, blk, 0);
        int p[4];
        px(dst, dw, 0, 0, p);
        CHECK_EQ(p[3], 0, "A=0xFF 全透明：目标保持全透明");
        CHECK_EQ(p[0], 0, "A=0xFF 全透明：目标 RGB 保持 0");
    }

    printf("== 覆盖度：mask 是 0..255 的覆盖度，不是 0/1 ==\n");
    {
        const int dw = 2, dh = 1;
        std::vector<uint8_t> dst(dw * dh * 4, 0);
        auto mask = makeMask(2, 1, 2, 128); // 半覆盖
        auto blk = makeBlock(2, 1, 0x00FF0000u, mask); // 绿，A=0x00 不透明
        core::blendBlock(dst.data(), dw, dh, blk, 0);
        int p[4];
        px(dst, dw, 0, 0, p);
        CHECK_EQ(p[3], 128, "覆盖度 128 直接映射为 alpha 128");
        CHECK_EQ(p[1], 128, "预乘后 G = 255*128/255 = 128");
        CHECK_EQ(p[0], 0, "R 通道不被染色");
    }

    printf("== 多层叠加：预乘 alpha 的 src-over ==\n");
    {
        const int dw = 1, dh = 1;
        std::vector<uint8_t> dst(dw * dh * 4, 0);
        auto full = makeMask(1, 1, 1, 255);
        // 先铺不透明红，再叠半透明蓝
        std::vector<AssImageBlock> blocks;
        blocks.push_back(makeBlock(1, 1, 0xFF000000u, full)); // 红 A=0x00
        blocks.push_back(makeBlock(1, 1, 0x0000FF80u, full)); // 蓝 A=0x80 -> realA=127
        const int n = core::composeBlocks(dst.data(), dw, dh, blocks, 0);
        CHECK_EQ(n, 2, "两块都被处理");
        int p[4];
        px(dst, dw, 0, 0, p);
        // outA = 127 + 255*(1-127/255) = 255
        CHECK_EQ(p[3], 255, "叠加后不透明");
        // outR = 红255的预乘255*(128/255)=128
        CHECK_EQ(p[0], 128, "底色红透出 128");
        CHECK_EQ(p[2], 127, "上层蓝贡献 127");
    }
    {
        // 顺序敏感：交换叠加顺序结果必须不同（链表顺序 = 从底到顶）
        const int dw = 1, dh = 1;
        auto full = makeMask(1, 1, 1, 255);
        std::vector<uint8_t> a(dw * dh * 4, 0), b(dw * dh * 4, 0);
        std::vector<AssImageBlock> rb{ makeBlock(1, 1, 0xFF000000u, full),
                                       makeBlock(1, 1, 0x0000FF80u, full) };
        std::vector<AssImageBlock> br{ makeBlock(1, 1, 0x0000FF80u, full),
                                       makeBlock(1, 1, 0xFF000000u, full) };
        core::composeBlocks(a.data(), dw, dh, rb, 0);
        core::composeBlocks(b.data(), dw, dh, br, 0);
        CHECK(a != b, "叠加顺序影响结果（红底蓝上 != 蓝底红上）");
    }

    printf("== 偏移与裁剪：越界不写、被裁掉的部分不影响结果 ==\n");
    {
        const int dw = 2, dh = 2;
        auto mask = makeMask(2, 1, 2, 255);
        // 向下平移 1 行：应落在第 1 行
        std::vector<uint8_t> dst(dw * dh * 4, 0);
        core::blendBlock(dst.data(), dw, dh, makeBlock(2, 1, 0xFF000000u, mask), 1);
        int p[4];
        px(dst, dw, 0, 0, p);
        CHECK_EQ(p[3], 0, "平移后第 0 行为空");
        px(dst, dw, 0, 1, p);
        CHECK_EQ(p[3], 255, "平移后第 1 行有内容");
    }
    {
        const int dw = 2, dh = 2;
        auto mask = makeMask(2, 1, 2, 255);
        // 向下平移 5 行：整块被裁掉，不应写任何像素，更不应越界
        std::vector<uint8_t> dst(dw * dh * 4, 0);
        core::blendBlock(dst.data(), dw, dh, makeBlock(2, 1, 0xFF000000u, mask), 5);
        int p[4];
        px(dst, dw, 0, 1, p);
        CHECK_EQ(p[3], 0, "完全越界时结果保持空");
    }
    {
        const int dw = 2, dh = 1;
        auto mask = makeMask(2, 1, 2, 255);
        // x 越界：只写落在帧内的那一个像素
        std::vector<uint8_t> dst(dw * dh * 4, 0);
        core::blendBlock(dst.data(), dw, dh, makeBlock(2, 1, 0xFF000000u, mask, 1, 0), 0);
        int p[4];
        px(dst, dw, 0, 0, p);
        CHECK_EQ(p[3], 0, "x=1 起：帧内第 0 列不在块覆盖范围，保持空");
        px(dst, dw, 1, 0, p);
        CHECK_EQ(p[3], 255, "x=1 起：帧内第 1 列被写入");
    }
    {
        const int dw = 1, dh = 1;
        auto mask = makeMask(2, 1, 2, 255);
        std::vector<uint8_t> dst(dw * dh * 4, 0);
        // 块比帧宽，横向必须被裁掉右半边
        core::blendBlock(dst.data(), dw, dh, makeBlock(2, 1, 0xFF000000u, mask), 0);
        int p[4];
        px(dst, dw, 0, 0, p);
        CHECK_EQ(p[3], 255, "宽块横向裁剪后仍写入帧内部分");
    }

    printf("== stride > w：最后一行不按 stride 补齐（按保证尺寸读）==\n");
    {
        // w=2, h=2, stride=4。保证分配 4*(2-1)+2 = 6 字节，而不是 stride*h = 8
        const int w = 2, h = 2, stride = 4;
        std::vector<uint8_t> mask((size_t)stride * (h - 1) + w, 0);
        mask[0] = 255; mask[1] = 255;   // 第一行（前两像素有效，2..3 是 padding）
        mask[4] = 200; mask[5] = 100;   // 第二行
        AssImageBlock b = makeBlock(w, h, 0xFF000000u, mask, 0, 0, stride);
        CHECK_EQ(b.maskBytes(), 6, "maskBytes = stride*(h-1)+w");

        const int dw = 2, dh = 2;
        std::vector<uint8_t> dst(dw * dh * 4, 0);
        core::blendBlock(dst.data(), dw, dh, b, 0);
        int p[4];
        px(dst, dw, 0, 1, p);
        CHECK_EQ(p[3], 200, "第二行第 0 像素取到 200（没被 padding 错位）");
        px(dst, dw, 1, 1, p);
        CHECK_EQ(p[3], 100, "第二行第 1 像素取到 100");
    }

    printf("== 健壮性：空/非法输入不崩 ==\n");
    {
        std::vector<uint8_t> dst(4, 0);
        AssImageBlock empty;
        // 第八轮 review：原来是字面量 CHECK(true, ...)——它的唯一判据是"进程没在这里崩"，
        // 而崩溃会让整个套件非零退出，这条 CHECK 本身不提供任何信息（假覆盖率）。
        // 改成对"拒绝非法输入后目标缓冲未被改动"做等值断言。
        core::blendBlock(dst.data(), 1, 1, empty, 0); // 全零块（w/h=0 → 应整块跳过）
        core::blendBlock(nullptr, 1, 1, empty, 0);
        core::blendBlock(dst.data(), 0, 0, empty, 0);
        CHECK(dst[0] == 0 && dst[1] == 0 && dst[2] == 0 && dst[3] == 0,
              "空块/空指针/零尺寸被拒绝，且不写任何像素");
    }
    {
        // 非法几何：stride < w。逐行按 stride 步进会跨行读到别的行的数据，
        // 必须整块拒绝（宁可这块不画，也不要把错位覆盖度画上去）
        const int dw = 2, dh = 1;
        std::vector<uint8_t> dst(dw * dh * 4, 0);
        auto mask = makeMask(2, 1, 2, 255);
        core::blendBlock(dst.data(), dw, dh, makeBlock(2, 1, 0xFF000000u, mask, 0, 0, 1), 0);
        int p[4];
        px(dst, dw, 0, 0, p);
        CHECK_EQ(p[3], 0, "stride(1) < w(2) 的非法块被拒绝，不写任何像素");
    }

    printf(fails == 0 ? "\nALL PASSED\n" : "\n%d CHECK(S) FAILED\n", fails);
    return fails == 0 ? 0 : 1;
}
