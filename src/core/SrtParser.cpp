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
    const size_t comma = t.find(',');
    if (comma != std::string::npos)
        t[comma] = '.';
    int h = 0, m = 0;
    double sec = 0;
    if (sscanf(t.c_str(), "%d:%d:%lf", &h, &m, &sec) == 3) {
        *out = h * 3600 + m * 60 + sec;
        // sscanf 允许前导负号（"-5" 会被读成 sec=-5），负时间轴会让
        // findAt 的区间比较恒不成立，该条字幕永不上屏。夹到 0 语义更安全
        if (*out < 0.0) *out = 0.0;
        return true;
    }
    if (sscanf(t.c_str(), "%d:%lf", &m, &sec) == 2) {
        *out = m * 60 + sec;
        if (*out < 0.0) *out = 0.0;
        return true;
    }
    return false;
}

// 剥掉 <i>/<font ...> 等 HTML 风格标签（srt 生态常见污染源）
std::string stripTags(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    bool in_tag = false;
    for (char c : s) {
        if (c == '<') { in_tag = true; continue; }
        if (c == '>') { in_tag = false; continue; }
        if (!in_tag) out += c;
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

    // 统一按 \n 切行（容忍 \r\n）
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) {
            if (pos < text.size()) lines.push_back(text.substr(pos));
            break;
        }
        std::string line = text.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
        pos = nl + 1;
    }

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
        if (!body.empty())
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
