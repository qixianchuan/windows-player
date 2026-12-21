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

    // ---- 第四轮 review 补的边界回归（每条都对应一个实测确认过的缺陷）----

    printf("== end<=start：死条目必须丢弃 ==\n");
    // findAt 用半开区间 t>=start && t<end，end<=start 时永不命中。
    // 这类输入在真实世界里不罕见（AI 生成 / 转换器产出的 srt）。
    {
        auto inv = SrtParser::parse("1\n00:00:05,000 --> 00:00:02,000\n倒序\n\n");
        CHECK(inv.empty(), "end<start 条目被丢弃");
        auto zero = SrtParser::parse("1\n00:00:05,000 --> 00:00:05,000\n零时长\n\n");
        CHECK(zero.empty(), "end==start 条目被丢弃");
        // 顺带确认正常条目不受影响
        auto ok = SrtParser::parse("1\n00:00:05,000 --> 00:00:06,000\n正常\n\n");
        CHECK(ok.size() == 1 && SrtParser::findAt(ok, 5.5) == 0,
              "正常区间条目仍可命中");
    }

    printf("== 未闭合 '<'：不得吞掉后半段文本 ==\n");
    // 原实现遇到 '<' 就进入标签态直到见到 '>'；整行没有 '>' 时后半段全丢。
    // 字幕里 "5<10"、"a<b" 是合法内容（数学式、不等号）。
    {
        auto lt = SrtParser::parse("1\n00:00:01,000 --> 00:00:02,000\na < b and 5<10\n\n");
        CHECK(lt.size() == 1 && lt[0].text == "a < b and 5<10",
              "未闭合 '<' 保留为普通字符");
        auto tail = SrtParser::parse("1\n00:00:01,000 --> 00:00:02,000\nkeep <this\n\n");
        CHECK(tail.size() == 1 && tail[0].text == "keep <this",
              "行尾未闭合 '<' 同样保留");
        // 但正常标签仍要剥离
        auto okTag = SrtParser::parse("1\n00:00:01,000 --> 00:00:02,000\n<i>x</i> y\n\n");
        CHECK(okTag.size() == 1 && okTag[0].text == "x y", "配对标签仍被剥离");
        // 形如 " < " 的表达式不能当标签
        auto expr = SrtParser::parse("1\n00:00:01,000 --> 00:00:02,000\n3 < 4 and 4 > 1\n\n");
        CHECK(expr.size() == 1 && expr[0].text == "3 < 4 and 4 > 1",
              "含空白的 <> 表达式不当标签");
    }

    printf("== 纯 CR 行尾（2002 前的 Mac 格式）==\n");
    {
        auto cr = SrtParser::parse(std::string("1\r00:00:01,000 --> 00:00:02,000\rhello\r\r"));
        CHECK(cr.size() == 1, "纯 CR 文件能解析出 1 条");
        if (cr.size() == 1)
            CHECK(cr[0].text == "hello" && cr[0].start == 1.0 && cr[0].end == 2.0,
                  "纯 CR 内容与时间正确");
    }

    printf("== 畸形时间：不因解析器行为丢内容 ==\n");
    {
        // 实测确认：MSVC 的 sscanf("%lf") **不解析** nan/inf，
        // 而是停在 "0" 上（ret=3, sec=0.000）。所以 "00:00:00,nan" 会被
        // 当成 0 秒 —— 条目仍然入库，不会变成永不命中的 NaN 条目。
        // 这与 libc（glibc）行为不同，故这里只断言"不崩、不产生 NaN"。
        // 第八轮 review：原断言是**全称量化**——整条被丢弃时循环一次都不执行、nanSafe 恒 true，
        // 而注释恰恰声称"条目仍然入库"。先固定"必须入库"，再断言数值域。
        auto nan = SrtParser::parse("1\n00:00:00,nan --> 00:00:02,000\nx\n\n");
        CHECK(nan.size() == 1, "含 nan 的时间：条目仍然入库（不是整条丢弃）");
        bool nanSafe = true;
        for (const auto& e : nan)
            if (!(e.start >= 0.0 && e.end > e.start)) nanSafe = false;  // NaN 比较恒 false
        CHECK(nanSafe, "含 nan 的时间不产出 NaN/死条目");
        auto inf = SrtParser::parse("1\n00:00:01,inf --> 00:00:02,000\nx\n\n");
        CHECK(inf.size() == 1, "含 inf 的时间：条目仍然入库（不是整条丢弃）");
        bool infSafe = true;
        for (const auto& e : inf)
            if (!(e.start >= 0.0 && e.end > e.start)) infSafe = false;
        CHECK(infSafe, "含 inf 的时间不产出 NaN/死条目");
        // 多逗号畸形：原实现只换第一个逗号导致整条解析失败
        auto mc = SrtParser::parse("1\n00:00:01,000,500 --> 00:00:02,000\nx\n\n");
        CHECK(mc.size() == 1 && mc[0].start == 1.0, "多逗号容错（取第一个）");
    }

    printf("== 分隔符左右混用 ==\n");
    {
        auto mix = SrtParser::parse("1\n00:00:01.500 --> 00:00:02,250\n混用\n\n");
        CHECK(mix.size() == 1 && mix[0].start == 1.5 && mix[0].end == 2.25,
              "左侧点号 + 右侧逗号都能解析");
    }

    printf("== 规模：2 万条不崩不劣化 ==\n");
    {
        std::string big;
        for (int i = 0; i < 20000; ++i) {
            char buf[80];
            snprintf(buf, sizeof buf, "%d\n00:00:%02d,000 --> 00:00:%02d,500\nline %d\n\n",
                     i + 1, i % 60, i % 60, i);
            big += buf;
        }
        auto many = SrtParser::parse(big);
        CHECK(many.size() == 20000, "2 万条全部解析");
        if (!many.empty())
            // 注意：数据里 start 用 i%60，时间每 60 条重复一次，
            // findAt 返回**第一个**命中项，所以这里只能断言"能命中"，
            // 不能断言命中最后一条（会命中最早那条同区间的）。
            CHECK(SrtParser::findAt(many, many.back().start + 0.1) >= 0,
                  "2 万条中 findAt 仍能定位（首个命中）");
    }

    printf(fails == 0 ? "\nALL PASSED\n" : "\n%d CHECK(S) FAILED\n", fails);
    return fails == 0 ? 0 : 1;
}
