import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
// 不再 import player 取 Theme/Lang 单例：Qt 6.8.3 + 本机构建下 pragma Singleton
// 的属性读取返回 undefined、JS 函数不可用（整屏 70+ 处配色绑定失效）。
// Theme 已下沉为 C++ context property（src/bridge/Theme.h，main.cpp 注入），
// 直接以标识符 Theme 访问，用法与原单例一致

ApplicationWindow {
    id: root
    // R39：主题 ← controller 持久化状态（syncTheme 在 root 的 Component.onCompleted
    // 里调用——QML 不允许重复定义 onCompleted，见 PITFALLS §10.4）。
    // Theme 是 C++ context property（src/bridge/Theme.h），QML 单例在本环境不可用
    function syncTheme() {
        Theme.light = controller.themeLight
        if (controller.accentColor !== "")
            Theme.accent = controller.accentColor
    }
    Connections {
        target: controller
        function onThemeChanged() { root.syncTheme() }
        function onLangChanged() { root.syncTheme() } // R40
    }
    width: 960
    height: 600
    visible: true
    title: root.windowTitle
    color: Theme.bg

    // controller（PlayerController）由 main.cpp 以上下文属性注入

    // ---- R1：全屏与控制栏自动隐藏状态 ----
    property bool controlsVisible: true
    property int savedWidth: 960
    property int savedHeight: 600
    property real lastVolume: 0.5 // 静音恢复点
    // ---- R38：画中画（mini 模式）——主窗口变身：置顶 + 缩小 16:9 + 精简控制。
    // 与 R21 单实例兼容：同实例内变换主窗口 flags，不开第二窗口（VideoRhiItem
    // 已被 attachRhiItem 独占，第二窗口拿不到渲染项）
    property bool pipMode: false
    property int pipSavedX: 0
    property int pipSavedY: 0
    property int pipSavedW: 960
    property int pipSavedH: 600
    // 引擎 teardown 守卫：QML 树销毁期间，动态创建的弹幕 item 也会依次触发
    // Component.onDestruction。它们的 JS 闭包仍持有 danmakuLayer 的引用，而该对象
    // 可能已被销毁——此时 `danmakuLayer.activeCount -= 1` 会写到已释放的 QML 对象
    // 内存上，表现为退出期堆损坏。标志由 C++ 侧在销毁 engine **之前**置位
    // （比 onClosing 可靠：引擎也可能在非窗口关闭路径被销毁）
    readonly property bool tearingDown: controller.tearingDown

    // 恢复窗口位置（R88）。原先只调用 root.setPosition 而该函数从未定义，
    // 运行时抛 "Property 'setPosition' ... is not a function"，并中断
    // Component.onCompleted 后续语句（含命令行启动文件的自动 open）
    function setPosition(px, py) {
        x = px
        y = py
    }

    // ---- R50：画面手势（缩放/平移/旋转）——状态存 root，transform 挂两路渲染项 ----
    property real videoZoom: 1.0   // 1~5
    property point videoPan: Qt.point(0, 0)
    property real videoRot: 0.0    // 度
    property string rotLoadedFor: "" // R82：已恢复旋转记忆的文件（换片检测；空=未恢复）
    property bool videoTransformed: videoZoom !== 1.0 || videoRot !== 0.0
            || videoPan.x !== 0 || videoPan.y !== 0
    function resetVideoTransform() {
        videoZoom = 1.0
        videoPan = Qt.point(0, 0)
        videoRot = 0.0
        // R82：复位 = 转正，按片记忆同步清掉（saveRot 对 <0.5° 删键）
        if (rotLoadedFor !== "")
            controller.saveRot(rotLoadedFor, 0)
    }

    function togglePip() {
        if (!pipMode) {
            pipSavedX = x; pipSavedY = y; pipSavedW = width; pipSavedH = height
            pipMode = true
            flags = flags | Qt.WindowStaysOnTopHint | Qt.FramelessWindowHint
            const w = 480
            width = w
            height = Math.round(w * 9 / 16) + 44 // 视频区 + 精简控制条
            x = Screen.width - width - 24
            y = Screen.height - height - 48
        } else {
            pipMode = false
            flags = flags & ~(Qt.WindowStaysOnTopHint | Qt.FramelessWindowHint)
            x = pipSavedX; y = pipSavedY; width = pipSavedW; height = pipSavedH
        }
    }

    function toggleFullscreen() {
        if (visibility === Window.FullScreen) {
            visibility = Window.Windowed
            width = savedWidth
            height = savedHeight
        } else {
            savedWidth = width
            savedHeight = height
            visibility = Window.FullScreen
        }
        controlsVisible = true
        hideTimer.restart()
    }

    function seekBy(delta) {
        if (!controller.playing) return
        const target = Math.max(0, Math.min(controller.duration, controller.position + delta))
        controller.seek(target)
    }

    function stepVolume(delta) {
        volumeBar.value = Math.max(0, Math.min(1, volumeBar.value + delta))
        controller.setVolume(volumeBar.value)
    }

    function toggleMute() {
        if (volumeBar.value > 0) {
            lastVolume = volumeBar.value
            volumeBar.value = 0
        } else {
            volumeBar.value = lastVolume > 0 ? lastVolume : 0.5
        }
        controller.setVolume(volumeBar.value)
    }

    function stepSpeed(delta) {
        const s = Math.max(0.25, Math.min(4, Math.round((lastSpeed + delta) * 100) / 100))
        lastSpeed = s
        controller.setSpeed(s)
    }
    property real lastSpeed: 1.0

    // R27：供自动化钩子（WP_SETTINGS=1）打开设置对话框的入口。
    // 设置页分组变多后需要能自动截图核对布局，否则"最下面那组点不到"这类问题只能靠手点发现
    function openSettings() { settingsDialog.open() }

    // ---- R2：持久化（真相源在 PlayerController；QML 只同步 UI 值）----
    // 窗口尺寸变化同步给 controller，saveAllState 时统一落盘
    onWidthChanged: controller.setWindowSize(width, height)
    onHeightChanged: controller.setWindowSize(width, height)
    // R88：关窗时机存位置——用 onClosing（拖动中途会频繁触发 x/y 变化，只在关窗落一次盘）
    onClosing: controller.saveWinPos(x, y, Screen.name)

    // 续播提示（C++ open 完成跳转后发 resumedAt 信号）
    Timer {
        id: resumeTipTimer
        interval: 2500
        onTriggered: resumeTip.visible = false
    }
    Label {
        id: resumeTip
        property string tip: ""
        function show(text) {
            tip = text
            visible = true
            resumeTipTimer.restart()
        }
        function fmtTime(s) {
            s = Math.floor(s)
            var m = Math.floor(s / 60), sec = s % 60
            return (m < 10 ? "0" : "") + m + ":" + (sec < 10 ? "0" : "") + sec
        }
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.margins: 12
        visible: false
        color: "#cde8ff"
        text: tip
        background: Rectangle { color: Theme.danmakuBg; radius: 4 }
        padding: 6
        font.pixelSize: 12
    }
    Connections {
        target: controller
        function onResumedAt(sec) {
            resumeTip.show(qsTr("已从上次位置继续：") + resumeTip.fmtTime(sec))
        }
    }

    // R2：拖拽文件/文件夹进窗口（续播/最近/位置记录都在 C++ open 内）
    DropArea {
        anchors.fill: parent
        onDropped: (drop) => {
            if (!drop.hasUrls) return
            // toLocalFile 自带 percent 解码：手工剥 file:/// 前缀会让含空格/中文（%XX）路径查无此人
            const paths = drop.urls.map(u => u.toLocalFile()).filter(p => p !== "")
            const exts = [".mp4", ".mkv", ".avi", ".mov", ".webm", ".flv", ".ts"]
            if (paths.length === 1) {
                // R3：拖入手动加载字幕；R31：扩展到 ass/ssa（特效字幕）
                const subExts = [".srt", ".ass", ".ssa"]
                if (subExts.some(e => paths[0].toLowerCase().endsWith(e))) {
                    if (controller.loadSubtitle(paths[0]))
                        resumeTip.show(qsTr("字幕已加载"))
                    return
                }
                const files = controller.lsDir(paths[0], exts)
                if (files.length > 0) { // 拖入的是文件夹
                    // 第八轮 review：整目录入列后**立刻播第一集**。原实现只 addToPlaylist，
                    // 而 C++ 侧的"自动播第 0 项"判据是 `current_ < 0 && currentPath_.isEmpty()`——
                    // 已经有片在播时两者都不成立，于是拖文件夹进来什么都不发生。
                    // 顺带补上 R32 的文件夹监视（此前只有 FolderDialog 分支调 watchFolder）。
                    controller.clearPlaylist()
                    controller.open(files[0])
                    controller.addToPlaylist(files.slice(1))
                    controller.watchFolder(paths[0])
                    playlistDrawer.visible = true
                    return
                }
                controller.open(paths[0])
            } else if (paths.length > 1) {
                // 第八轮 review：多选走"首个 open + 其余入列"，与单实例转发的口径一致。
                // 原实现 clearPlaylist + addToPlaylist，C++ 侧因 current_ 已为 -1 且
                // currentPath_ 非空而拒绝自动播放 → 多选打开"什么都不播"。
                controller.clearPlaylist()
                controller.open(paths[0])
                controller.addToPlaylist(paths.slice(1))
                playlistDrawer.visible = true
            }
        }
    }

    Component.onCompleted: {
        volumeBar.value = controller.initialVolume
        lastSpeed = controller.initialSpeed
        refreshHotkeys() // R35：键位表初始加载
        syncTheme() // R39：主题初始同步
        if (controller.initialWidth > 0) {
            width = controller.initialWidth
            height = controller.initialHeight
        }
        // R88：窗口位置按屏记忆——NaN = 无有效记录（屏已拔/坐标越界/首次），
        // 保持系统默认定位不硬设
        const sp = controller.savedWinPos()
        if (!isNaN(sp.x))
            root.setPosition(sp.x, sp.y)
        controller.attachRhiItem(rhiVideo) // R5：GPU 渲染 item 交给 controller 喂帧
        // 命令行传入视频路径时启动即播放（无人值守验证用；
        // 续播/最近列表由 C++ open 内部处理）
        if (startupFile && startupFile !== "") {
            controller.open(startupFile)
            // H5r5：资源管理器多选打开时 main.cpp 已把全部路径放入 startupFiles，
            // 此前只读了首个——其余静默丢弃（与单实例转发口径不一致）
            if (startupFiles && startupFiles.length > 1)
                controller.addToPlaylist(startupFiles.slice(1))
        }
    }

    // 窗口标题：文件名 + 播放位置（titleTick 每秒驱动一次重求值，
    // 不直接依赖 position——那会每帧 SetWindowText）
    property int titleTick: 0
    Timer {
        interval: 1000
        repeat: true
        running: controller.playing
        onTriggered: root.titleTick++
    }
    property string windowTitle: {
        var _tick = root.titleTick // 强制依赖 tick（每秒重求值）
        if (!controller.playing) return qsTr("windows-player")
        function fmt(s) {
            s = Math.max(0, Math.floor(s))
            var h = Math.floor(s / 3600), m = Math.floor(s % 3600 / 60), sec = s % 60
            var mm = (m < 10 ? "0" : "") + m, ss = (sec < 10 ? "0" : "") + sec
            return h > 0 ? h + ":" + mm + ":" + ss : mm + ":" + ss
        }
        var base = controller.currentTitle + "  [" + fmt(controller.position) + "/" + fmt(controller.duration) + "]"
        return base + (visibility === Window.FullScreen ? "  —  全屏" : "")
    }

    // 控制栏自动隐藏：播放中 3s 无操作淡出；暂停/未播放时常显
    Timer {
        id: hideTimer
        interval: 3000
        onTriggered: if (controller.playing && !controller.paused) root.controlsVisible = false
    }

    // ---- R38：PiP 顶条（mini 模式专属）：无边框窗口的标题/拖动/还原 ----
    Rectangle {
        visible: root.pipMode
        width: parent.width; height: 32
        color: "#aa181818"
        z: 50
        MouseArea {
            anchors.fill: parent
            property point pressPos
            onPressed: (m) => pressPos = Qt.point(m.x, m.y)
            onPositionChanged: (m) => {
                if (pressed) {
                    root.x += m.x - pressPos.x
                    root.y += m.y - pressPos.y
                }
            }
            onDoubleClicked: root.togglePip()
        }
        Label {
            anchors.left: parent.left; anchors.leftMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width - 60
            color: Theme.text; font.pixelSize: 11
            elide: Text.ElideMiddle
            // 用 currentTitle 而非 currentFileName——后者不是 controller 的属性，
            // 绑定到 undefined 会让标题栏空白并报 "Unable to assign [undefined] to QString"
            text: controller.currentTitle
        }
        Button {
            anchors.right: parent.right; anchors.rightMargin: 4
            anchors.verticalCenter: parent.verticalCenter
            flat: true; width: 36; height: 26
            text: qsTr("⧉")
            ToolTip.visible: hovered
            ToolTip.text: qsTr("还原窗口")
            onClicked: root.togglePip()
        }
    }

    Connections {
        target: controller
        function onStateChanged() {
            if (!controller.playing || controller.paused) {
                root.controlsVisible = true
                hideTimer.stop()
            } else {
                hideTimer.restart()
            }
        }
    }

    // 命令行传入视频路径时启动即播放（无人值守验证用）；
    // 启动恢复逻辑（设置/续播）见上方 R2 的 Component.onCompleted

    Item {
        id: videoStage // R30：截图抓取对象——整个视频区（GPU 层/字幕层/弹幕层一并入图）
        anchors.fill: parent

        // R35：捕获态下的按键拦截。优先级高于 Shortcut —— keysBlocked 打开时
        // 所有 Shortcut 已禁用，改键面板因此安全地独占按键。
        //
        // 注意：原先这段 Keys.onPressed 挂在 ApplicationWindow 上，而
        // ApplicationWindow 不是 Item —— Keys 是 Item 的附加属性，附着必然失败
        // （引擎报 "Could not attach Keys property ... is not an Item" 后静默跳过）。
        // 结果是快捷键录制功能整体失效：点"改"进入捕获态后按键没有任何回传路径。
        // Keys 必须挂在真正的 Item 上，故移到铺满窗口的 videoStage。
        focus: true
        Keys.onPressed: (e) => {
            if (controller.hotkeyKeyEvent(e.key, e.modifiers & Qt.ControlModifier,
                                          e.modifiers & Qt.ShiftModifier, e.modifiers & Qt.AltModifier))
                e.accepted = true
        }

        // R5：GPU YUV 渲染路径（YUV420P 内容走这里，跳过 CPU swscale）
    VideoRhiItem {
        id: rhiVideo
        visible: controller.renderMode === 1 && frameHeight > 0
            // R72：显示比例几何——0=适应源 / 1=16:9 / 2=4:3（drawAspect 取对应比例）；
            // 3=拉伸填满。几何层实现，R50 手势在 transform 层（几何之后应用），两层互不冲突
            readonly property real srcAspect: frameWidth > 0 && frameHeight > 0 ? frameWidth / frameHeight : 0
            readonly property real drawAspect: controller.aspectMode === 1 ? 16 / 9
                                             : controller.aspectMode === 2 ? 4 / 3
                                             : srcAspect
            width: frameWidth > 0
                   ? (controller.aspectMode === 3 ? parent.width
                      : Math.min(parent.width, parent.height * drawAspect))
                   : 0
            height: frameWidth > 0
                    ? (controller.aspectMode === 3 ? parent.height : width / drawAspect)
                    : 0
            // R50：手势变换（与 videoFrame 共用一组状态；origin 取项中心）
            transform: [
                Scale {
                    xScale: root.videoZoom; yScale: root.videoZoom
                    origin.x: rhiVideo.width / 2; origin.y: rhiVideo.height / 2
                },
                Rotation {
                    angle: root.videoRot
                    origin.x: rhiVideo.width / 2; origin.y: rhiVideo.height / 2
                },
                Translate { x: root.videoPan.x; y: root.videoPan.y }
            ]
        }

        // 视频画面（RGB 兜底路径）：frameReady 时轮换 requestId 触发重新取图
        Image {
            id: videoFrame
            anchors.centerIn: parent
            visible: controller.renderMode === 0 && source !== ""
            // R50：手势变换（与 rhiVideo 共用一组状态；origin 取项中心）
            transform: [
                Scale {
                    xScale: root.videoZoom; yScale: root.videoZoom
                    origin.x: videoFrame.width / 2; origin.y: videoFrame.height / 2
                },
                Rotation {
                    angle: root.videoRot
                    origin.x: videoFrame.width / 2; origin.y: videoFrame.height / 2
                },
                Translate { x: root.videoPan.x; y: root.videoPan.y }
            ]
            // 注意：不能用 sourceSize（那是输入属性，默认 0x0），
            // 图片实际尺寸在 implicitWidth/implicitHeight 里
            // R72：显示比例几何（与 rhiVideo 同构——srcAspect 取 implicit 尺寸）
            readonly property real srcAspect: implicitWidth > 0 && implicitHeight > 0 ? implicitWidth / implicitHeight : 0
            readonly property real drawAspect: controller.aspectMode === 1 ? 16 / 9
                                             : controller.aspectMode === 2 ? 4 / 3
                                             : srcAspect
            width: implicitWidth > 0
                   ? (controller.aspectMode === 3 ? parent.width
                      : Math.min(parent.width, parent.height * drawAspect))
                   : 0
            height: implicitWidth > 0
                    ? (controller.aspectMode === 3 ? parent.height : width / drawAspect)
                    : 0
            cache: false
                source: controller.playing && frameTick > 0
                        ? "image://videoframes/frame?" + frameTick
                        : ""

            property int frameTick: 0
            Connections {
                // controller 是 main.cpp 注入的上下文属性，必须裸名引用；
                // 写成 root.controller 会解析成 undefined（黑屏根因）
                target: controller
                function onFrameReady() { videoFrame.frameTick++ }
            }
        }

        Label {
            anchors.centerIn: parent
            visible: !controller.playing
            text: qsTr("打开视频开始播放\n拖拽文件进窗口 / Ctrl+O 打开文件")
            horizontalAlignment: Text.AlignHCenter
            color: Theme.textDim
            font.pixelSize: 16
        }

        // R20：性能叠加层（F3 切换，左上角）
        Rectangle {
            id: perfOverlay
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.margins: 8
            width: perfText.implicitWidth + 16
            height: perfText.implicitHeight + 12
            radius: 4
            visible: false
            color: "#B0000000"

            Text {
                id: perfText
                anchors.centerIn: parent
                color: Theme.ok
                font.family: "Consolas"
                font.pixelSize: 11
                text: ""
            }
            // 第八轮 review：删掉原来的"自赋值 Timer"（`perfText.text = perfText.text`，自引用绑定环，
            // 既取不到新值又让 QML 反复重算）。只留这根真正取数的定时器；
            // 打开面板时立即填一次，不必等第一个 500ms 窗口（那时候是空框）。
            Connections {
                target: perfOverlay
                function onVisibleChanged() { if (perfOverlay.visible) perfTimer2.restart() }
            }
            Timer {
                id: perfTimer2
                interval: 500
                repeat: true
                running: perfOverlay.visible
                triggeredOnStart: true
                onTriggered: perfText.text = controller.perfText()
            }
        }
        // R48：视频信息面板（F4）——静态流信息，打开时取一次即可（播放中不变）
        // 用 Rectangle 而非 Frame：Frame（Fusion 风格的 Pane）既没有 color 也没有
        // radius 属性，写上去会让整个 QML 模块加载失败
        //（"Cannot assign to non-existent property"，表现为启动即退、rootObjects 为空）。
        // 本面板只是个半透明圆角底衬，Rectangle 才是对的容器（悬浮控制栏 L756 用
        // Frame 是因为它需要 Pane 的 background/padding 结构，那里写法正确）
        Rectangle {
            id: infoOverlay
            anchors.top: parent.top
            anchors.right: parent.right // F3 性能面板在左上，信息面板放右上互不遮挡
            anchors.margins: 8
            width: infoText.implicitWidth + 16
            height: infoText.implicitHeight + 12
            radius: 4
            visible: false
            color: "#B0000000"

            Text {
                id: infoText
                anchors.centerIn: parent
                color: Theme.ok
                font.family: "Consolas"
                font.pixelSize: 11
                text: ""
            }
            // 打开瞬间取数（静态信息不需要定时刷新；换片后下次打开自然更新）
            Connections {
                target: infoOverlay
                function onVisibleChanged() { if (infoOverlay.visible) infoText.text = controller.infoText() }
            }
        }
        // 弹幕层（R19 起，R26 重写）
        // 三个轨道池分开管：滚动 / 顶部固定 / 底部固定。模式分类在 C++ 侧完成
        // （`DanmakuFilter::classify`），信号里传的就是分类值：0=滚动 1=顶部 2=底部，
        // 与 core::DanmakuMode 一致 —— QML 不重复实现这套约定。
        // 旧实现只有一个滚动池、固定 4 条轨道、且轨道要占满 9.2 秒才释放，
        // 实际同屏最多 4 条（这就是它看起来"弹幕很稀"的原因）。
        // R69：音频频谱条（视频区底部装饰层）——Canvas 以 50ms 轮询 controller.spectrumBands()
        // （C++ 侧已完成 attack 即时/decay 0.82 平滑，QML 只画不缓存）；FFT 在音频回调线程，
        // 轮询只是读 16 个原子 float，零锁。开关 spectrumEnabled 持久化、默认关
        Canvas {
            id: spectrumCanvas
            anchors.bottom: parent.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            height: Math.min(64, Math.max(20, parent.height * 0.1))
            visible: controller.spectrumEnabled
            opacity: 0.75
            onPaint: {
                const ctx = getContext("2d")
                ctx.clearRect(0, 0, width, height)
                const b = controller.spectrumBands()
                const n = b.length
                if (n === 0) return
                const gap = 2
                const bw = (width - gap * (n - 1)) / n
                // Canvas 2D 的 addColorStop 只接受 CSS 颜色字符串（"#rrggbb" /
                // "rgba(...)"）。QML 的 color 值与 Qt.lighter() 的返回值在这里
                // 都不被接受（报 "parameter color is not a valid color string"），
                // 所以自行按分量解析十六进制并做提亮，纯字符串拼接输出
                function toCss(c) {
                    const h = parseInt(("" + c).replace("#", ""), 16)
                    const r = Math.min(255, (h >> 16) & 255)
                    const g = Math.min(255, (h >> 8) & 255)
                    const bl = Math.min(255, h & 255)
                    return "#" + ((1 << 24) + (r << 16) + (g << 8) + bl).toString(16).slice(1)
                }
                const c0 = toCss(Theme.accent)
                const lighter = toCss(Theme.accent)
                const hl = parseInt(lighter.slice(1), 16)
                const c1 = "#" + ((1 << 24)
                    + (Math.min(255, ((hl >> 16) & 255) * 1.6 | 0) << 16)
                    + (Math.min(255, ((hl >> 8) & 255) * 1.6 | 0) << 8)
                    + (Math.min(255, (hl & 255) * 1.6 | 0))).toString(16).slice(1)
                for (let i = 0; i < n; ++i) {
                    const v = Math.max(0.04, b[i]) // 基线：全静音时留一点可见底线
                    const h = v * (height - 2)
                    const grad = ctx.createLinearGradient(0, height, 0, height - h)
                    grad.addColorStop(0, c0)
                    grad.addColorStop(1, c1)
                    ctx.fillStyle = grad
                    ctx.fillRect(i * (bw + gap), height - h, bw, h)
                }
            }
            Timer {
                interval: 50; repeat: true; running: spectrumCanvas.visible
                onTriggered: spectrumCanvas.requestPaint()
            }
        }
        Item {
            id: danmakuLayer
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right

            // 字号随设置缩放；行高由字号推导，轨道数再由可用高度算出
            readonly property int baseFont: Math.max(10, Math.round(20 * controller.danmakuScale))
            readonly property int lineH: Math.round(baseFont * 1.6)
            readonly property int scrollDuration: 9000

            // 显示区域：占视频区高度的百分比；勾选"避让字幕"时再给底部字幕留出空间
            height: {
                const want = Math.round(parent.height * controller.danmakuAreaPercent / 100)
                if (!controller.danmakuAvoidSubtitle)
                    return Math.max(lineH, want)
                // 字幕在底部：留出"字幕字号 × 2 + 上下留白"（与 subtitleBox 同一口径）
                const subFont = Math.max(12, root.height * 0.032 * controller.subtitleScale)
                const reserve = Math.round(subFont * 2 + 40)
                return Math.max(lineH, Math.min(want, parent.height - reserve))
            }
            visible: controller.danmakuEnabled
            clip: true

            readonly property int trackCount: Math.max(1, Math.floor(height / lineH))
            // 顶部/底部固定弹幕**各占四分之一**轨道数，分别从自己的方向数起。
            // 若两池都用 trackCount，顶部池（从 y=0 往下数）与底部池（从 y=height 往上数）
            // 会在中段交叉 —— 表现为"顶部弹幕出现在屏幕下半部"。
            readonly property int fixedTrackCount: Math.max(1, Math.floor(trackCount / 4))

            // 每个轨道的"可再用时刻"（Date.now() 毫秒时间戳）
            property var scrollFreeAt: []
            property var topFreeAt: []
            property var bottomFreeAt: []
            property int activeCount: 0

            function rebuildTracks() {
                const s = []
                for (let i = 0; i < trackCount; ++i) s.push(0)
                scrollFreeAt = s
                const f = []
                for (let i = 0; i < fixedTrackCount; ++i) f.push(0)
                topFreeAt = f
                bottomFreeAt = f.slice()
            }
            onTrackCountChanged: rebuildTracks()
            Component.onCompleted: rebuildTracks()

            function pickFree(pool) {
                const t = Date.now()
                for (let i = 0; i < pool.length; ++i)
                    if (pool[i] <= t) return i
                return -1
            }

            // 估算弹幕文本宽度：CJK 按一个全宽、其余按半宽。不能一律用
            // length * fontSize * 0.6 —— 中文弹幕会被低估 30%+，轨道于是过早复用、
            // 同一行里相邻弹幕贴在一起甚至压字
            function estimateWidth(t) {
                let w = 0
                for (let i = 0; i < t.length; ++i)
                    w += (t.charCodeAt(i) > 0x2E80) ? baseFont : baseFont * 0.55
                return w
            }

            // mode: 0=滚动 1=顶部 2=底部
            function spawn(text, color, mode) {
                if (!controller.danmakuEnabled) return
                // 密度："同屏最大条数"设置项的直接含义
                if (activeCount >= controller.danmakuMaxOnScreen) return

                const isScroll = (mode === 0)
                const isTop = (mode === 1)
                const pool = isScroll ? scrollFreeAt : (isTop ? topFreeAt : bottomFreeAt)
                const slot = pickFree(pool)
                if (slot < 0) return // 该模式轨道全忙：丢弃而不排队，避免高密度下积压

                if (isScroll) {
                    const item = scrollComp.createObject(danmakuLayer, {
                        dmText: text, dmColor: color, dmY: 4 + slot * lineH
                    })
                    // 轨道占用到"这条完全进入屏幕"为止，而不是等它走完全程：
                    // 完全进入所需时间 = 自身宽度 / 速度，速度 = (屏宽 + 自身宽) / 时长
                    //   => 进入时间 = w * 时长 / (屏宽 + w)
                    // 注意这里必须用**本条自身**的宽度：每条动画的 duration 相同，
                    // 于是宽弹幕的自然速度更快；只有按各自宽度算，后放的才不会追尾前面的。
                    // 再留一个安全间距，避免刚好相接时抗锯齿边缘互相压字。
                    const gap = Math.max(24, baseFont * 1.2)
                    const w = Math.max(estimateWidth(text),
                                       (item ? item.implicitWidth : 0), 1) + gap
                    // 动画改成固定**速度**（v = 屏宽/时长，见 scrollComp 的 duration）后，
                    // "完全进入"所需时间就是 自身宽度 / v = w * 时长 / 屏宽
                    pool[slot] = Date.now() + Math.max(150, w * scrollDuration / Math.max(1, width))
                } else {
                    const y = isTop ? (4 + slot * lineH)
                                    : (height - lineH - 4 - slot * lineH)
                    fixedComp.createObject(danmakuLayer, {
                        dmText: text, dmColor: color, dmY: y
                    })
                    pool[slot] = Date.now() + 4000 // 固定弹幕停留时长
                }
                activeCount += 1 // 由各 item 的 Component.onDestruction 减回去
            }

            Component {
                id: scrollComp
                Text {
                    property string dmText
                    property int dmColor        // H3：必须用 int——声明成 color 时 toString(16) 会自带 '#'
                    property int dmY
                    x: danmakuLayer.width
                    y: dmY
                    text: dmText
                    color: "#" + dmColor.toString(16).padStart(6, "0") // int→"#rrggbb"
                    style: Text.Outline; styleColor: "#000"
                    font.pixelSize: danmakuLayer.baseFont
                    font.bold: true
                    opacity: controller.danmakuOpacity
                    // 固定**速度**而不是固定时长：时长固定时路程越宽（屏宽+自身宽）速度越快，
                    // 于是后放的宽弹幕会追上前面慢的窄弹幕，同轨道出现压字。
                    // 这里统一按 v = 屏宽/时长 换算各自的实际时长，间距就能一直保持不变。
                    readonly property int animMs:
                        Math.max(1000, Math.round(danmakuLayer.scrollDuration
                                                  * (danmakuLayer.width + width)
                                                  / Math.max(1, danmakuLayer.width)))
                    NumberAnimation on x {
                        from: danmakuLayer.width
                        to: -width
                        duration: animMs
                    }
                    Timer { interval: animMs + 200; running: true; onTriggered: destroy() }
                    // 销毁期守卫：tearingDown 时直接返回，不触碰可能已被释放的父对象
                    Component.onDestruction: if (!root.tearingDown) danmakuLayer.activeCount -= 1
                }
            }

            Component {
                id: fixedComp
                Text {
                    property string dmText
                    property int dmColor
                    property int dmY
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: dmY
                    // 固定弹幕压在滚动弹幕之上：滚动弹幕会穿过顶部/底部区域，
                    // 不给 z 的话两者互相遮挡、读不清
                    z: 2
                    text: dmText
                    color: "#" + dmColor.toString(16).padStart(6, "0")
                    style: Text.Outline; styleColor: "#000"
                    font.pixelSize: danmakuLayer.baseFont
                    font.bold: true
                    opacity: controller.danmakuOpacity
                    Timer { interval: 4000; running: true; onTriggered: destroy() }
                    Component.onDestruction: if (!root.tearingDown) danmakuLayer.activeCount -= 1
                }
            }

            Connections {
                target: controller
                function onDanmakuLine(text, color, mode) {
                    danmakuLayer.spawn(text, color, mode)
                }
            }
        }

        // 字幕层（R3）：半透明底 + 描边，位于视频区下部、控制栏上方
        // R25：GPU 特效字幕（libass）接管时隐藏本层。两层同时可见会把同一句话画两遍，
        // 且 libass 的字号/位置与这里的 QML 排版口径不同，看起来像重影。
        Rectangle {
            id: subtitleBox
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 80 + controller.subtitleOffsetY
            visible: controller.subtitleEnabled && controller.subtitleText !== ""
                     && !controller.subtitleGpuActive
            color: "#7a000000"
            radius: 4
            width: subtitleLabel.implicitWidth + 20
            height: subtitleLabel.implicitHeight + 8
            Text {
                id: subtitleLabel
                anchors.centerIn: parent
                text: controller.subtitleText
                color: "white"
                style: Text.Outline
                styleColor: "#000000"
                font.pixelSize: Math.max(12, root.height * 0.032 * controller.subtitleScale)
                horizontalAlignment: Text.AlignHCenter
            }
        }

        // 视频区输入层：鼠标移动唤醒控制栏、双击全屏、滚轮音量；
        // R47：右键弹出片段/动图菜单；R50：缩放态左键拖拽平移、双击复位
        MouseArea {
            id: videoMouse
            anchors.fill: parent
            hoverEnabled: true
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            property point panLast: Qt.point(-1, -1) // -1 = 非拖拽
            onPositionChanged: {
                root.controlsVisible = true
                hideTimer.restart()
                // R50：缩放/旋转态下按住左键拖拽 = 平移画面
                if (pressed && root.videoTransformed && panLast.x >= 0) {
                    root.videoPan = Qt.point(root.videoPan.x + x - panLast.x,
                                             root.videoPan.y + y - panLast.y)
                    panLast = Qt.point(x, y)
                }
            }
            onEntered: {
                root.controlsVisible = true
                hideTimer.restart()
            }
            onPressed: (m) => {
                if (m.button === Qt.LeftButton && root.videoTransformed)
                    panLast = Qt.point(m.x, m.y)
            }
            onReleased: (m) => { if (m.button === Qt.LeftButton) panLast = Qt.point(-1, -1) }
            onDoubleClicked: (m) => {
                if (m.button !== Qt.LeftButton) return
                // R50：画面已变换时双击复位手势，否则维持原全屏语义
                if (root.videoTransformed) root.resetVideoTransform()
                else root.toggleFullscreen()
            }
            onClicked: (m) => {
                if (m.button === Qt.RightButton) clipMenu.popup()
            }
        }
        WheelHandler {
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            onWheel: (ev) => {
                // R50：Ctrl+滚轮 = 缩放画面（无触屏时的模拟手势）；普通滚轮仍是音量
                if (ev.modifiers & Qt.ControlModifier) {
                    const f = ev.angleDelta.y > 0 ? 1.1 : 1 / 1.1
                    root.videoZoom = Math.max(1.0, Math.min(5.0, root.videoZoom * f))
                    if (root.videoZoom === 1.0) root.videoPan = Qt.point(0, 0) // 回到 1x 清平移
                } else {
                    root.stepVolume(ev.angleDelta.y > 0 ? 0.05 : -0.05)
                }
                root.controlsVisible = true
                hideTimer.restart()
            }
        }
        // R50：双指手势——缩放/旋转/平移（target:null 手动累积，避免整项被接管
        // 与 MouseArea 的单击/右键冲突；阈值内轻微旋转钳到 0 防止手抖歪斜）
        PinchHandler {
            target: null
            acceptedModifiers: Qt.NoModifier
            onScaleChanged: (ev) => {
                root.videoZoom = Math.max(1.0, Math.min(5.0, root.videoZoom * ev.scale))
            }
            onRotationChanged: (ev) => {
                const r = root.videoRot + ev.rotation
                root.videoRot = Math.abs(r) < 2 ? 0 : Math.max(-180, Math.min(180, r))
            }
            onTranslationChanged: (ev) => {
                if (root.videoZoom > 1.0) // 1x 时平移无意义（画面就是窗口大小）
                    root.videoPan = Qt.point(root.videoPan.x + ev.x, root.videoPan.y + ev.y)
            }
            // R82：手势松手 = 旋转定格，按片记忆落盘（rotation.json；双击复位走
            // resetVideoTransform 内的保存）
            onActiveChanged: if (!active && root.rotLoadedFor !== "")
                                 controller.saveRot(root.rotLoadedFor, root.videoRot)
        }

        // ---- 悬浮控制栏（R1：从 Column 底部布局改为 overlay，全屏/窗口共用） ----
        Frame {
            id: bar
            width: parent.width
            padding: 8
            anchors.bottom: parent.bottom
            enabled: root.controlsVisible && !root.pipMode // R38：PiP 下整条隐藏（顶条接管）
            opacity: root.controlsVisible && !root.pipMode ? 1 : 0
            visible: opacity > 0 // 隐藏时不参与命中测试
            Behavior on opacity { NumberAnimation { duration: 180 } }

            background: Rectangle {
                color: Theme.barBg
                // 顶部到按钮区稍微加深的纵向渐变，缓解硬边
                gradient: Gradient {
                    GradientStop { position: 0; color: "#00181818" }
                    GradientStop { position: 0.25; color: Theme.barBg }
                    GradientStop { position: 1; color: Theme.barBg }
                }
            }

            HoverHandler {
                onHoveredChanged: if (hovered) {
                    root.controlsVisible = true
                    hideTimer.restart()
                }
            }

            Column {
                width: parent.width
                spacing: 4

                // 进度条（M4）：拖动 seek；拖动中暂停跟随，松手跳转
                Slider {
                    id: seekBar
                    width: parent.width
                    enabled: controller.playing && controller.duration > 0
                    // H5：value 不再自引用绑定（旧写法 `dragging ? value : ...` 读自身会触发 binding-loop
                    // 被停用，且松手后按尚未生效的异步 seek 旧位置回跳）。改用外部 Binding + 短暂保持
                    value: 0
                    property bool holding: false
                    // R36：悬停预览——悬停/拖动位置的时间点与缩略图
                    property real hoverFrac: -1 // -1 = 无悬停
                    onHoverFracChanged: {
                        // currentFilePath 是 Q_INVOKABLE 方法不是属性：漏括号拿到的是函数对象，
                        // 守卫永真且传参变空串，预览静默失效
                        // 第七轮 review：原条件多一个 playlist.length > 0 —— 双击/拖入/Ctrl+O 单开文件时
                        // playlist 为空，缩略图永远不出现（requestPreview 只需要路径与时间）
                        if (hoverFrac >= 0 && controller.currentFilePath() !== "")
                            previewImage.source = controller.requestPreview(controller.currentFilePath(), hoverFrac * controller.duration) || ""
                    }
                    HoverHandler {
                        id: seekHover
                        onPointChanged: seekBar.hoverFrac = point.position.x / seekBar.width
                        onHoveredChanged: if (!hovered) seekBar.hoverFrac = -1
                    }
                    // R36：悬停弹层——缩略图 + 时间，跟随悬停点（越界自动翻转）
                    Rectangle {
                        id: previewPopup
                        visible: seekBar.hoverFrac >= 0 && (previewImage.status === Image.Ready || previewTip.visible)
                        width: 176; height: 132
                        x: Math.max(0, Math.min(seekBar.width - width,
                             seekBar.hoverFrac * seekBar.width - width / 2))
                        y: -height - 8
                        color: "#181818"
                        border.color: "#3a5a78"
                        radius: 4
                        Image {
                            id: previewImage
                            anchors.fill: parent
                            anchors.margins: 2
                            fillMode: Image.PreserveAspectFit
                            cache: false
                            asynchronous: true
                        }
                        Label {
                            id: previewTip
                            visible: previewImage.status !== Image.Ready
                            anchors.centerIn: parent
                            color: Theme.textDim; font.pixelSize: 11
                            text: seekBar.hoverFrac >= 0 ? resumeTip.fmtTime(seekBar.hoverFrac * controller.duration) : ""
                        }
                        // 时间戳常驻底部
                        Label {
                            visible: previewImage.status === Image.Ready
                            anchors.horizontalCenter: parent.horizontalCenter
                            anchors.bottom: parent.bottom
                            anchors.bottomMargin: 2
                            color: Theme.textBright; font.pixelSize: 11
                            text: seekBar.hoverFrac >= 0 ? resumeTip.fmtTime(seekBar.hoverFrac * controller.duration) : ""
                        }
                    }
                    // 预览抽好时刷新图（tick 变化 → 重查缓存路径）
                    Connections {
                        target: controller
                        function onPreviewTickChanged() {
                            if (seekBar.hoverFrac >= 0 && controller.currentFilePath() !== "")
                                previewImage.source = controller.requestPreview(
                                    controller.currentFilePath(), seekBar.hoverFrac * controller.duration) || ""
                        }
                    }
                    onMoved: if (!pressed) controller.seek(value * controller.duration)
                    onPressedChanged: {
                        if (pressed) {
                            holding = false
                        } else if (controller.duration > 0) {
                            controller.seek(value * controller.duration)
                            holding = true; seekHoldTimer.restart()
                        }
                    }
                    Binding {
                        target: seekBar
                        property: "value"
                        value: controller.duration > 0
                               ? Math.min(1, Math.max(0, controller.position / controller.duration)) : 0
                        when: !seekBar.pressed && !seekBar.holding
                        restoreMode: Binding.RestoreValue
                    }
                    Timer {
                        id: seekHoldTimer
                        interval: 800
                        onTriggered: seekBar.holding = false
                    }

                    background: Rectangle {
                        x: seekBar.leftPadding
                        y: seekBar.topPadding + seekBar.availableHeight / 2 - height / 2
                        width: seekBar.availableWidth
                        height: 4
                        radius: 2
                        color: "#3d3d3d"
                        Rectangle {
                            width: seekBar.visualPosition * parent.width
                            height: parent.height
                            radius: 2
                            color: Theme.accent
                        }
                    }
                }

                Row {
                    spacing: 10

                    Button {
                        text: qsTr("打开文件")
                        onClicked: fileDialog.open()
                    }
                    // M5：导入整个文件夹（按名称排序入列，自动连播）
                    Button {
                        text: qsTr("导入文件夹")
                        onClicked: folderDialog.open()
                    }
                    Button {
                        text: qsTr("列表")
                        onClicked: playlistDrawer.visible = !playlistDrawer.visible
                    }
                    Button {
                        text: qsTr("设置")
                        onClicked: settingsDialog.open()
                    }
                    Button {
                        text: qsTr("媒体库")
                        onClicked: {
                            libraryDrawer.open()
                            if (library.lastDir !== "")
                                library.scan(library.lastDir)
                        }
                    }
                    Button {
                        text: qsTr("最近")
                        enabled: controller.recent.length > 0
                        onClicked: recentMenu.popup(this)
                    }
                    Button {
                        text: controller.playing && !controller.paused ? qsTr("暂停") : qsTr("播放")
                        enabled: controller.playing
                        onClicked: controller.togglePause()
                    }
                    Button {
                        text: visibility === Window.FullScreen ? qsTr("退出全屏") : qsTr("全屏")
                        enabled: controller.playing
                        onClicked: root.toggleFullscreen()
                    }
                    Label {
                        anchors.verticalCenter: parent.verticalCenter
                        color: Theme.text
                        text: {
                            function fmt(s) {
                                if (s <= 0) return "00:00"
                                var m = Math.floor(s / 60), sec = Math.floor(s % 60)
                                return (m < 10 ? "0" : "") + m + ":" + (sec < 10 ? "0" : "") + sec
                            }
                            text: fmt(controller.position) + " / " + fmt(controller.duration)
                        }
                    }
                    Label {
                        anchors.verticalCenter: parent.verticalCenter
                        color: Theme.textDim
                        visible: controller.playing
                        text: controller.videoWidth + "×" + controller.videoHeight
                    }

                    // 音量条（M4）：拖动调软件音量；滚轮在视频区任意位置可用
                    Row {
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 4
                        Label {
                            anchors.verticalCenter: parent.verticalCenter
                            color: Theme.textDim
                            text: qsTr("音量")
                        }
                        Slider {
                            id: volumeBar
                            anchors.verticalCenter: parent.verticalCenter
                            width: 120
                            from: 0; to: 1; stepSize: 0.01
                            value: 1.0
                            onMoved: controller.setVolume(value)
                        }
                        Label {
                            anchors.verticalCenter: parent.verticalCenter
                            color: Theme.textDim
                            text: Math.round(volumeBar.value * 100) + "%"
                        }

                        // 倍速档位（M4）：0.5x~2x 快捷档；[/] 微调 0.25 步进
                        Row {
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 2
                            Repeater {
                                model: ["0.5", "1", "1.5", "2"]
                                Button {
                                    text: spd + "x"
                                    property string spd: modelData
                                    font.pixelSize: 11
                                    width: 42
                                    onClicked: {
                                        lastSpeed = parseFloat(spd)
                                        controller.setSpeed(lastSpeed)
                                    }
                                }
                            }
                        }

                        // 轨道（R4）：多音轨/内挂字幕轨切换（记录位置重开式）
                        Button {
                            text: qsTr("音轨")
                            font.pixelSize: 11
                            visible: controller.audioTracks.length > 1
                            onClicked: audioTrackMenu.popup(this)
                        }
                        Button {
                            text: qsTr("字幕轨")
                            font.pixelSize: 11
                            visible: controller.subtitleTracks.length > 0
                            onClicked: subTrackMenu.popup(this)
                        }
                        // R37：章节菜单入口（无章节时隐藏）
                        Button {
                            text: qsTr("章节")
                            font.pixelSize: 11
                            visible: controller.chapterCount > 0
                            onClicked: chapterMenu.popup(this)
                        }

                        // 字幕（R3）：开关 + 延迟微调
                        Row {
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 2
                            // H2：不能用 subtitleText!==""||delay!==0 门控——关掉字幕会清空文本、
                            // 整行（含恢复入口与弹幕开关）随之消失，再也点不到。改为只要在播就保留入口
                            visible: controller.playing
                            Button {
                                text: controller.danmakuEnabled ? qsTr("弹幕✓") : qsTr("弹幕✗")
                                font.pixelSize: 11
                                onClicked: controller.setDanmakuEnabled(!controller.danmakuEnabled)
                            }
                            Button {
                                text: controller.subtitleEnabled ? qsTr("字幕✓") : qsTr("字幕✗")
                                font.pixelSize: 11
                                onClicked: controller.setSubtitleEnabled(!controller.subtitleEnabled)
                            }
                            Button {
                                text: qsTr("早0.5s")
                                font.pixelSize: 11
                                visible: controller.subtitleEnabled
                                onClicked: controller.setSubtitleDelay(controller.subtitleDelay - 0.5)
                            }
                            Label {
                                anchors.verticalCenter: parent.verticalCenter
                                color: Theme.textDim
                                font.pixelSize: 11
                                visible: controller.subtitleEnabled && controller.subtitleDelay !== 0
                                text: (controller.subtitleDelay > 0 ? "+" : "") + controller.subtitleDelay.toFixed(1) + "s"
                            }
                            Button {
                                text: qsTr("晚0.5s")
                                font.pixelSize: 11
                                visible: controller.subtitleEnabled
                                onClicked: controller.setSubtitleDelay(controller.subtitleDelay + 0.5)
                            }
                            // R17：字号与位置（A- / A+ / 上移 / 下移）
                            Button {
                                text: qsTr("A-")
                                font.pixelSize: 11
                                visible: controller.subtitleEnabled
                                onClicked: controller.setSubtitleScale(controller.subtitleScale - 0.1)
                            }
                            Button {
                                text: qsTr("A+")
                                font.pixelSize: 11
                                visible: controller.subtitleEnabled
                                onClicked: controller.setSubtitleScale(controller.subtitleScale + 0.1)
                            }
                            Button {
                                text: qsTr("↑")
                                font.pixelSize: 11
                                visible: controller.subtitleEnabled
                                onClicked: controller.setSubtitleOffsetY(controller.subtitleOffsetY + 20)
                            }
                            Button {
                                text: qsTr("↓")
                                font.pixelSize: 11
                                visible: controller.subtitleEnabled
                                onClicked: controller.setSubtitleOffsetY(controller.subtitleOffsetY - 20)
                            }
                        }
                    }
                }
            }
        }
    }

    // ---- R6：逐帧与截图 ----
    function stepForwardFrame() {
        if (!controller.playing) return
        if (!controller.paused)
            controller.pause() // 未暂停先暂停再单步（PotPlayer 同款手感）
        else
            controller.stepFrame()
    }
    function snapshot() {
        // R30：抓 videoStage（整个视频区容器）而非 RGB 兜底 Image——
        // GPU 主路径（VideoRhiItem）、字幕层、弹幕层都是 videoFrame 的兄弟节点，
        // 旧写法在 GPU 路径下截出来是空/黑图；抓容器整棵子树一并入图。
        // R68：落盘走 controller（saveToFile 无 JPEG 质量参数，格式/质量在 C++ 侧持久化）
        videoStage.grabToImage(function(result) {
            const path = controller.saveSnapshotImage(result.image)
            if (path !== "" && path !== undefined)
                resumeTip.show(qsTr("已截图：%1").arg(path))
            else
                resumeTip.show(qsTr("截图失败"))
        })
    }

    // ---- R1：快捷键全家桶 ----
    // H1：URL / AppId / Secret 输入框与单键快捷键同窗，WindowShortcut 会抢在焦点项之前吞键，
    // 导致无法输入含 s/f/m/空格/方向键的文本。对话框打开期间禁用裸键快捷键（Ctrl/Esc/F3 不受影响）
    // R85/R74：预设命名框与连拍参数框内同样有文本输入，一并入门控
    readonly property bool keysBlocked: urlDialog.opened || settingsDialog.opened
                                        || presetNameDialog.opened || burstDialog.opened
                                        || playlistDrawer.opened // H5r5:抽屉内的过滤/字幕搜索框同样会被裸键吞输入
    // R87：action→中文名映射表提升到 root——改键面板（设置页）与快捷键提示卡（F1）共用，
    // 免得两处各抄一份以后改不同步
    property var hkActions: [
        ["pause", "暂停/播放"], ["seekFwd5", "快进 5s"], ["seekBack5", "后退 5s"],
        ["seekFwd30", "快进 30s"], ["seekBack30", "后退 30s"],
        ["volUp", "音量 +"], ["volDown", "音量 -"], ["mute", "静音"],
        ["fullscreen", "全屏"], ["speedDown", "减速"], ["speedUp", "加速"],
        ["clipIn", "片段入点"], ["clipOut", "片段出点"], ["clipExport", "片段导出"],
        ["prev", "上一集"], ["next", "下一集"],
        ["frameFwd", "逐帧进"], ["frameBack", "逐帧退"], ["snapshot", "截图"]
    ]
    Shortcut { sequence: root.hk.pause !== undefined ? root.hk.pause : "Space";        enabled: !root.keysBlocked; onActivated: controller.togglePause() }
    // R35：Shortcut 序列改从键位表读取（controller.hotkeySequence），settingsChanged 时重绑
    property var hk: ({})
    // R35：启动刷新键位表（合并进上方 root 的 Component.onCompleted，QML 不允许重复定义）
    function refreshHotkeys() {
        // 逐 action 查询， 组成 map 供下方 Shortcut 的 sequence 绑定
        const acts = ["pause","seekFwd5","seekBack5","seekFwd30","seekBack30","volUp","volDown",
                      "mute","fullscreen","speedDown","speedUp","clipIn","clipOut","clipExport",
                      "open","settings","perf","url","prev","next","frameFwd","frameBack","snapshot"]
        const m = {}
        for (const a of acts) m[a] = controller.hotkeySequence(a)
        hk = m
    }
    Connections {
        target: controller
        function onSettingsChanged() { root.refreshHotkeys() }
        // R80 兑底：列表重建（拖入/导入新文件夹等）时清掉旧过滤词，
        // 否则新列表全被旧词过滤掉看似导入失败（300ms 防抖后自然复位 filterApplied）
        function onPlaylistChanged() { if (plSearchBox.text !== "") plSearchBox.text = "" }
    }
Shortcut { sequence: root.hk.seekBack5 !== undefined ? root.hk.seekBack5 : "Left";         enabled: !root.keysBlocked; onActivated: root.seekBy(-5) }
    Shortcut { sequence: root.hk.seekFwd5 !== undefined ? root.hk.seekFwd5 : "Right";        enabled: !root.keysBlocked; onActivated: root.seekBy(5) }
    Shortcut { sequence: root.hk.seekBack30 !== undefined ? root.hk.seekBack30 : "Shift+Left";   enabled: !root.keysBlocked; onActivated: root.seekBy(-30) }
    Shortcut { sequence: root.hk.seekFwd30 !== undefined ? root.hk.seekFwd30 : "Shift+Right";  enabled: !root.keysBlocked; onActivated: root.seekBy(30) }
    Shortcut { sequence: root.hk.volUp !== undefined ? root.hk.volUp : "Up";           enabled: !root.keysBlocked; onActivated: root.stepVolume(0.05) }
    Shortcut { sequence: root.hk.volDown !== undefined ? root.hk.volDown : "Down";         enabled: !root.keysBlocked; onActivated: root.stepVolume(-0.05) }
    Shortcut { sequence: root.hk.mute !== undefined ? root.hk.mute : "M";            enabled: !root.keysBlocked; onActivated: root.toggleMute() }
    Shortcut { sequence: root.hk.fullscreen !== undefined ? root.hk.fullscreen : "F";            enabled: !root.keysBlocked; onActivated: root.toggleFullscreen() }
    Shortcut { sequence: "Esc";          onActivated: if (visibility === Window.FullScreen) root.toggleFullscreen() }
    Shortcut { sequence: root.hk.speedDown !== undefined ? root.hk.speedDown : "[";            enabled: !root.keysBlocked; onActivated: root.stepSpeed(-0.25) }
    Shortcut { sequence: root.hk.speedUp !== undefined ? root.hk.speedUp : "]";            enabled: !root.keysBlocked; onActivated: root.stepSpeed(0.25) }
    // R30：片段截取——I/O 标记入出点（[ ] 已被倍速占用），Ctrl+E 导出
    Shortcut { sequence: root.hk.clipIn !== undefined ? root.hk.clipIn : "I";            enabled: !root.keysBlocked; onActivated: { controller.clipMarkStart(); resumeTip.show(qsTr("入点 %1").arg(resumeTip.fmtTime(controller.clipStart))) } }
    // R37：A-B 循环三态切换（Ctrl+L；I/O 已被片段截取占用）
    Shortcut { sequence: "Ctrl+L";       enabled: !root.keysBlocked; onActivated: resumeTip.show(controller.markABLoop()) }
    // R37：书签——Ctrl+B 标记当前位置（跳转入口在播放列表抽屉的书签区，下一节补 UI）
    Shortcut { sequence: "Ctrl+B";       enabled: !root.keysBlocked; onActivated: { controller.bookmarkAdd(); resumeTip.show(qsTr("书签已添加（共 %1 个）").arg(controller.bookmarkCount)) } }
    // R38：画中画切换（Ctrl+P；PiP 顶条双击也可还原）
    Shortcut { sequence: "Ctrl+P";       enabled: !root.keysBlocked; onActivated: root.togglePip() }
    Shortcut { sequence: root.hk.clipOut !== undefined ? root.hk.clipOut : "O";            enabled: !root.keysBlocked; onActivated: { controller.clipMarkEnd(); resumeTip.show(qsTr("出点 %1").arg(resumeTip.fmtTime(controller.clipEnd))) } }
    Shortcut { sequence: root.hk.clipExport !== undefined ? root.hk.clipExport : "Ctrl+E";       enabled: !root.keysBlocked; onActivated: resumeTip.show(controller.clipExport()) }
    Shortcut { sequence: root.hk.open !== undefined ? root.hk.open : "Ctrl+O";       onActivated: fileDialog.open() }
    Shortcut { sequence: root.hk.settings !== undefined ? root.hk.settings : "Ctrl+,";       onActivated: settingsDialog.open() } // R18
    Shortcut { sequence: root.hk.perf !== undefined ? root.hk.perf : "F3";           onActivated: perfOverlay.visible = !perfOverlay.visible } // R20
    Shortcut { sequence: "F4";                                                       onActivated: infoOverlay.visible = !infoOverlay.visible } // R48：信息面板
    Shortcut { sequence: root.hk.url !== undefined ? root.hk.url : "Ctrl+U";       onActivated: urlDialog.open() } // R10B：网络流
    Shortcut { sequence: root.hk.prev !== undefined ? root.hk.prev : "PgUp";         enabled: !root.keysBlocked; onActivated: controller.playAt(controller.currentIndex - 1) }
    Shortcut { sequence: root.hk.next !== undefined ? root.hk.next : "PgDown";       enabled: !root.keysBlocked; onActivated: controller.playAt(controller.currentIndex + 1) }
    Shortcut { sequence: root.hk.frameFwd !== undefined ? root.hk.frameFwd : ".";            enabled: !root.keysBlocked; onActivated: root.stepForwardFrame() }
    Shortcut { sequence: root.hk.frameBack !== undefined ? root.hk.frameBack : ",";            enabled: !root.keysBlocked; onActivated: controller.stepBack() }
    Shortcut { sequence: root.hk.snapshot !== undefined ? root.hk.snapshot : "S";            enabled: !root.keysBlocked; onActivated: root.snapshot() }

    // R2：最近播放菜单（列表由 C++ 维护）
    Menu {
        id: recentMenu
        Instantiator {
            model: controller.recent
            MenuItem {
                required property string modelData
                text: modelData.split(/[\\/]/).pop()
                onTriggered: controller.open(modelData)
            }
            onObjectAdded: (index, object) => recentMenu.insertItem(index, object)
            onObjectRemoved: (index, object) => recentMenu.removeItem(object)
        }
        MenuSeparator {}
        MenuItem {
            text: qsTr("清空最近记录")
            onTriggered: controller.clearRecent()
        }
    }

    // R4：音轨切换菜单
    Menu {
        id: audioTrackMenu
        Instantiator {
            model: controller.audioTracks
            MenuItem {
                required property var modelData
                text: qsTr("音轨 %1 (%2 %3)").arg(modelData.index)
                      .arg(modelData.lang || qsTr("未知语言")).arg(modelData.codec)
                checkable: true
                checked: modelData.index === controller.currentAudioTrack
                onTriggered: controller.switchAudioTrack(modelData.index)
            }
            onObjectAdded: (index, object) => audioTrackMenu.insertItem(index, object)
            onObjectRemoved: (index, object) => audioTrackMenu.removeItem(object)
        }
    }

    // R37：章节菜单（无章节时入口置灰）——点击跳到该章起始位置；
    // R86：当前章点亮（currentChapterIndex 按位置推算，-1 不点亮）
    Menu {
        id: chapterMenu
        Instantiator {
            // R93：chaptersList() 无 NOTIFY，直接当 model 只求值一次（换片有章节也不出菜单）。
            // chapterCount 的 NOTIFY 是 tracksChanged，读一次即可把绑定接到换片/换轨。
            model: {
                controller.chapterCount
                return controller.chaptersList()
            }
            MenuItem {
                required property var modelData
                text: resumeTip.fmtTime(modelData.start) + "  " + modelData.title
                checkable: true
                checked: modelData.index === controller.currentChapterIndex()
                onTriggered: controller.seek(modelData.start)
            }
            onObjectAdded: (index, object) => chapterMenu.insertItem(index, object)
            onObjectRemoved: (index, object) => chapterMenu.removeItem(object)
        }
    }
    // R86：章节导航快捷键（裸方向键已被 seek 占用，Shift+Left/Right 已是快进/退 30s——
    // 初版撞车，改用 Alt 组合；键位表未覆盖——低频导航先固定序列，后续并入 R35 再放开改键）
    Shortcut { sequence: "Alt+Left";  enabled: !root.keysBlocked && controller.chapterCount > 0; onActivated: controller.chapterStep(-1) }
    Shortcut { sequence: "Alt+Right"; enabled: !root.keysBlocked && controller.chapterCount > 0; onActivated: controller.chapterStep(+1) }

    // R4：内挂字幕轨菜单（-1 = 关闭）
    Menu {
        id: subTrackMenu
        MenuItem {
            text: qsTr("关闭")
            checkable: true
            checked: controller.currentSubtitleTrack === -1
            onTriggered: controller.switchSubtitleTrack(-1)
        }
        Instantiator {
            model: controller.subtitleTracks
            MenuItem {
                required property var modelData
                text: qsTr("字幕 %1 (%2 %3)").arg(modelData.index)
                      .arg(modelData.lang || qsTr("未知语言")).arg(modelData.codec)
                checkable: true
                checked: modelData.index === controller.currentSubtitleTrack
                onTriggered: controller.switchSubtitleTrack(modelData.index)
            }
            onObjectAdded: (index, object) => subTrackMenu.insertItem(index + 1, object)
            onObjectRemoved: (index, object) => subTrackMenu.removeItem(object)
        }
    }

    // R74：连拍参数对话框——帧数/采样率可配，最近值经 controller 持久化记忆。
    // 放在 clipMenu 前（QML id 同文件全局可见，菜单项可直接 open()）
    Dialog {
        id: burstDialog
        title: qsTr("连拍 PNG")
        standardButtons: Dialog.Ok | Dialog.Cancel
        anchors.centerIn: parent
        width: 320
        padding: 16
        onAccepted: controller.burstScreenshot(controller.burstFrames, controller.burstFps)
        ColumnLayout {
            width: parent.width
            RowLayout {
                width: parent.width
                Label { text: qsTr("帧数"); Layout.preferredWidth: 60 }
                SpinBox {
                    from: 2; to: 30
                    value: controller.burstFrames
                    onValueModified: controller.setBurstFrames(value)
                }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("采样率"); Layout.preferredWidth: 60 }
                Slider {
                    Layout.fillWidth: true
                    from: 1; to: 24; stepSize: 0.5
                    value: controller.burstFps
                    onMoved: controller.setBurstFps(value)
                }
                Label { color: Theme.textDim; text: controller.burstFps.toFixed(1) + "fps" }
            }
            Label {
                color: Theme.textDim
                font.pixelSize: 10
                wrapMode: Text.Wrap
                width: parent.width
                text: qsTr("从当前播放位置起按采样率取帧，输出独立目录 PNG 序列")
            }
        }
    }

    // R85：预设命名对话框——把当前四参数快照存为命名预设
    Dialog {
        id: presetNameDialog
        title: qsTr("保存字幕样式预设")
        standardButtons: Dialog.Ok | Dialog.Cancel
        anchors.centerIn: parent
        width: 300
        padding: 16
        onAccepted: {
            if (presetNameField.text.trimmed() !== "")
                resumeTip.show(controller.saveSubtitlePreset(presetNameField.text))
            presetNameField.clear()
        }
        ColumnLayout {
            width: parent.width
            TextField {
                id: presetNameField
                Layout.fillWidth: true
                placeholderText: qsTr("预设名（如：小字灰边）")
            }
        }
    }

    // R87：快捷键提示卡——F1 弹出汇总表（读 R35 键位表实时渲染，改键后即时反映）
    Shortcut { sequence: "F1"; enabled: !root.keysBlocked; onActivated: hotkeyCard.open() }
    Dialog {
        id: hotkeyCard
        title: qsTr("快捷键（设置里可改）")
        standardButtons: Dialog.Close
        anchors.centerIn: parent
        width: 340
        padding: 16
        contentItem: ColumnLayout {
            spacing: 4
            Repeater {
                model: root.hkActions
                delegate: RowLayout {
                    width: parent.width
                    Label { text: modelData[1]; color: Theme.text; Layout.preferredWidth: 120 }
                    Label {
                        color: Theme.accent
                        // 走 root.hk（settingsChanged 时 refreshHotkeys 刷新）而非直接调
                        // controller.hotkeySequence：函数调用无 NOTIFY，delegate 只建时求值一次，改键不刷新
                        text: {
                            const s = root.hk[modelData[0]] || ""
                            return s === "" ? qsTr("未设") : s
                        }
                    }
                }
            }
            Label {
                color: Theme.textDim
                font.pixelSize: 10
                text: qsTr("另有：Alt+Left/Right 上一/下一章（有章节时）、双击全屏、滚轮音量")
            }
        }
    }

    // R47：视频区右键菜单——片段标记/导出 + 动图导出（复用 R30 起止点）
    Menu {
        id: clipMenu
        MenuItem {
            text: qsTr("标记入点 (I)")
            onTriggered: { controller.clipMarkStart(); resumeTip.show(qsTr("入点 %1").arg(resumeTip.fmtTime(controller.clipStart))) }
        }
        MenuItem {
            text: qsTr("标记出点 (O)")
            onTriggered: { controller.clipMarkEnd(); resumeTip.show(qsTr("出点 %1").arg(resumeTip.fmtTime(controller.clipEnd))) }
        }
        MenuSeparator {}
        MenuItem {
            text: qsTr("导出片段 MP4 (Ctrl+E)")
            onTriggered: resumeTip.show(controller.clipExport())
        }
        MenuItem {
            text: qsTr("导出片段 MP4（精确，重编码）")
            onTriggered: controller.exportClipPrecise()
        }
        MenuSeparator {}
        MenuItem {
            text: qsTr("导出 GIF（标准 12fps/320w）")
            onTriggered: controller.exportAnimation("gif", 0)
        }
        MenuItem {
            text: qsTr("导出 GIF（高清 24fps/640w）")
            onTriggered: controller.exportAnimation("gif", 2)
        }
        MenuItem {
            text: qsTr("导出 APNG")
            onTriggered: controller.exportAnimation("apng", 1)
        }
        MenuSeparator {}
        // R60/R74：截图连拍——帧数/采样率可配（最近值记忆），确认后执行
        MenuItem {
            text: qsTr("连拍 PNG…")
            onTriggered: burstDialog.open()
        }
        // R67：字幕偏移导出（R57 挂账）——把当前时间偏移固化进 srt 文件
        MenuItem {
            text: qsTr("导出偏移字幕（.shifted.srt）")
            onTriggered: resumeTip.show(controller.exportShiftedSrt())
        }
        // R75：章节标记（EDL 简版）——打点 → OBS/YouTube 兼容文本导出
        MenuSeparator {}
        MenuItem {
            text: qsTr("标记章节")
            onTriggered: controller.markChapter()
        }
        MenuItem {
            text: qsTr("导出章节文本（.chapters.txt）")
            onTriggered: resumeTip.show(controller.exportChapterText())
        }
        MenuItem {
            text: qsTr("清空章节标记")
            onTriggered: controller.clearChapterMarks()
        }
    }
    Connections {
        target: controller
        function onAnimationExported(msg) { resumeTip.show(msg) }
        // R82：换片恢复旋转记忆——stateChanged 在 open 时发射，但暂停/播放也发；
        // 用 rotLoadedFor 检测路径变化，只有真换片才覆写 videoRot（不干扰手势中间态）
        function onStateChanged() {
            const p = controller.currentFilePath()
            if (p === "" || p === root.rotLoadedFor)
                return
            root.rotLoadedFor = p
            root.videoRot = controller.rotFor(p)
        }
    }

    // R18：设置页（改动即生效并落盘）
    Dialog {
        id: settingsDialog
        title: qsTr("设置")
        standardButtons: Dialog.Close
        // 第六轮 review：点"改"进入捕获态后若直接关窗（未按键），清掉捕获态——否则 keysBlocked
        // 已随关窗变假，下一次视频键会被误当成改键静默生效
        onClosed: controller.cancelHotkeyCapture()
        anchors.centerIn: parent
        width: 420
        padding: 16

        // R27：设置分组变多（关于/播放/音频/字幕/弹幕/弹弹play），实测内容高约 1200px、
        // 超过 900px 窗口 → 不套滚动的话最下面的分组点不到。内部 ColumnLayout 未额外缩进，
        // 以保持既有代码原貌（QML 对缩进不敏感）
        ScrollView {
            // 宽度就用 Dialog 的可用宽度：不要自行扣滚动条——ScrollView 的滚动条是
            // overlay，不占布局空间；扣了反而把"字幕/弹幕"这些原本正常的行也挤窄
            width: settingsDialog.availableWidth
            implicitHeight: Math.min(settingsContent.implicitHeight, 620)
            clip: true

        Item {
            // 这一层是 ScrollView 的 contentItem：它的宽度会被设为
            // max(视口, implicitWidth)，而 ColumnLayout 直接当 contentItem 时
            // implicitWidth 会落在"最长一行文字"上（446px）→ 整列被撑宽。
            // 显式钉住与视口等宽即可
            implicitWidth: settingsDialog.availableWidth
            implicitHeight: settingsContent.implicitHeight

        ColumnLayout {
            id: settingsContent
            width: parent.width
            spacing: 10

            // R49：播放历史统计（全本地）——Top10 按累计观看时长排序
            Label { text: qsTr("观看统计"); color: Theme.accent; font.bold: true }
            Repeater {
                // R93：statsTop(10) 无 NOTIFY，心跳/打开新片后榜单不刷新；读版本号重建
                model: {
                    controller.statsVersion
                    return controller.statsTop(10)
                }
                delegate: RowLayout {
                    width: parent.width
                    Label {
                        Layout.fillWidth: true
                        color: Theme.text
                        font.pixelSize: 11
                        elide: Text.ElideMiddle
                        text: (index + 1) + ". " + modelData.title
                    }
                    Label {
                        color: modelData.finished ? Theme.ok : Theme.textDim
                        font.pixelSize: 10
                        text: {
                            const m = Math.round(modelData.seconds / 60)
                            const h = Math.floor(m / 60)
                            return (h > 0 ? h + "h" : "") + (m % 60) + "m × " + modelData.count
                                  + (modelData.finished ? " ✓" : "")
                        }
                    }
                }
            }
            Label {
                visible: {
                    controller.statsVersion
                    return controller.statsTop(10).length === 0
                }
                color: Theme.textDim
                font.pixelSize: 11
                text: qsTr("暂无记录（播放即自动统计）")
            }

            Label { text: qsTr("关于"); color: Theme.accent; font.bold: true }
            // R56：崩溃离线包一键导出（dmp + 环境说明 → 桌面 zip，随反馈提交）
            Button {
                text: qsTr("导出崩溃反馈包…")
                onClicked: controller.exportCrashBundle()
            }
            // R76：设置导出/导入（迁移到别的机器/备份；导入校验 schema 后热应用）
            RowLayout {
                width: parent.width
                Button {
                    text: qsTr("导出设置…")
                    onClicked: resumeTip.show(controller.exportSettings())
                }
                Button {
                    text: qsTr("导入设置…")
                    onClicked: importDialog.open()
                }
            }
            // R39：主题（亮/暗 + 强调色，运行时热切，settings.json 持久化）
            Switch {
                text: qsTr("亮色主题")
                checked: controller.themeLight
                onToggled: controller.setThemeLight(checked)
            }
            // R40：界面语言（热切）。字典表下沉到 controller.langText()——QML 单例
            // 的 JS 函数在本环境不可用（"not a function"），内联在 C++ 更可靠
            RowLayout {
                width: parent.width
                Label { text: controller.langText("界面语言"); Layout.preferredWidth: 60 }
                ComboBox {
                    Layout.preferredWidth: 140
                    textRole: "name"
                    model: [ { name: "中文", en: false }, { name: "English", en: true } ]
                    currentIndex: controller.langEn ? 1 : 0
                    onActivated: (i) => controller.setLangEn(model[i].en)
                }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("强调色"); Layout.preferredWidth: 60 }
                ComboBox {
                    id: accentBox
                    Layout.preferredWidth: 140
                    model: [
                        { name: qsTr("默认蓝"), hex: "" },
                        { name: qsTr("青绿"),   hex: "#7ee787" },
                        { name: qsTr("暖橙"),   hex: "#ffd479" },
                        { name: qsTr("樱粉"),   hex: "#ff9ecd" },
                        { name: qsTr("紫罗兰"), hex: "#c792ea" }
                    ]
                    textRole: "name"
                    valueRole: "hex"
                    currentIndex: {
                        for (let i = 0; i < model.length; ++i)
                            if (model[i].hex === controller.accentColor) return i
                        return 0
                    }
                    onActivated: (i) => controller.setAccentColor(model[i].hex)
                }
                Rectangle {
                    width: 18; height: 18; radius: 9
                    color: controller.accentColor !== "" ? controller.accentColor : Theme.accent
                }
            }
            Label {
                color: Theme.textDim
                font.pixelSize: 12
                // 长文本必须给有限宽度并换行，否则 implicitWidth 撑宽整列（Dialog 宽度 420
                // 减去左右 padding 16 后约 388，取 360 留出余量）
                Layout.preferredWidth: 360
                wrapMode: Text.WordWrap
                text: qsTr("windows-player %1 — 自研内核(C++/FFmpeg/SDL2) + Qt QML 界面").arg(typeof appVersion !== "undefined" ? appVersion : "")
            }
            // R24：更新提示（仅在有新版本时出现，点击打开 Release 页）
            Label {
                visible: latestVersion !== ""
                property string latestVersion: ""
                color: Theme.warn
                font.pixelSize: 12
                text: latestVersion === "" ? "" :
                      qsTr("发现新版本 %1，点击前往下载页").arg(latestVersion)
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: if (latestUrl !== "") Qt.openUrlExternally(latestUrl)
                }
                property string latestUrl: ""
                Connections {
                    target: updater
                    function onUpdateAvailable(latest, url) {
                        latestVersion = latest
                        latestUrl = url
                    }
                }
            }
            Switch {
                text: qsTr("启动时检查更新")
                checked: updater.enabled
                onToggled: updater.enabled = checked
            }

            Label { text: qsTr("播放"); color: Theme.accent; font.bold: true }
            Switch {
                text: qsTr("硬件加速解码（D3D11VA，换片后生效）")
                checked: controller.hwDecode
                onToggled: controller.setHwDecode(checked)
            }
            Switch {
                text: qsTr("播放列表循环")
                checked: controller.loopPlaylist
                onToggled: controller.setLoopPlaylist(checked)
            }
            // R73：播放防休眠——真在播时系统/屏幕保持常亮（暂停/停止即恢复休眠计划）
            Switch {
                text: qsTr("播放时防止休眠")
                checked: controller.preventSleep
                onToggled: controller.setPreventSleep(checked)
            }
            // R79：自动跳过片头/片尾——open 后台黑帧预扫（前90s/后60s，结果缓存）；
            // 片头黑段自动越过、片尾提示。默认关（预扫有 IO 成本），网络流不扫
            Switch {
                text: qsTr("自动跳过片头片尾")
                checked: controller.skipIntroOutro
                onToggled: controller.setSkipIntroOutro(checked)
            }

            // ---- R27：音频输出（设备热切换 + 重采样参数）----
            Label { text: qsTr("音频输出"); color: Theme.accent; font.bold: true }
            // R55：播放列表智能排序（剧名-季-集自然排序，S2E10 排在 S2E9 后）
            Switch {
                text: qsTr("播放列表智能排序")
                checked: controller.smartSort
                onToggled: controller.setSmartSort(checked)
            }
            // R58：音轨延迟（音画不同步补偿；正=音频推迟/画面提前，实时生效）
            RowLayout {
                width: parent.width
                Label { text: qsTr("音轨延迟"); Layout.preferredWidth: 60 }
                Slider {
                    id: audioDelaySlider
                    Layout.fillWidth: true
                    from: -5; to: 5; stepSize: 0.1
                    value: controller.audioDelay
                    onMoved: controller.setAudioDelay(value)
                }
                Label { color: Theme.textDim; text: audioDelaySlider.value.toFixed(1) + "s" }
            }
            // R59：看完关机（列表播完触发 60s 倒数，开新片取消；不持久化——每次会话重新决定）
            RowLayout {
                width: parent.width
                Label { text: qsTr("播完之后"); Layout.preferredWidth: 60 }
                ComboBox {
                    id: shutdownBox
                    Layout.preferredWidth: 140
                    textRole: "name"
                    model: [
                        { name: qsTr("什么都不做"), m: 0 },
                        { name: qsTr("睡眠"), m: 1 },
                        { name: qsTr("关机"), m: 2 }
                    ]
                    currentIndex: controller.afterPlayShutdown
                    onActivated: (i) => controller.setAfterPlayShutdown(model[i].m)
                }
            }
            // R46：响度归一化（loudnorm，EBU R128）——对白忽大忽小时开启可拉平响度
            Switch {
                text: qsTr("响度归一化")
                checked: controller.loudnorm
                onToggled: controller.setLoudnorm(checked)
            }
            RowLayout {
                width: parent.width
                visible: controller.loudnorm
                Label { text: qsTr("目标响度"); Layout.preferredWidth: 60 }
                Slider {
                    id: lnISlider
                    Layout.fillWidth: true
                    from: -30; to: -10; stepSize: 1
                    value: controller.loudnormI
                    onMoved: controller.setLoudnormI(value)
                }
                Label { color: Theme.textDim; text: lnISlider.value + " LUFS" }
            }
            // R46：均衡器——预置四档 + 自定义 10 段（改任意段自动进自定义档）
            RowLayout {
                width: parent.width
                Label { text: qsTr("均衡器"); Layout.preferredWidth: 60 }
                ComboBox {
                    id: eqPresetBox
                    Layout.preferredWidth: 140
                    textRole: "name"
                    model: [
                        { name: qsTr("关"), p: 0 },
                        { name: qsTr("人声"), p: 1 },
                        { name: qsTr("音乐"), p: 2 },
                        { name: qsTr("电影"), p: 3 },
                        { name: qsTr("自定义"), p: 4 }
                    ]
                    currentIndex: controller.eqPreset
                    onActivated: (i) => controller.setEqPreset(model[i].p)
                }
            }
            ColumnLayout {
                width: parent.width
                visible: controller.eqPreset > 0
                Repeater {
                    model: ["31", "62", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"]
                    delegate: RowLayout {
                        width: parent.width
                        Label { text: modelData + "Hz"; color: Theme.textDim; font.pixelSize: 10; Layout.preferredWidth: 60 }
                        Slider {
                            id: bandSlider
                            Layout.fillWidth: true
                            from: -12; to: 12; stepSize: 1
                            value: {
                                // R93：eqBand() 无 NOTIFY，换预设后滑杆要跟着走
                                controller.eqVersion
                                return controller.eqBand(index)
                            }
                            onMoved: controller.setEqBand(index, value)
                        }
                        Label { color: Theme.textDim; font.pixelSize: 10; text: bandSlider.value + "dB" }
                    }
                }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("输出设备"); Layout.preferredWidth: 60 }
                ComboBox {
                    id: audioDevCombo
                    Layout.fillWidth: true
                    // 默认最小宽度 = implicitWidth（不可压缩），会把同行的"刷新"按钮挤出边界；
                    // 显式给小值，空间不足时压缩下拉框而不是溢出
                    Layout.minimumWidth: 140
                    model: controller.audioDevices
                    // 不用 currentIndex 绑定表达式：用户一点选就会破坏绑定，
                    // 之后设备被拔、列表变化时下标不会再更新。统一由 syncFromController 同步
                    onActivated: controller.setAudioDevice(currentText)
                    function syncFromController() {
                        const i = controller.audioDevices.indexOf(controller.currentAudioDevice)
                        currentIndex = i >= 0 ? i : 0
                    }
                    Component.onCompleted: syncFromController()
                    Connections {
                        target: controller
                        function onAudioDevicesChanged() { audioDevCombo.syncFromController() }
                        function onAudioSettingsChanged() { audioDevCombo.syncFromController() }
                    }
                }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("输出采样率"); Layout.preferredWidth: 60 }
                ComboBox {
                    id: audioRateCombo
                    Layout.fillWidth: true
                    Layout.minimumWidth: 140
                    // label 与 value 分离：0 是"跟随源"的内部表示，不该直接摆给用户看
                    model: [
                        { label: qsTr("跟随源"), value: 0 },
                        { label: "44100 Hz", value: 44100 },
                        { label: "48000 Hz", value: 48000 },
                        { label: "96000 Hz", value: 96000 }
                    ]
                    textRole: "label"
                    onActivated: controller.setAudioOutRate(model[currentIndex].value)
                    function syncFromController() {
                        for (let i = 0; i < model.length; ++i) {
                            if (model[i].value === controller.audioOutRate) { currentIndex = i; return }
                        }
                        currentIndex = 0
                    }
                    Component.onCompleted: syncFromController()
                    Connections {
                        target: controller
                        function onAudioSettingsChanged() { audioRateCombo.syncFromController() }
                    }
                }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("重采样器"); Layout.preferredWidth: 60 }
                ComboBox {
                    id: audioRsCombo
                    Layout.fillWidth: true
                    Layout.minimumWidth: 140
                    model: [
                        { label: qsTr("swr（内置，CPU 低）"), value: "swr" },
                        { label: qsTr("soxr（高质量，CPU 高）"), value: "soxr" }
                    ]
                    textRole: "label"
                    onActivated: controller.setAudioResampler(model[currentIndex].value)
                    function syncFromController() {
                        for (let i = 0; i < model.length; ++i) {
                            if (model[i].value === controller.audioResampler) { currentIndex = i; return }
                        }
                        currentIndex = 0
                    }
                    Component.onCompleted: syncFromController()
                    Connections {
                        target: controller
                        function onAudioSettingsChanged() { audioRsCombo.syncFromController() }
                    }
                }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("soxr 精度"); Layout.preferredWidth: 60 }
                Slider {
                    id: soxrPrecSlider
                    Layout.fillWidth: true
                    from: 15; to: 33; stepSize: 1
                    enabled: controller.audioResampler === "soxr"
                    value: controller.audioSoxrPrecision
                    onMoved: controller.setAudioSoxrPrecision(value)
                }
                Label {
                    text: soxrPrecSlider.value.toFixed(0)
                    color: soxrPrecSlider.enabled ? "#888" : "#555"
                    Layout.preferredWidth: 28
                }
            }
            // 关键提示：同率直通时 libswresample 会静默忽略 resampler 选项，
            // 不提示的话用户会把"选了 soxr 没效果"当成 bug（实测依据见 PITFALLS §8）
            Label {
                Layout.preferredWidth: 360
                wrapMode: Text.WordWrap
                color: Theme.warn
                font.pixelSize: 11
                visible: controller.audioResampler === "soxr" && !controller.audioResamplingActive
                text: qsTr("当前源采样率与输出相同，走同率直通链路，soxr 不参与运算。"
                           + "选一个不同的输出采样率（如 48000）才会真正启用。")
            }
            Label {
                // 刻意不加 Layout.fillWidth：fillWidth 会把该 Label 的 implicitWidth（单行长文本）
                // 也带进列宽计算，列宽被撑到比 Dialog 还宽 → 右侧文字被裁。只用有限 preferredWidth
                Layout.preferredWidth: 360
                wrapMode: Text.WordWrap
                color: Theme.textDim
                font.pixelSize: 11
                visible: controller.audioStatus !== ""
                text: controller.audioStatus
            }

            Label { text: qsTr("画面"); color: Theme.accent; font.bold: true }
            // R72：显示比例（几何层实现；"拉伸"填满窗口可能变形，故默认适应源）
            RowLayout {
                width: parent.width
                Label { text: qsTr("显示比例"); Layout.preferredWidth: 60 }
                ComboBox {
                    id: aspectBox
                    Layout.preferredWidth: 140
                    textRole: "name"
                    model: [
                        { name: qsTr("适应源"), m: 0 },
                        { name: qsTr("16:9"), m: 1 },
                        { name: qsTr("4:3"), m: 2 },
                        { name: qsTr("拉伸填满"), m: 3 }
                    ]
                    currentIndex: controller.aspectMode
                    onActivated: (i) => controller.setAspectMode(model[i].m)
                }
            }
            // R68：截图格式（PNG 无损 / JPEG 有损+质量；持久化，即时生效）
            RowLayout {
                width: parent.width
                Label { text: qsTr("截图格式"); Layout.preferredWidth: 60 }
                ComboBox {
                    id: snapFmtBox
                    Layout.preferredWidth: 140
                    textRole: "name"
                    model: [ { name: "PNG（无损）", f: "png" }, { name: "JPEG（更小）", f: "jpg" } ]
                    currentIndex: controller.snapshotFormat === "jpg" ? 1 : 0
                    onActivated: (i) => controller.setSnapshotFormat(model[i].f)
                }
            }
            RowLayout {
                width: parent.width
                visible: controller.snapshotFormat === "jpg"
                Label { text: qsTr("JPEG 质量"); Layout.preferredWidth: 60 }
                Slider {
                    Layout.fillWidth: true
                    from: 1; to: 99; stepSize: 1
                    value: controller.snapshotQuality
                    onMoved: controller.setSnapshotQuality(value)
                }
                Label { text: controller.snapshotQuality + "%"; color: Theme.textDim }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("亮度"); Layout.preferredWidth: 60 }
                Slider {
                    Layout.fillWidth: true
                    from: -1.0; to: 1.0; stepSize: 0.05
                    value: controller.videoBrightness
                    onMoved: controller.setVideoBrightness(value)
                }
                Label { text: controller.videoBrightness.toFixed(2); color: Theme.textDim }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("对比度"); Layout.preferredWidth: 60 }
                Slider {
                    Layout.fillWidth: true
                    from: 0.0; to: 2.0; stepSize: 0.05
                    value: controller.videoContrast
                    onMoved: controller.setVideoContrast(value)
                }
                Label { text: controller.videoContrast.toFixed(2); color: Theme.textDim }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("饱和度"); Layout.preferredWidth: 60 }
                Slider {
                    Layout.fillWidth: true
                    from: 0.0; to: 2.0; stepSize: 0.05
                    value: controller.videoSaturation
                    onMoved: controller.setVideoSaturation(value)
                }
                Label { text: controller.videoSaturation.toFixed(2); color: Theme.textDim }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("色温"); Layout.preferredWidth: 60 }
                Slider {
                    Layout.fillWidth: true
                    from: -1.0; to: 1.0; stepSize: 0.05
                    value: controller.videoTemp
                    onMoved: controller.setVideoTemp(value)
                }
                Label { text: controller.videoTemp.toFixed(2); color: Theme.textDim }
            }

            Label { text: qsTr("键位"); color: Theme.accent; font.bold: true }
            // R35：可视化改键——点击"改"进入捕获态，按任意键完成；冲突时提示占用者
            // R87：映射表提升到 root.hkActions（提示卡共用）
            GridLayout {
                width: parent.width
                columns: 3
                columnSpacing: 8
                rowSpacing: 2
                Repeater {
                    model: root.hkActions
                    delegate: RowLayout {
                        Layout.fillWidth: true
                        Label { text: modelData[1]; color: Theme.text; Layout.preferredWidth: 90 }
                        Label {
                            color: Theme.accent
                            text: {
                                // R93（第七轮 review 挂账）：hotkeySequence() 无 NOTIFY，设置页这份列表
                                // 之前没有版本依赖，改键后标签停在旧值。读一次版本号重建绑定。
                                controller.hotkeyVersion
                                const s = controller.hotkeySequence(modelData[0])
                                return s === "" ? qsTr("未设") : s
                            }
                        }
                        Button {
                            flat: true
                            font.pixelSize: 11
                            text: qsTr("改")
                            onClicked: {
                                controller.captureHotkey(modelData[0])
                                hkTip.text = qsTr("按任意键设置「%1」…").arg(modelData[1])
                            }
                        }
                    }
                }
            }
            Label { id: hkTip; color: Theme.warn; font.pixelSize: 11 }
            Button {
                flat: true; font.pixelSize: 11
                text: qsTr("恢复默认键位")
                onClicked: { controller.resetHotkeys(); hkTip.text = qsTr("已恢复默认键位") }
            }

            Label { text: qsTr("全局热键"); color: Theme.accent; font.bold: true }
            // R43：最小化也生效的系统级热键（RegisterHotKey）。
            // 预设组合（Ctrl+Alt+P / Ctrl+Alt+N）；注销 = 选"无"。冲突时提示占用。
            GridLayout {
                width: parent.width
                columns: 3
                columnSpacing: 8
                Repeater {
                    model: [
                        ["pause", qsTr("全局暂停/播放")],
                        ["next", qsTr("全局下一集")],
                    ]
                    delegate: RowLayout {
                        Layout.fillWidth: true
                        Label { text: modelData[1]; color: Theme.text; Layout.preferredWidth: 110 }
                        Label {
                            color: Theme.accent
                            // 第七轮 review：globalHotkey() 是 Q_INVOKABLE 无 NOTIFY，绑定建好后不会重算
                            // → 注册/改键后标签停在旧值。读一次版本号把绑定接到 hotkeyChanged
                            text: {
                                const _v = controller.hotkeyVersion
                                const s = controller.globalHotkey(modelData[0])
                                return s === "" ? qsTr("未注册") : s
                            }
                        }
                        Row {
                            spacing: 4
                            Button {
                                flat: true; font.pixelSize: 11; text: qsTr("Ctrl+Alt+P")
                                visible: modelData[0] === "pause"
                                onClicked: {
                                    const err = controller.registerGlobalHotkey("pause", "Ctrl+Alt+P")
                                    hkTip.text = err === "" ? qsTr("全局热键已注册") : err
                                }
                            }
                            Button {
                                flat: true; font.pixelSize: 11; text: qsTr("Ctrl+Alt+N")
                                visible: modelData[0] === "next"
                                onClicked: {
                                    const err = controller.registerGlobalHotkey("next", "Ctrl+Alt+N")
                                    hkTip.text = err === "" ? qsTr("全局热键已注册") : err
                                }
                            }
                            Button {
                                flat: true; font.pixelSize: 11; text: qsTr("注销")
                                onClicked: {
                                    controller.unregisterGlobalHotkey(modelData[0])
                                    hkTip.text = qsTr("已注销")
                                }
                            }
                        }
                    }
                }
            }
            Connections {
                target: controller
                function onHotkeyCaptured(action, conflict) {
                    if (conflict === "")
                        hkTip.text = qsTr("设置成功")
                    else
                        hkTip.text = qsTr("设置失败：该键已被「%1」占用").arg(conflict)
                }
            }

            Label { text: qsTr("字幕"); color: Theme.accent; font.bold: true }
            // R85：字幕样式预设——四参数快照（字号/边距/双语间距/次行颜色）多套保存/切换；
            // 应用走既有 setter（单一真值源不变），删除当前档只清名不动参数
            RowLayout {
                width: parent.width
                Label { text: qsTr("样式预设"); Layout.preferredWidth: 60 }
                ComboBox {
                    id: subPresetBox
                    Layout.preferredWidth: 140
                    textRole: "name"
                    model: controller.subtitlePresets
                    onActivated: (i) => resumeTip.show(controller.applySubtitlePreset(model[i].name))
                    displayText: count === 0 ? qsTr("无预设")
                               : (controller.activeSubtitlePreset === "" ? qsTr("选择预设…") : controller.activeSubtitlePreset)
                }
                Button {
                    text: qsTr("存为…")
                    onClicked: presetNameDialog.open()
                }
                Button {
                    text: qsTr("删除")
                    enabled: controller.activeSubtitlePreset !== ""
                    onClicked: controller.deleteSubtitlePreset(controller.activeSubtitlePreset)
                }
            }
            Label {
                visible: controller.subtitlePresets.length === 0
                color: Theme.textDim
                font.pixelSize: 10
                text: qsTr("调好下面的字号/边距/双语参数后「存为…」保存一套，随时一键切换")
            }
            // R57：字幕时间轴偏移（对白不同步补偿；复用既有 subDelay 渲染链，持久化）
            RowLayout {
                width: parent.width
                Label { text: qsTr("时间偏移"); Layout.preferredWidth: 60 }
                Slider {
                    id: subShiftSlider
                    Layout.fillWidth: true
                    from: -60; to: 60; stepSize: 0.1
                    value: controller.subtitleDelay
                    onMoved: controller.setSubtitleDelay(value)
                }
                Label { color: Theme.textDim; text: subShiftSlider.value.toFixed(1) + "s" }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("字号"); Layout.preferredWidth: 60 }
                Slider {
                    id: subScaleSlider
                    Layout.fillWidth: true
                    from: 0.5; to: 3.0; stepSize: 0.1
                    value: controller.subtitleScale
                    onMoved: controller.setSubtitleScale(value)
                }
                Label { text: subScaleSlider.value.toFixed(1) + "x"; color: Theme.textDim }
            }
            // R45：双语叠放（双语字幕的次行间距与颜色；间距 0=不拆行）
            RowLayout {
                width: parent.width
                Label { text: qsTr("双语间距"); Layout.preferredWidth: 60 }
                Slider {
                    id: biGapSlider
                    Layout.fillWidth: true
                    from: 0; to: 60; stepSize: 5
                    value: controller.subBilingualGap
                    onMoved: controller.setSubBilingualGap(value)
                }
                Label {
                    color: Theme.textDim
                    text: biGapSlider.value === 0 ? qsTr("关") : biGapSlider.value.toFixed(0)
                }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("次行颜色"); Layout.preferredWidth: 60 }
                ComboBox {
                    id: subColorBox
                    Layout.preferredWidth: 140
                    textRole: "name"
                    model: [
                        { name: qsTr("浅灰"), hex: "" },
                        { name: qsTr("青绿"), hex: "#7ee787" },
                        { name: qsTr("暖黄"), hex: "#ffd479" },
                        { name: qsTr("天蓝"), hex: "#7ec3f0" },
                    ]
                    currentIndex: {
                        for (let i = 0; i < model.length; ++i)
                            if (model[i].hex === controller.subSecondColor) return i
                        return 0
                    }
                    onActivated: (i) => controller.setSubSecondColor(model[i].hex)
                }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("延迟"); Layout.preferredWidth: 60 }
                Slider {
                    Layout.fillWidth: true
                    from: -5; to: 5; stepSize: 0.5
                    value: controller.subtitleDelay
                    onMoved: controller.setSubtitleDelay(value)
                }
                Label { text: controller.subtitleDelay.toFixed(1) + "s"; color: Theme.textDim }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("位置"); Layout.preferredWidth: 60 }
                Slider {
                    Layout.fillWidth: true
                    from: -200; to: 200; stepSize: 20
                    value: controller.subtitleOffsetY
                    onMoved: controller.setSubtitleOffsetY(value)
                }
            }

            Label { text: qsTr("弹幕显示"); color: Theme.accent; font.bold: true }
            RowLayout {
                width: parent.width
                Label { text: qsTr("字号"); Layout.preferredWidth: 60 }
                Slider {
                    Layout.fillWidth: true
                    from: 0.5; to: 2.0; stepSize: 0.1
                    value: controller.danmakuScale
                    onMoved: controller.setDanmakuScale(value)   // R26：即时生效
                }
                Label { text: controller.danmakuScale.toFixed(1) + "x"; color: Theme.textDim; Layout.preferredWidth: 44 }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("不透明度"); Layout.preferredWidth: 60 }
                Slider {
                    Layout.fillWidth: true
                    from: 0.1; to: 1.0; stepSize: 0.05
                    value: controller.danmakuOpacity
                    onMoved: controller.setDanmakuOpacity(value)
                }
                Label { text: Math.round(controller.danmakuOpacity * 100) + "%"; color: Theme.textDim; Layout.preferredWidth: 44 }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("显示区域"); Layout.preferredWidth: 60 }
                Slider {
                    Layout.fillWidth: true
                    from: 10; to: 100; stepSize: 5
                    value: controller.danmakuAreaPercent
                    onMoved: controller.setDanmakuAreaPercent(value)
                }
                Label { text: controller.danmakuAreaPercent + "%"; color: Theme.textDim; Layout.preferredWidth: 44 }
            }
            RowLayout {
                width: parent.width
                Label { text: qsTr("密度"); Layout.preferredWidth: 60 }
                Slider {
                    Layout.fillWidth: true
                    from: 5; to: 200; stepSize: 5
                    value: controller.danmakuMaxOnScreen
                    onMoved: controller.setDanmakuMaxOnScreen(value)
                }
                Label { text: qsTr("%1 条").arg(controller.danmakuMaxOnScreen); color: Theme.textDim; Layout.preferredWidth: 44 }
            }
            CheckBox {
                text: qsTr("弹幕避让字幕")
                checked: controller.danmakuAvoidSubtitle
                onToggled: controller.setDanmakuAvoidSubtitle(checked)
            }
            Label { text: qsTr("屏蔽词（逗号/分号/换行分隔）"); color: "#aaa"; font.pixelSize: 11 }
            TextField {
                id: dmBlockField
                Layout.fillWidth: true
                placeholderText: qsTr("例如：广告，剧透，前方高能")
                text: controller.danmakuBlockWords
                onEditingFinished: controller.setDanmakuBlockWords(text)
            }

            Label { text: qsTr("弹弹play（弹幕匹配）"); color: Theme.accent; font.bold: true }
            TextField {
                id: dmAppIdField
                Layout.fillWidth: true
                placeholderText: qsTr("AppId（弹弹play 设置-开放平台申请）")
                text: controller.danmakuAppId()
            }
            TextField {
                id: dmSecretField
                Layout.fillWidth: true
                echoMode: TextInput.Password
                placeholderText: qsTr("AppSecret")
                text: controller.danmakuSecret()
            }
            Button {
                text: qsTr("保存弹弹play 凭证")
                onClicked: {
                    controller.setDanmakuConfig(dmAppIdField.text, dmSecretField.text)
                    savedTip.visible = true
                    tipTimer.restart()
                }
            }
            Label {
                id: savedTip
                visible: false
                text: qsTr("已保存，打开视频时自动匹配弹幕")
                color: Theme.accent
                font.pixelSize: 11
            }
            Timer { id: tipTimer; interval: 2500; onTriggered: savedTip.visible = false }

            Label {
                text: qsTr("续播位置、音量、倍速会自动记忆")
                color: "#666"
                font.pixelSize: 11
            }
        }
        } // Item
        } // ScrollView
    }

    // R10B：网络流打开（http/https 直链、m3u8——FFmpeg avformat 原生支持）
    Dialog {
        id: urlDialog
        title: qsTr("打开网络流 (http/m3u8)")
        standardButtons: Dialog.Ok | Dialog.Cancel
        anchors.centerIn: parent
        width: 480
        TextField {
            id: urlField
            anchors.fill: parent
            placeholderText: qsTr("http://... 或 https://...m3u8")
            // 回车只负责关对话框——open 统一由 Dialog.onAccepted 做，
            // 两处都 open 会对同一 URL 触发两次 stop/start
            onAccepted: urlDialog.accept()
        }
        onAccepted: if (urlField.text.trim() !== "") controller.open(urlField.text.trim())
    }

    FileDialog {
        id: fileDialog
        title: qsTr("选择视频文件")
        nameFilters: [qsTr("视频文件 (*.mp4 *.mkv *.avi *.mov *.webm *.flv *.ts)")]
        // toLocalFile：percent 解码 + 分隔符归一（含空格/中文路径可打开）
        onAccepted: controller.open(selectedFile.toLocalFile())
    }

    // R76：导入设置文件对话框——选中即校验+热应用，结果 toast
    FileDialog {
        id: importDialog
        title: qsTr("导入设置")
        nameFilters: [qsTr("设置文件 (windows-player-settings.json *.json)")]
        onAccepted: resumeTip.show(controller.importSettings(selectedFile.toLocalFile()))
    }

    // M5：文件夹导入——收集目录下视频文件，排序后入播放列表并开始播第一集
    FolderDialog {
        id: folderDialog
        title: qsTr("选择视频文件夹")
        onAccepted: {
            var exts = [".mp4", ".mkv", ".avi", ".mov", ".webm", ".flv", ".ts"]
            var dir = folderDialog.selectedFolder.toLocalFile() // percent 解码（同 FileDialog 修复）
            // C++ 导出的目录枚举（QDir 按名称排序），挂在 controller 上必须限定调用方
            var files = controller.lsDir(dir, exts)
            if (files.length > 0) {
                controller.clearPlaylist()
                controller.addToPlaylist(files)
                controller.watchFolder(dir) // R32：文件夹模式——新增视频自动入列
                playlistDrawer.visible = true
            }
        }
    }

    // R15：媒体库抽屉（缩略图网格 + 进度角标 + 点击续播）
    Drawer {
        id: libraryDrawer
        edge: Qt.LeftEdge
        width: 460
        height: root.height
        onOpened: if (library.lastDir !== "") library.scan(library.lastDir)

        Rectangle {
            anchors.fill: parent
            color: Theme.surface

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 8
                spacing: 6

                RowLayout {
                    width: parent.width
                    Label {
                        text: qsTr("媒体库 (%1)").arg(library.entries.length)
                        color: Theme.text
                        font.bold: true
                    }
                    Item { Layout.fillWidth: true }
                    Button {
                        text: qsTr("选目录")
                        font.pixelSize: 11
                        onClicked: libraryFolderDialog.open()
                    }
                    Label {
                        visible: library.scanning
                        text: qsTr("生成缩略图…")
                        color: Theme.accent
                        font.pixelSize: 11
                    }
                }

                Label {
                    visible: library.entries.length === 0 && library.lastDir === ""
                    text: qsTr("选择一个视频目录建立媒体库
缩略图与时长会自动生成")
                    color: "#666"
                }

                GridView {
                    id: libGrid
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    model: library.entries
                    cellWidth: 140
                    cellHeight: 110
                    delegate: Item {
                        width: libGrid.cellWidth - 8
                        height: libGrid.cellHeight - 8

                        Rectangle {
                            anchors.fill: parent
                            // 第八轮 review：跟随下方 MouseArea 的 id（原为 ma，与字幕搜索 delegate 撞名）
                            color: libTileMouse.containsMouse ? Theme.surfaceHi : Theme.surface2
                            radius: 4

                            Image {
                                id: thumbImg
                                width: parent.width
                                height: parent.height * 0.7
                                anchors.top: parent.top
                                anchors.margins: 4
                                fillMode: Image.PreserveAspectCrop
                                clip: true
                                source: modelData.thumb !== "" ? "file:///" + modelData.thumb : ""
                                visible: modelData.thumb !== ""
                            }
                            Rectangle {
                                visible: modelData.thumb === ""
                                anchors.fill: thumbImg
                                color: "#333"
                                Label { anchors.centerIn: parent; text: qsTr("…"); color: "#666" }
                            }
                            // 进度角标（看过的显示）
                            Rectangle {
                                anchors.bottom: thumbImg.bottom
                                anchors.left: parent.left
                                anchors.leftMargin: 4
                                width: parent.width - 8
                                height: 4
                                radius: 2
                                color: "#55000000"
                                visible: modelData.pos > 0 && modelData.duration > 0
                                Rectangle {
                                    width: parent.width * Math.min(1, modelData.pos / modelData.duration)
                                    height: parent.height
                                    radius: 2
                                    color: Theme.accent
                                }
                            }
                            Label {
                                anchors.top: thumbImg.bottom
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.margins: 4
                                text: modelData.title
                                color: Theme.text
                                font.pixelSize: 11
                                elide: Text.ElideMiddle
                            }
                            MouseArea {
                                // 第八轮 review：改掉重复 id。原为 ma，与字幕搜索 delegate 的 `color: ma.containsMouse`
                                // 撞名（同一文件里两个 id: ma）——Qt 只告警不报错，绑定可能解到错的那个。
                                id: libTileMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                onClicked: {
                                    controller.open(modelData.path)
                                    // 续播由 controller.open 内部 resume 处理
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    FolderDialog {
        id: libraryFolderDialog
        title: qsTr("选择媒体库目录")
        onAccepted: {
            library.scan(selectedFolder.toString().startsWith("file:///")
                         ? decodeURIComponent(selectedFolder.toString().substring(8))
                         : selectedFolder.toString())
        }
    }

    // M5：播放列表侧边栏——点击切集，当前集高亮
    Drawer {
        id: playlistDrawer
        edge: Qt.RightEdge
        width: 280
        height: root.height
        visible: false

        Rectangle {
            anchors.fill: parent
            color: Theme.surface

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 8
                spacing: 6

                RowLayout {
                    width: parent.width
                    Label {
                        text: qsTr("播放列表 (%1)").arg(controller.playlist.length)
                        color: Theme.text
                        font.bold: true
                    }
                    Item { Layout.fillWidth: true }
                    Button {
                        text: qsTr("清空")
                        font.pixelSize: 11
                        onClicked: controller.clearPlaylist()
                    }
                }

                // R45：字幕全文搜索——命中列表点击跳转到对应时间点
                TextField {
                    id: subSearchBox
                    width: parent.width
                    placeholderText: qsTr("搜索字幕内容…")
                    font.pixelSize: 12
                    onTextChanged: subSearchTimer.restart()
                    Timer {
                        id: subSearchTimer
                        interval: 300 // 防抖：输入停 300ms 再搜
                        onTriggered: {
                            subSearchModel.clear()
                            if (subSearchBox.text.trimmed() === "") return
                            const hits = controller.searchSubtitles(subSearchBox.text)
                            for (const h of hits)
                                subSearchModel.append({ "start": h.start, "line": h.text }) // 角名叫 line：叫 text 会和 Label 自身属性同名，text: text 成自引用绑定环
                        }
                    }
                }
                Label {
                    visible: subSearchBox.text !== "" && subSearchModel.count === 0
                    text: qsTr("无匹配字幕（仅搜外挂字幕）")
                    color: Theme.textDim
                    font.pixelSize: 11
                }
                ListView {
                    id: subSearchList
                    visible: subSearchBox.text !== ""
                    width: parent.width
                    height: Math.min(180, subSearchModel.count * 40)
                    clip: true
                    model: ListModel { id: subSearchModel }
                    delegate: Rectangle {
                        width: subSearchList.width
                        height: 40
                        radius: 4
                        // 第八轮 review：id 由 ma 改名（同一文件另一处也有 id: ma，虽在不同作用域但同名易误读）
                        color: subHitMouse.containsMouse ? Theme.surfaceHi : Theme.surface2
                        MouseArea {
                            id: subHitMouse
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                controller.seek(start)
                                subSearchBox.text = ""
                            }
                        }
                        ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: 6
                            Label {
                                Layout.fillWidth: true
                                color: Theme.text
                                font.pixelSize: 11
                                elide: Text.ElideRight
                                text: line
                            }
                            Label {
                                color: Theme.textDim
                                font.pixelSize: 10
                                text: resumeTip.fmtTime(start)
                            }
                        }
                    }
                }
                Label {
                    text: listView.filterApplied === ""
                          ? qsTr("播放列表 (%1)").arg(controller.playlist.length)
                          : qsTr("播放列表 %1/%2").arg(listView.filtered.length).arg(controller.playlist.length)
                    color: Theme.text
                    font.bold: true
                }

                // R80：播放列表过滤输入——300ms 防抖后才改 filterApplied（输入过程不重排）；
                // 空串 = 不过滤
                TextField {
                    id: plSearchBox
                    width: parent.width
                    placeholderText: qsTr("按文件名过滤…")
                    font.pixelSize: 12
                    onTextChanged: plFilterTimer.restart()
                    Timer {
                        id: plFilterTimer
                        interval: 300
                        onTriggered: listView.filterApplied = plSearchBox.text.trim().toLowerCase()
                    }
                }

                ListView {
                    id: listView
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    // R80：view-only 过滤——filtered 携带原始索引 i，点击/收藏/探测全走
                    // model.i / model.p；连播（onEof/上下集）仍按全列表 currentIndex 推进，
                    // 过滤只影响显示。拖拽在过滤态禁用（显示序≠存储序，拖了会错位）
                    property string filterApplied: ""
                    readonly property var filtered: {
                        const f = filterApplied
                        const pl = controller.playlist
                        const out = []
                        for (let i = 0; i < pl.length; ++i)
                            if (f === "" || pl[i].toLowerCase().includes(f))
                                out.push({ p: pl[i], i: i })
                        return out
                    }
                    model: filtered
                    spacing: 2
                    delegate: Rectangle {
                        id: plItem
                        width: listView.width
                        height: 36
                        radius: 4
                        color: model.i === controller.currentIndex ? Theme.surfaceHi : Theme.surface2
                        // R32：拖拽中高亮插放位置
                        opacity: plDrag.active ? 0.4 : 1.0
                        Label {
                            anchors.left: parent.left
                            anchors.leftMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            width: parent.width - 60
                            elide: Text.ElideMiddle
                            color: model.i === controller.currentIndex ? Theme.accent : Theme.text
                            text: model.p.substring(model.p.lastIndexOf("/") + 1)
                        }
                        // R65：媒体信息列（时长·分辨率）——delegate 出现时惰性探测，
                        // 缓存命中显示；未完成不占位（空串隐藏，完成后代数变化自动刷出）
                        Component.onCompleted: controller.mediaInfoBrief(model.p)
                        Label {
                            anchors.right: parent.right
                            anchors.rightMargin: 40
                            anchors.verticalCenter: parent.verticalCenter
                            color: Theme.textDim
                            font.pixelSize: 10
                            visible: text !== ""
                            // 第七轮 review：mediaInfoCached 是 Q_INVOKABLE 无 NOTIFY，必须读一次探测代数
                            //（C++ 侧早就在 mediaInfoReady 里 +1，QML 这端一直没接）
                            text: {
                                const _v = controller.playlistModelVersion
                                return controller.mediaInfoCached(model.p)
                            }
                        }
                        // R32：收藏星标（收藏条目置顶分组）
                        Button {
                            anchors.right: parent.right
                            anchors.rightMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            width: 28; height: 28
                            flat: true
                            text: {
                                // R93：isFavorite 无 NOTIFY，收藏/取消后星标要立即变
                                controller.favoritesVersion
                                return controller.isFavorite(model.p) ? "★" : "☆"
                            }
                            font.pixelSize: 14
                            onClicked: controller.toggleFavorite(model.p)
                        }
                        MouseArea {
                            id: plMouse
                            anchors.fill: parent
                            // R80：点击播原始索引（过滤显示不打乱真实顺序）
                            onClicked: controller.playAt(model.i)
                            // R32：按住拖动换位（超过 8px 才算拖，免得点击误触）；过滤态禁拖（显示序≠存储序）
                            drag.target: listView.filterApplied === "" ? plItem : null
                            drag.axis: Drag.YAxis
                            drag.minimumX: 0; drag.maximumX: 0
                            drag.minimumY: 0; drag.maximumY: 0
                            onPressed: plDrag.y0 = mouseY
                            onMouseYChanged: if (plMouse.drag.active) plDrag.dy = mouseY - plDrag.y0
                            onReleased: {
                                if (listView.filterApplied === "" && Math.abs(plDrag.dy) > 24) {
                                    const rowH = 38 // 36 高 + 2 间距
                                    const steps = Math.round(plDrag.dy / rowH)
                                    const to = Math.max(0, Math.min(controller.playlist.length, model.i + steps + (steps > 0 ? 1 : 0)))
                                    if (to !== model.i) controller.moveInPlaylist(model.i, to)
                                }
                                plDrag.dy = 0
                            }
                        }
                        QtObject {
                            id: plDrag
                            property bool active: plMouse.drag.active
                            property real y0: 0
                            property real dy: 0
                        }
                        // 拖动视觉反馈：整体平移（松手回弹由 move 后模型刷新兜底）
                        transform: Translate { y: plDrag.active ? plDrag.dy : 0 }
                    }
                }
            }
        }
    }

    Label {
        anchors.bottom: parent.bottom
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottomMargin: 40
        visible: controller.error !== ""
        color: Theme.error
        text: controller.error
    }
}
