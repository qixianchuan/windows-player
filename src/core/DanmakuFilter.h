// DanmakuFilter.h — R26：弹幕屏蔽词与模式分类的纯逻辑（不依赖 Qt/libass，便于单测与变异验证）
//
// 为什么要单独成文件：屏蔽词匹配与模式分类是纯字符串/整数逻辑，抽出来才能做到
// 零依赖单测；而"轨道分配、动画时长、与字幕避让"这些属于 QML 渲染层的职责，
// 留在 Main.qml 里（那部分靠端到端截图验证）。
#pragma once

#include <string>
#include <vector>

namespace core {

// 弹幕模式的语义分类。原始取值遵循 bilibili / 弹弹play 的 p 字段约定：
//   1/2/3 = 从右向左滚动，4 = 底部固定，5 = 顶部固定，
//   6 = 从左向右（逆向）滚动，7/8 = 高级/代码弹幕
enum class DanmakuMode
{
    Scroll,      // 滚动（含逆向：本版按同一轨道池处理，只是方向相反）
    Top,         // 顶部固定
    Bottom,      // 底部固定
    Unsupported, // 高级/代码弹幕：需要脚本引擎，本版不渲染
};

class DanmakuFilter
{
public:
    // 把用户输入的屏蔽词原文切成词条表。
    // 分隔符：换行 / 英文逗号 / 英文分号 / 竖线 / 英文斜杠 / 中英文空格 / 中文逗号（，）/ 中文分号（；）
    // 两端空白剔除、丢弃空词条、按首次出现顺序去重。
    static std::vector<std::string> parseWords(const std::string& raw);

    // 文本是否命中任一屏蔽词：子串匹配 + ASCII 大小写不敏感。
    // words 为空 → 恒不命中（"没配屏蔽词"不能把弹幕全吞了）。
    static bool isBlocked(const std::string& text, const std::vector<std::string>& words);

    // 原始 mode 值 -> 语义分类。未知值一律 Unsupported —— 宁可少画一条，
    // 也不要把高级弹幕当滚动弹幕画错。
    static DanmakuMode classify(int rawMode);
};

} // namespace core
