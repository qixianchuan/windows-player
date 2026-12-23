// HotkeyRules.h — R95（O-02）：改键冲突检测的纯逻辑（QtCore only，可单测）
//
// 旧实现（PlayerController::setHotkey）只遍历用户改过的 `hotkeys_` 表做冲突检测：
//   1) 另一个动作用的还是**默认键位**时撞不上（例如把 pause 改成 F，fullscreen 默认就是 F）；
//   2) Main.qml 里写死的固定 Shortcut（Ctrl+L/B/P、F1/F4、Alt+方向、Esc）根本不在表里，
//      绑上去会被固定 Shortcut 静默遮蔽，用户按下去执行的是固定动作而不是自己设的动作。
// 把"默认键位表 + 生效键位/固定键冲突判定"抽到这里，wp-bridge-tests 直接守卫。
#pragma once

#include <QHash>
#include <QString>
#include <QStringList>

namespace wp {

// 可改键位的默认表（action → QML sequence；与 Main.qml 的 Shortcut 默认值一致）
inline const QHash<QString, QString>& hotkeyDefaults()
{
    static const QHash<QString, QString> kDefaults = {
        { "pause", "Space" },   { "seekFwd5", "Right" },  { "seekBack5", "Left" },
        { "seekFwd30", "Shift+Right" }, { "seekBack30", "Shift+Left" },
        { "volUp", "Up" },      { "volDown", "Down" },
        { "mute", "M" },        { "fullscreen", "F" },
        { "speedDown", "[" },   { "speedUp", "]" },
        { "clipIn", "I" },      { "clipOut", "O" },       { "clipExport", "Ctrl+E" },
        { "open", "Ctrl+O" },   { "settings", "Ctrl+," }, { "perf", "F3" },
        { "url", "Ctrl+U" },    { "prev", "PgUp" },       { "next", "PgDown" },
        { "frameFwd", "." },    { "frameBack", "," },     { "snapshot", "S" },
    };
    return kDefaults;
}

// Main.qml 里写死的固定 Shortcut（不可改键）：action 序列不得与它们碰撞
inline const QStringList& fixedHotkeySequences()
{
    static const QStringList kFixed = {
        QStringLiteral("Ctrl+L"),    // A-B 循环
        QStringLiteral("Ctrl+B"),    // 书签
        QStringLiteral("Ctrl+P"),    // 画中画
        QStringLiteral("F1"),        // 快捷键提示卡
        QStringLiteral("F4"),        // 视频信息面板
        QStringLiteral("Alt+Left"),  // 上一章
        QStringLiteral("Alt+Right"), // 下一章
        QStringLiteral("Esc"),       // 退出全屏（非全屏时也吞键，绑上去会被遮蔽）
    };
    return kFixed;
}

// 给 action 设 sequence 前调用：返回占用者描述（另一个 action 名 / "固定快捷键 X"）；
// 空串 = 可用。命中规则：
//   - 其他 action 的**生效键位** = 用户改过的值，没有则取默认值；
//   - Main.qml 的固定快捷键。
// 大小写不敏感（QML 的 sequence 字符串比较同口径）；action 自己原来绑的键不算冲突。
inline QString hotkeyConflict(const QString& action, const QString& sequence,
                              const QHash<QString, QString>& defaults,
                              const QHash<QString, QString>& custom)
{
    const QString seq = sequence.trimmed();
    if (seq.isEmpty())
        return {};
    for (auto it = defaults.cbegin(); it != defaults.cend(); ++it) {
        if (it.key() == action)
            continue;
        const QString effective = custom.value(it.key(), it.value());
        if (!effective.isEmpty() && effective.compare(seq, Qt::CaseInsensitive) == 0)
            return it.key();
    }
    for (const QString& fixed : fixedHotkeySequences()) {
        if (fixed.compare(seq, Qt::CaseInsensitive) == 0)
            return QStringLiteral("固定快捷键 %1").arg(fixed);
    }
    return {};
}

} // namespace wp