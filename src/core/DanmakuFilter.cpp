// DanmakuFilter.cpp — R26：屏蔽词与模式分类的纯实现
#include "DanmakuFilter.h"

#include <cctype>

namespace core {

namespace {

// ASCII 小写化；非 ASCII 字节原样保留 —— 中文没有大小写概念，逐字节比较即可
std::string toLowerAscii(const std::string& s)
{
    std::string out = s;
    for (char& c : out) {
        const unsigned char u = (unsigned char)c;
        if (u < 0x80)
            c = (char)std::tolower(u);
    }
    return out;
}

// 单字节分隔符（空白与半角标点）
bool isAsciiSeparator(unsigned char c)
{
    switch (c) {
    case ' ': case '\t': case '\n': case '\r':
    case ',': case ';': case '|': case '/':
        return true;
    default:
        return false;
    }
}

std::string trim(const std::string& s)
{
    size_t b = 0, e = s.size();
    while (b < e && std::isspace((unsigned char)s[b]))
        ++b;
    while (e > b && std::isspace((unsigned char)s[e - 1]))
        --e;
    return s.substr(b, e - b);
}

} // namespace

std::vector<std::string> DanmakuFilter::parseWords(const std::string& raw)
{
    std::vector<std::string> words;
    std::string cur;
    const size_t n = raw.size();
    size_t i = 0;
    while (i < n) {
        const unsigned char c = (unsigned char)raw[i];
        // 中文标点也是分隔符：全角逗号 U+FF0C 与全角分号 U+FF1B，
        // 其 UTF-8 编码是 EF BC 8C / EF BC 9B。必须按三字节序列识别 ——
        // 逐字节扫描会把它们当成三个普通字符拼进词条里
        if (c == 0xEF && i + 2 < n && (unsigned char)raw[i + 1] == 0xBC
            && ((unsigned char)raw[i + 2] == 0x8C || (unsigned char)raw[i + 2] == 0x9B)) {
            i += 3;
            words.push_back(cur);
            cur.clear();
            continue;
        }
        if (isAsciiSeparator(c)) {
            ++i;
            words.push_back(cur);
            cur.clear();
            continue;
        }
        cur += raw[i++];
    }
    words.push_back(cur);

    // 去两端空白 + 丢空词条 + 去重（保持首次出现顺序）
    std::vector<std::string> out;
    out.reserve(words.size());
    for (const auto& w : words) {
        const std::string t = trim(w);
        if (t.empty())
            continue;
        bool dup = false;
        for (const auto& e : out) {
            if (e == t) {
                dup = true;
                break;
            }
        }
        if (!dup)
            out.push_back(t);
    }
    return out;
}

bool DanmakuFilter::isBlocked(const std::string& text, const std::vector<std::string>& words)
{
    if (words.empty() || text.empty())
        return false;
    const std::string hay = toLowerAscii(text);
    for (const auto& w : words) {
        if (w.empty())
            continue;
        if (hay.find(toLowerAscii(w)) != std::string::npos)
            return true;
    }
    return false;
}

DanmakuMode DanmakuFilter::classify(int rawMode)
{
    switch (rawMode) {
    case 1:
    case 2:
    case 3:
    case 6: // 逆向滚动：方向不同但同样归滚动池
        return DanmakuMode::Scroll;
    case 4:
        return DanmakuMode::Bottom;
    case 5:
        return DanmakuMode::Top;
    default:
        // 含 7/8（高级/代码弹幕）与任何越界值。高级弹幕需要脚本引擎，
        // 本版不渲染 —— 静默跳过比画错位置好
        return DanmakuMode::Unsupported;
    }
}

} // namespace core
