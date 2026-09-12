// SrtParser.h — 极简容错 SRT 字幕解析（R3）：纯 C++ 无 Qt/FFmpeg 依赖
// 内核单测与 UI 桥共用；文本统一为 UTF-8（调用方负责编码转换）
#pragma once

#include <string>
#include <vector>

namespace core {

struct SubtitleEntry {
    double start = 0.0; // 秒
    double end = 0.0;
    std::string text;   // UTF-8，多行以 '\n' 分隔，已剥 <tag>
};

class SrtParser {
public:
    // 解析整个 SRT 内容；坏块（时间行烂/无文本）静默跳过
    static std::vector<SubtitleEntry> parse(const std::string& content);
    // 查找 t 时刻（含 start、不含 end）命中的条目下标；无命中返回 -1
    static int findAt(const std::vector<SubtitleEntry>& list, double t);
};

} // namespace core
