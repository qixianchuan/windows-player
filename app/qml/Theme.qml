pragma Singleton
// R39：主题单例——亮/暗 + 强调色，运行时热切。
// QML 单例由 qt_add_qml_module 自动注册（QML_ELEMENT + pragma Singleton），
// 消费方直接 import "player" 后用 Theme.xxx。
import QtQuick

QtObject {
    id: theme

    // ---- 模式：false=暗（默认），true=亮 ----
    property bool light: false

    // ---- 强调色（暗色默认 #7ec3f0，与既有视觉一致）----
    property color accent: light ? "#2a6db5" : "#7ec3f0"

    // ---- 基础表面 ----
    readonly property color bg:        light ? "#f4f4f4" : "#141414"
    readonly property color surface:   light ? "#ffffff" : "#1a1a1a"
    readonly property color surface2:  light ? "#e8e8e8" : "#242424"
    readonly property color surfaceHi: light ? "#d0e4f5" : "#2d4a63" // 选中/当前项
    readonly property color barBg:     light ? "#e6ffffff" : "#c8181818" // 控制栏（带 alpha）

    // ---- 文本 ----
    readonly property color text:      light ? "#222222" : "#bbbbbb"
    readonly property color textBright: light ? "#000000" : "#eeeeee"
    readonly property color textDim:   light ? "#888888" : "#888888"

    // ---- 功能色（两模式通用）----
    readonly property color warn:   "#ffd479"
    readonly property color error:  "#ff6b6b"
    readonly property color ok:     "#7ee787"
    readonly property color danmakuBg: "#b0202d4a"
}
