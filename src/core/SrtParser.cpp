#include "SrtParser.h"

#include <cstdio>
#include <cctype>

namespace core {

namespace {

std::string trim(const std::string& s)
{
    size_t b = 0, e = s.size();
    while (b < e && std::isspace((unsigned char)s[b])) ++b;
    while (e > b && std::isspace((unsigned char)s[e - 1])) --e;
    return s.substr(b, e - b);
}

// hh:mm:ss,ms / h:mm:ss.ms / mm:ss,ms 都接受
// 注意 %lf 遇逗号停止（"07,500" 读成 7，毫秒全丢），先把 SRT 毫秒分隔符归一为 '.'
bool parseTime(const std::string& s, double* out)
{
    std::string t = s;
    // 把所有 ',' 归一为 '.'。原实现只换第一个，多逗号畸形输入
    // （"00:00:01,000,500"）会解析失败丢整条 —— 换成只保留第一个即可容错。
    size_t seen = 0;
    for (size_t k = 0; k < t.size(); ++k) {
        if (t[k] == ',') {
            if (seen == 0) t[k] = '.';
            else t[k] = ' ';   // 后续逗号变空格，让 sscanf 在此停下
            ++seen;
        }
    }
    int h = 0, m = 0;
    double sec = 0;
    if (sscanf(t.c_str(), "%d:%d:%lf", &h, &m, &sec) == 3) {
        // %lf 能解析 "nan"/"inf"，会产出 NaN 条目。
        // NaN 的所有比较都为 false，findAt 永远命中不了 —— 死条目。
        // 且 `if (*out < 0.0)` 对 NaN 也不成立，夹不到 0，只能在这里挡。
        if (!(sec >= 0.0) || h < 0 || m < 0) return false;
        *out = h * 3600 + m * 60 + sec;
        // sscanf 允许前导负号（"-5" 会被读成 sec=-5），负时间轴会让
        // findAt 的区间比较恒不成立，该条字幕永不上屏。夹到 0 语义更安全
        if (*out < 0.0) *out = 0.0;
        return true;
    }
    if (sscanf(t.c_str(), "%d:%lf", &m, &sec) == 2) {
        if (!(sec >= 0.0) || m < 0) return false;
        *out = m * 60 + sec;
        if (*out < 0.0) *out = 0.0;
        return true;
    }
    return false;
}

// 剥掉 <i>/<font ...> 等 HTML 风格标签（srt 生态常见污染源）
//
// 未闭合 '<' 的处理：原实现一旦遇到 '<' 就进入"标签内"状态，直到看见 '>'
// 才恢复。若整行没有 '>'（字幕里写 "5<10"、"a<b"、单个 '<' 结尾都是合法内容），
// 该行剩余文本会被整段吞掉 —— 实测 "a < b and 5<10" 只剩 "a "。
// 现在改为：只有当 '<' 与 '>' 配对成功、且标签内容像一个标签时才剥离；
// 否则把 '<' 当普通字符原样保留。
std::string stripTags(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] != '<') { out += s[i++]; continue; }
        // 找配对的 '>'，限制在 64 字节内（正常标签都很短；超长的多半不是标签）
        const size_t limit = (s.size() - i < 64) ? s.size() : i + 64;
        size_t j = i + 1;
        while (j < limit && s[j] != '>') ++j;
        if (j >= limit || s[j] != '>') {          // 无配对 '>'：'<' 是普通字符
            out += s[i++];
            continue;
        }
        // 标签体至少含一个字母，且不含空白 —— 排除 "3 < 4 > 1" 这类表达式
        bool looks_tag = false;
        for (size_t k = i + 1; k < j; ++k) {
            const char c = s[k];
            if (std::isalpha((unsigned char)c)) { looks_tag = true; break; }
            if (std::isspace((unsigned char)c)) { looks_tag = false; break; }
        }
        if (!looks_tag) {                          // 形如 " < 2 " 的数学表达式
            out += s[i++];
            continue;
        }
        i = j + 1;                                 // 跳过整个标签
    }
    return out;
}

