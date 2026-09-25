pragma Singleton
// R40：轻量国际化——Qt 开发包未带 LinguistTools（lupdate/lrelease 缺失），
// 官方 .ts 工作流不可用，降级为字典表方案：en=true 走英文映射，否则用源串（中文）。
// qsTr 仍保留在源码里（将来迁回 Qt Linguist 时零成本）。
import QtQuick

QtObject {
    property bool en: false
    property var externalMap: ({})

    // 中→英映射；未收录的串原样返回（渐进翻译）。
    // R61：外部语言包优先——lang/en.json 覆盖内置字典（用户可自改/自译，免重编译）
    function tr(zh) {
        if (!en)
            return zh
        return externalMap[zh] || map[zh] || zh
    }

    // R61：读 <exe目录>/lang/en.json（xhr file:// 同源）合并进 externalMap；
    // 文件不存在/JSON 非法 = 静默用内置字典（外部包是可选项，不是必需品）。
    // 同步 xhr 在 UI 线程只读一个小文件可接受（语言切换是低频操作）
    function loadExternal(dir) {
        const req = new XMLHttpRequest()
        req.open("GET", "file:///" + encodeURI(dir.replace(/\\/g, "/")) + "/lang/en.json", false)
        req.send(null)
        if (req.status !== 200 && req.status !== 0)
            return false
        try {
            externalMap = JSON.parse(req.responseText)
            return true
        } catch (e) {
            console.warn("[lang] en.json 解析失败，使用内置字典:", e)
            return false
        }
    }

    readonly property var map: ({
        // 通用
        "确定": "OK", "取消": "Cancel", "关闭": "Close", "清空": "Clear all",
        "打开视频开始播放\n拖拽文件进窗口 / Ctrl+O 打开文件":
            "Open a video to start\nDrag files here / Ctrl+O to open",
        // 控制栏
        "播放/暂停": "Play/Pause", "上一集": "Previous", "下一集": "Next",
        "音轨": "Audio", "字幕轨": "Subtitles", "章节": "Chapters",
        "全屏": "Fullscreen", "设置": "Settings",
        // 设置页
        "关于": "About", "播放": "Playback", "画面": "Video", "键位": "Hotkeys",
        "字幕": "Subtitles", "弹幕显示": "Danmaku", "音频输出": "Audio Output",
        "弹弹play（弹幕匹配）": "DanDanPlay (danmaku match)",
        "亮色主题": "Light theme", "强调色": "Accent",
        "硬件加速解码（D3D11VA，换片后生效）":
            "Hardware decoding (D3D11VA, applies after reopen)",
        "播放列表循环": "Loop playlist",
        "启动时检查更新": "Check updates at startup",
        "亮度": "Brightness", "对比度": "Contrast", "饱和度": "Saturation", "色温": "Temperature",
        "字号": "Size", "延迟": "Delay",
        "恢复默认键位": "Reset hotkeys", "改": "Edit",
        "windows-player 1.0.0 — 自研内核(C++/FFmpeg/SDL2) + Qt QML 界面":
            "windows-player 1.0.0 — self-built core (C++/FFmpeg/SDL2) + Qt QML UI",
        // 播放列表/媒体库
        "清空最近记录": "Clear recent",
        "选择视频文件夹": "Choose a video folder",
        "已截图：%1": "Screenshot saved: %1", "截图失败": "Screenshot failed",
        "字幕已加载": "Subtitle loaded",
    })
}
