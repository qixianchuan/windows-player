// test_danmaku.cpp — R26：弹幕屏蔽词与模式分类单元测试
//
// 每条断言对应一个实际会踩的点：全角标点被逐字节扫描时切不开、空词表把弹幕全吞了、
// 高级弹幕（7/8）被当成滚动弹幕画出来。回退任一处修复都应让对应断言变红。
#include "core/DanmakuFilter.h"

#include <cstdio>
#include <string>
#include <vector>

using core::DanmakuFilter;
using core::DanmakuMode;

static int fails = 0;

#define CHECK(cond, msg) do { \
    if (cond) printf("  [PASS] %s\n", msg); \
    else { printf("  [FAIL] %s\n", msg); ++fails; } \
} while (0)

#define CHECK_EQ(a, b, msg) do { \
    const auto _a = (long long)(a); const auto _b = (long long)(b); \
    if (_a == _b) printf("  [PASS] %s\n", msg); \
    else { printf("  [FAIL] %s (got %lld, want %lld)\n", msg, _a, _b); ++fails; } \
} while (0)

int main()
{
    printf("== 屏蔽词解析：多种分隔符 ==\n");
    {
        const auto w = DanmakuFilter::parseWords("广告, 剧透; 前方高能\ngoogle|刷屏");
        CHECK_EQ(w.size(), 5, "半角逗号/分号/换行/竖线都能切分");
        if (w.size() == 5) {
            CHECK(w[0] == "广告", "第 1 条");
            CHECK(w[1] == "剧透", "两端空白已剔除");
            CHECK(w[3] == "google", "竖线切分");
        }
    }
    {
        // 全角逗号 U+FF0C / 全角分号 U+FF1B 的 UTF-8 是三字节 EF BC 8C / EF BC 9B。
        // 逐字节扫描会把它们当成三个普通字符拼进词条里 —— 这条断言就是钉这个点
        const auto w = DanmakuFilter::parseWords("广告，剧透；刷屏");
        CHECK_EQ(w.size(), 3, "全角逗号与全角分号也能切分");
        if (w.size() == 3)
            CHECK(w[0] == "广告" && w[1] == "剧透" && w[2] == "刷屏", "全角分隔的结果正确");
    }
    {
        const auto w = DanmakuFilter::parseWords("  ,, ;;;  \n\n ");
        CHECK(w.empty(), "只有分隔符与空白 -> 空词表");
    }
    {
        const auto w = DanmakuFilter::parseWords("广告,广告, 广告,剧透");
        CHECK_EQ(w.size(), 2, "重复词去重（保持首次出现顺序）");
    }
    CHECK(DanmakuFilter::parseWords("").empty(), "空输入 -> 空词表");

    printf("== 命中判定 ==\n");
    {
        const auto w = DanmakuFilter::parseWords("广告,AD");
        CHECK(DanmakuFilter::isBlocked("这是广告弹幕", w), "中文子串命中");
        CHECK(DanmakuFilter::isBlocked("advertisement", w), "ASCII 大小写不敏感（全小写）");
        CHECK(DanmakuFilter::isBlocked("含 Ad 的词", w), "ASCII 大小写不敏感（混合）");
        CHECK(!DanmakuFilter::isBlocked("正常弹幕", w), "不命中");
        CHECK(!DanmakuFilter::isBlocked("", w), "空文本不命中");
    }
    {
        const std::vector<std::string> none;
        CHECK(!DanmakuFilter::isBlocked("广告", none), "空词表恒不命中（不能把弹幕全吞了）");
    }
    {
        const auto w = DanmakuFilter::parseWords("高能");
        CHECK(DanmakuFilter::isBlocked("前方高能预警", w), "中文子串命中");
        CHECK(!DanmakuFilter::isBlocked("前方能高预警", w), "中文顺序不同不命中（子串非子序列）");
    }

    printf("== 模式分类 ==\n");
    CHECK(DanmakuFilter::classify(1) == DanmakuMode::Scroll, "1 = 滚动");
    CHECK(DanmakuFilter::classify(2) == DanmakuMode::Scroll, "2 = 滚动");
    CHECK(DanmakuFilter::classify(3) == DanmakuMode::Scroll, "3 = 滚动");
    CHECK(DanmakuFilter::classify(6) == DanmakuMode::Scroll, "6 = 逆向滚动也归滚动池");
    CHECK(DanmakuFilter::classify(4) == DanmakuMode::Bottom, "4 = 底部固定");
    CHECK(DanmakuFilter::classify(5) == DanmakuMode::Top, "5 = 顶部固定");
    CHECK(DanmakuFilter::classify(7) == DanmakuMode::Unsupported, "7 = 高级弹幕：不支持");
    CHECK(DanmakuFilter::classify(8) == DanmakuMode::Unsupported, "8 = 代码弹幕：不支持");
    CHECK(DanmakuFilter::classify(0) == DanmakuMode::Unsupported, "0 = 越界值：不支持");
    CHECK(DanmakuFilter::classify(-1) == DanmakuMode::Unsupported, "负数：不支持");
    CHECK(DanmakuFilter::classify(999) == DanmakuMode::Unsupported, "大越界值：不支持");

    printf(fails == 0 ? "\nALL PASSED\n" : "\n%d CHECK(S) FAILED\n", fails);
    return fails == 0 ? 0 : 1;
}