// R63：剥离 ASS 覆盖块里的 \fn 字体切换（其余标签 \k/\pos/\i 原样透传给 libass）。
// 理由：srt 来源不可信，\fn 可指定任意字体名触发字体回退路径注入（缺字体时的
// 加载行为不受我们控制）；且我们的渲染字体统一由 defaultFontFile 提供，
// 允许 \fn 会破坏样式一致性。整块 {...} 内逐标签扫描，只删 fn 段
std::string stripFontTags(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    bool in_block = false; // 在 {...} 内
    bool in_fn = false;    // 正在删一个 \fnXXX 段
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '{') { in_block = true; in_fn = false; out += c; continue; }
        if (c == '}') { in_block = false; in_fn = false; out += c; continue; }
        if (in_block && i + 1 < s.size() && c == '\\' && (s[i + 1] == 'f' || s[i + 1] == 'F')
            && i + 2 < s.size() && (s[i + 2] == 'n' || s[i + 2] == 'N')) {
            in_fn = true; // \fn（以及误写的 \FN）开头：跳过直到块内下一个 \ 或 }
            i += 2;
            continue;
        }
        if (in_fn && c == '\\') { in_fn = false; } // 新标签开始，恢复正常透传
        if (!in_fn)
            out += c;
    }
    return out;
}

} // namespace

std::vector<SubtitleEntry> SrtParser::parse(const std::string& content)
{
    std::string text = content;
    // UTF-8 BOM
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF &&
        (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        text.erase(0, 3);

    // 切行：容忍 \n / \r\n / 纯 \r（2002 年前的 Mac 格式至今仍有）。
    // 原实现只找 '\n'，纯 \r 文件会被当成**一行**处理 → 整份字幕解析为空。
    std::vector<std::string> lines;
    std::string cur;
    for (size_t k = 0; k < text.size(); ++k) {
        const char c = text[k];
        if (c == '\n') {
            lines.push_back(cur);
            cur.clear();
        } else if (c == '\r') {
            // \r\n 只切一次；单独的 \r 也切
            if (k + 1 < text.size() && text[k + 1] == '\n') ++k;
            lines.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) lines.push_back(cur);

    std::vector<SubtitleEntry> out;
    size_t i = 0;
    while (i < lines.size()) {
        const size_t arrow = lines[i].find("-->");
        if (arrow == std::string::npos) { ++i; continue; } // 序号行/空行/垃圾行

        double st = 0, en = 0;
        if (!parseTime(trim(lines[i].substr(0, arrow)), &st) ||
            !parseTime(trim(lines[i].substr(arrow + 3)), &en)) {
            ++i;
            continue;
        }
        ++i;

        std::string body;
        while (i < lines.size() && !trim(lines[i]).empty()) {
            if (!body.empty()) body += '\n';
            body += stripFontTags(stripTags(trim(lines[i]))); // HTML 标签 + \fn 字体注入（R63），其余 ASS 标签透传
            ++i;
        }
        // end <= start 的条目必然"永不命中"：findAt 用的是半开区间
        // t >= start && t < end，end<=start 时该条件不可能同时成立。
        // 原实现照样收进列表 —— 解析结果看起来正常（条数对得上），
        // 但那条字幕永远不显示，且每次 findAt 都白扫一遍。
        // 这类输入在真实世界里不罕见（AI 生成/转换器产出的 srt 常见）。
        // 丢弃它而不是"纠正"：把 00:00:05-->00:00:02 猜成 4 秒是编造数据。
        if (!body.empty() && en > st)
            out.push_back(SubtitleEntry{st, en, body});
        if (i < lines.size()) ++i; // 跳过块间空行
    }
    return out;
}

int SrtParser::findAt(const std::vector<SubtitleEntry>& list, double t)
{
    for (size_t i = 0; i < list.size(); ++i)
        if (t >= list[i].start && t < list[i].end)
            return (int)i;
    return -1;
}

} // namespace core
