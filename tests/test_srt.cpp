// test_srt.cpp — SrtParser 单元测试（R3）
#include "core/SrtParser.h"

#include <cstdio>

using core::SrtParser;
using core::SubtitleEntry;

static int fails = 0;

#define CHECK(cond, msg) do { \
    if (cond) printf("  [PASS] %s\n", msg); \
    else { printf("  [FAIL] %s\n", msg); ++fails; } \
} while (0)

int main()
{
    printf("== 标准 SRT（含 CRLF/BOM/标签/多行）==\n");
    const std::string content =
        "\xEF\xBB\xBF" "1\r\n"
        "00:00:02,000 --> 00:00:04,000\r\n"
        "Hello <i>World</i>\r\n"
        "\r\n"
        "2\r\n"
        "00:00:05,000 --> 00:00:07,500\r\n"
        "second line a\r\n"
        "second line b\r\n"
        "\r\n";
    auto list = SrtParser::parse(content);
    CHECK(list.size() == 2, "解析出 2 条");
    CHECK(list[0].start == 2.0 && list[0].end == 4.0, "第 1 条时间正确");
    CHECK(list[0].text == "Hello World", "标签已剥离");
    CHECK(list[1].text == "second line a\nsecond line b", "多行文本合并");
    CHECK(list[1].end == 7.5, "第 2 条结束时间正确");

    printf("== findAt ==\n");
    CHECK(SrtParser::findAt(list, 2.0) == 0, "start 时刻命中");
    CHECK(SrtParser::findAt(list, 3.999) == 0, "end 前一刻命中");
    CHECK(SrtParser::findAt(list, 4.0) == -1, "end 时刻不含（半开区间）");
    CHECK(SrtParser::findAt(list, 6.0) == 1, "第 2 条命中");
    CHECK(SrtParser::findAt(list, 100.0) == -1, "无命中返回 -1");

    printf("== 容错：坏时间行/缺序号/短格式 ==\n");
    const std::string bad =
        "1\n"
        "garbage line --> more garbage xx\n"
        "skipped\n"
        "\n"
        "00:00:01.500 --> 00:00:02,500\n"
        "no index, dot millis\n"
        "\n"
        "0:30 -> wrong arrow\n"
        "\n";
    auto bad_list = SrtParser::parse(bad);
    CHECK(bad_list.size() == 1, "坏块跳过，仅 1 条存活");
    if (bad_list.size() == 1) {
        CHECK(bad_list[0].start == 1.5 && bad_list[0].end == 2.5, "点号毫秒兼容");
        CHECK(bad_list[0].text == "no index, dot millis", "缺序号块正常");
    }

    printf("== 空输入 ==\n");
    CHECK(SrtParser::parse("").empty(), "空内容 → 空列表");

    printf(fails == 0 ? "\nALL PASSED\n" : "\n%d CHECK(S) FAILED\n", fails);
    return fails == 0 ? 0 : 1;
}
