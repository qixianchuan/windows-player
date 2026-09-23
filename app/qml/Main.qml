import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

ApplicationWindow {
    id: root
    width: 960
    height: 600
    visible: true
    title: root.windowTitle
    color: "#141414"

    // controller（PlayerController）由 main.cpp 以上下文属性注入

    // ---- R1：全屏与控制栏自动隐藏状态 ----
    property bool controlsVisible: true
    property int savedWidth: 960
    property int savedHeight: 600
    property real lastVolume: 0.5 // 静音恢复点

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

    // ---- R2：持久化（真相源在 PlayerController；QML 只同步 UI 值）----
    // 窗口尺寸变化同步给 controller，saveAllState 时统一落盘
    onWidthChanged: controller.setWindowSize(width, height)
    onHeightChanged: controller.setWindowSize(width, height)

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
        background: Rectangle { color: "#b0202d4a"; radius: 4 }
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
            const paths = drop.urls.map(u => u.toString().replace(/^file:\/\/\//, ""))
            const exts = [".mp4", ".mkv", ".avi", ".mov", ".webm", ".flv", ".ts"]
            if (paths.length === 1) {
                // R3：拖入 .srt 手动加载字幕
                if (paths[0].toLowerCase().endsWith(".srt")) {
                    if (controller.loadSubtitle(paths[0]))
                        resumeTip.show(qsTr("字幕已加载"))
                    return
                }
                const files = controller.lsDir(paths[0], exts)
                if (files.length > 0) { // 拖入的是文件夹
                    controller.clearPlaylist()
                    controller.addToPlaylist(files)
                    playlistDrawer.visible = true
                    return
                }
                controller.open(paths[0])
            } else if (paths.length > 1) {
                controller.clearPlaylist()
                controller.addToPlaylist(paths)
            }
        }
    }

    Component.onCompleted: {
        volumeBar.value = controller.initialVolume
        lastSpeed = controller.initialSpeed
        if (controller.initialWidth > 0) {
            width = controller.initialWidth
            height = controller.initialHeight
        }
        controller.attachRhiItem(rhiVideo) // R5：GPU 渲染 item 交给 controller 喂帧
        // 命令行传入视频路径时启动即播放（无人值守验证用；
        // 续播/最近列表由 C++ open 内部处理）
        if (startupFile && startupFile !== "")
            controller.open(startupFile)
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
        anchors.fill: parent

        // R5：GPU YUV 渲染路径（YUV420P 内容走这里，跳过 CPU swscale）
        VideoRhiItem {
            id: rhiVideo
            anchors.centerIn: parent
            visible: controller.renderMode === 1 && frameHeight > 0
            width: frameWidth > 0
                   ? Math.min(parent.width, parent.height * frameWidth / frameHeight)
                   : 0
            height: frameWidth > 0 ? width * frameHeight / frameWidth : 0
        }

        // 视频画面（RGB 兜底路径）：frameReady 时轮换 requestId 触发重新取图
        Image {
            id: videoFrame
            anchors.centerIn: parent
            visible: controller.renderMode === 0 && source !== ""
            // 注意：不能用 sourceSize（那是输入属性，默认 0x0），
            // 图片实际尺寸在 implicitWidth/implicitHeight 里
            width: implicitWidth > 0
                   ? Math.min(parent.width, parent.height * implicitWidth / implicitHeight)
                   : 0
            height: implicitWidth > 0 ? width * implicitHeight / implicitWidth : 0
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
            color: "#888"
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
                color: "#7ee787"
                font.family: "Consolas"
                font.pixelSize: 11
                text: ""
            }
            Timer {
                interval: 500
                repeat: true
                running: perfOverlay.visible
                onTriggered: perfText.text = perfText.text // 触发重拉
            }
            // 真正取数：靠 text 绑定每 500ms 重新求值（Timer 触发依赖失效）
            Connections {
                target: perfOverlay
                function onVisibleChanged() { perfTimer2.restart() }
            }
            Timer { id: perfTimer2; interval: 500; repeat: true; running: perfOverlay.visible
                    onTriggered: perfText.text = controller.perfText() }
        }
        Item {
            id: danmakuLayer
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            height: 160
            visible: controller.danmakuEnabled
            property int trackIdx: 0
            property var tracks: [false, false, false, false]

            function spawn(text, color) {
                const slot = tracks.indexOf(false)
                if (slot < 0) return // 同屏限流
                tracks[slot] = true
                danmakuComp.createObject(danmakuLayer, {
                    dmText: text, dmColor: color, dmTrack: slot
                })
            }
            Component {
                id: danmakuComp
                Text {
                    property string dmText
                    property int dmColor        // H3：必须用 int——声明成 color 时 toString(16) 会自带 '#'
                    property int dmTrack
                    x: danmakuLayer.width
                    y: 8 + dmTrack * 36
                    text: dmText
                    color: "#" + dmColor.toString(16).padStart(6, "0") // int→"#rrggbb"；color 值会拼成非法 "##ffffff"
                    style: Text.Outline; styleColor: "#000"
                    font.pixelSize: 20
                    font.bold: true
                    NumberAnimation on x {
                        from: danmakuLayer.width
                        to: -width
                        duration: 9000
                    }
                    Timer { interval: 9200; running: true; onTriggered: {
                        danmakuLayer.tracks[dmTrack] = false
                        destroy()
                    } }
                }
            }
            Connections {
                target: controller
                function onDanmakuLine(text, color) { danmakuLayer.spawn(text, color) }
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

        // 视频区输入层：鼠标移动唤醒控制栏、双击全屏、滚轮音量
        MouseArea {
            anchors.fill: parent
            hoverEnabled: true
            acceptedButtons: Qt.LeftButton
            onPositionChanged: {
                root.controlsVisible = true
                hideTimer.restart()
            }
            onEntered: {
                root.controlsVisible = true
                hideTimer.restart()
            }
            onDoubleClicked: root.toggleFullscreen()
        }
        WheelHandler {
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            onWheel: (ev) => {
                root.stepVolume(ev.angleDelta.y > 0 ? 0.05 : -0.05)
                root.controlsVisible = true
                hideTimer.restart()
            }
        }

        // ---- 悬浮控制栏（R1：从 Column 底部布局改为 overlay，全屏/窗口共用） ----
        Frame {
            id: bar
            width: parent.width
            padding: 8
            anchors.bottom: parent.bottom
            enabled: root.controlsVisible // 隐藏时不拦事件，避免鼠标死区
            opacity: root.controlsVisible ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: 180 } }

            background: Rectangle {
                color: "#c8181818"
                // 顶部到按钮区稍微加深的纵向渐变，缓解硬边
                gradient: Gradient {
                    GradientStop { position: 0; color: "#00181818" }
                    GradientStop { position: 0.25; color: "#c8181818" }
                    GradientStop { position: 1; color: "#c8181818" }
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
                            color: "#4a9eda"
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
                            if (libraryDir !== "")
                                library.scan(libraryDir)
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
                        color: "#ccc"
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
                        color: "#888"
                        visible: controller.playing
                        text: controller.videoWidth + "×" + controller.videoHeight
                    }

                    // 音量条（M4）：拖动调软件音量；滚轮在视频区任意位置可用
                    Row {
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 4
                        Label {
                            anchors.verticalCenter: parent.verticalCenter
                            color: "#888"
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
                            color: "#888"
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
                                color: "#888"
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
        videoFrame.grabToImage(function(result) {
            const stamp = new Date().toISOString().replace(/[:.]/g, "-").slice(0, 19)
            const path = controller.snapshotsDir() + "\\wp_" + stamp + ".png"
            if (result.saveToFile(path))
                resumeTip.show(qsTr("已截图：%1").arg(path))
            else
                resumeTip.show(qsTr("截图失败"))
        })
    }

    // ---- R1：快捷键全家桶 ----
    // H1：URL / AppId / Secret 输入框与单键快捷键同窗，WindowShortcut 会抢在焦点项之前吞键，
    // 导致无法输入含 s/f/m/空格/方向键的文本。对话框打开期间禁用裸键快捷键（Ctrl/Esc/F3 不受影响）
    readonly property bool keysBlocked: urlDialog.opened || settingsDialog.opened
    Shortcut { sequence: "Space";        enabled: !root.keysBlocked; onActivated: controller.togglePause() }
    Shortcut { sequence: "Left";         enabled: !root.keysBlocked; onActivated: root.seekBy(-5) }
    Shortcut { sequence: "Right";        enabled: !root.keysBlocked; onActivated: root.seekBy(5) }
    Shortcut { sequence: "Shift+Left";   enabled: !root.keysBlocked; onActivated: root.seekBy(-30) }
    Shortcut { sequence: "Shift+Right";  enabled: !root.keysBlocked; onActivated: root.seekBy(30) }
    Shortcut { sequence: "Up";           enabled: !root.keysBlocked; onActivated: root.stepVolume(0.05) }
    Shortcut { sequence: "Down";         enabled: !root.keysBlocked; onActivated: root.stepVolume(-0.05) }
    Shortcut { sequence: "M";            enabled: !root.keysBlocked; onActivated: root.toggleMute() }
    Shortcut { sequence: "F";            enabled: !root.keysBlocked; onActivated: root.toggleFullscreen() }
    Shortcut { sequence: "Esc";          onActivated: if (visibility === Window.FullScreen) root.toggleFullscreen() }
    Shortcut { sequence: "[";            enabled: !root.keysBlocked; onActivated: root.stepSpeed(-0.25) }
    Shortcut { sequence: "]";            enabled: !root.keysBlocked; onActivated: root.stepSpeed(0.25) }
    Shortcut { sequence: "Ctrl+O";       onActivated: fileDialog.open() }
    Shortcut { sequence: "Ctrl+,";       onActivated: settingsDialog.open() } // R18
    Shortcut { sequence: "F3";           onActivated: perfOverlay.visible = !perfOverlay.visible } // R20
    Shortcut { sequence: "Ctrl+U";       onActivated: urlDialog.open() } // R10B：网络流
    Shortcut { sequence: "PgUp";         enabled: !root.keysBlocked; onActivated: controller.playAt(controller.currentIndex - 1) }
    Shortcut { sequence: "PgDown";       enabled: !root.keysBlocked; onActivated: controller.playAt(controller.currentIndex + 1) }
    Shortcut { sequence: ".";            enabled: !root.keysBlocked; onActivated: root.stepForwardFrame() }
    Shortcut { sequence: ",";            enabled: !root.keysBlocked; onActivated: controller.stepBack() }
    Shortcut { sequence: "S";            enabled: !root.keysBlocked; onActivated: root.snapshot() }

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

    // R18：设置页（改动即生效并落盘）
    Dialog {
        id: settingsDialog
        title: qsTr("设置")
        standardButtons: Dialog.Close
        anchors.centerIn: parent
        width: 420
        padding: 16

        ColumnLayout {
            width: parent.width
            spacing: 10

            Label { text: qsTr("关于"); color: "#7ec3f0"; font.bold: true }
            Label {
                color: "#888"
                font.pixelSize: 12
                text: qsTr("windows-player 1.0.0 — 自研内核(C++/FFmpeg/SDL2) + Qt QML 界面")
            }
            // R24：更新提示（仅在有新版本时出现，点击打开 Release 页）
            Label {
                visible: latestVersion !== ""
                property string latestVersion: ""
                color: "#ffd479"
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

            Label { text: qsTr("播放"); color: "#7ec3f0"; font.bold: true }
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

            Label { text: qsTr("字幕"); color: "#7ec3f0"; font.bold: true }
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
                Label { text: subScaleSlider.value.toFixed(1) + "x"; color: "#888" }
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
                Label { text: controller.subtitleDelay.toFixed(1) + "s"; color: "#888" }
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

            Label { text: qsTr("弹弹play（弹幕匹配）"); color: "#7ec3f0"; font.bold: true }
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
                color: "#7ec3f0"
                font.pixelSize: 11
            }
            Timer { id: tipTimer; interval: 2500; onTriggered: savedTip.visible = false }

            Label {
                text: qsTr("续播位置、音量、倍速会自动记忆")
                color: "#666"
                font.pixelSize: 11
            }
        }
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
        onAccepted: controller.open(selectedFile.toString().replace(/^file:\/\/\//, ""))
    }

    // M5：文件夹导入——收集目录下视频文件，排序后入播放列表并开始播第一集
    FolderDialog {
        id: folderDialog
        title: qsTr("选择视频文件夹")
        onAccepted: {
            var exts = [".mp4", ".mkv", ".avi", ".mov", ".webm", ".flv", ".ts"]
            var dir = folderDialog.selectedFolder.toString().replace(/^file:\/\/\//, "")
            // C++ 导出的目录枚举（QDir 按名称排序），挂在 controller 上必须限定调用方
            var files = controller.lsDir(dir, exts)
            if (files.length > 0) {
                controller.clearPlaylist()
                controller.addToPlaylist(files)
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
        onOpened: if (libraryDir !== "") library.scan(libraryDir)

        Rectangle {
            anchors.fill: parent
            color: "#1a1a1a"

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 8
                spacing: 6

                RowLayout {
                    width: parent.width
                    Label {
                        text: qsTr("媒体库 (%1)").arg(library.entries.length)
                        color: "#ccc"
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
                        color: "#7ec3f0"
                        font.pixelSize: 11
                    }
                }

                Label {
                    visible: library.entries.length === 0 && libraryDir === ""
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
                            color: ma.containsMouse ? "#2d4a63" : "#242424"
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
                                    color: "#4a9eda"
                                }
                            }
                            Label {
                                anchors.top: thumbImg.bottom
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.margins: 4
                                text: modelData.title
                                color: "#bbb"
                                font.pixelSize: 11
                                elide: Text.ElideMiddle
                            }
                            MouseArea {
                                id: ma
                                anchors.fill: parent
                                hoverEnabled: true
                                onClicked: {
                                    controller.open(modelData.path)
                                    const rp = library.entries[index].pos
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
            libraryDir = selectedFolder.toString().replace(/^file:\/\//, "")
            library.scan(libraryDir)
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
            color: "#1a1a1a"

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 8
                spacing: 6

                RowLayout {
                    width: parent.width
                    Label {
                        text: qsTr("播放列表 (%1)").arg(controller.playlist.length)
                        color: "#ccc"
                        font.bold: true
                    }
                    Item { Layout.fillWidth: true }
                    Button {
                        text: qsTr("清空")
                        font.pixelSize: 11
                        onClicked: controller.clearPlaylist()
                    }
                }

                ListView {
                    id: listView
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    model: controller.playlist
                    spacing: 2
                    delegate: Rectangle {
                        width: listView.width
                        height: 36
                        radius: 4
                        color: index === controller.currentIndex ? "#2d4a63" : "#242424"
                        Label {
                            anchors.left: parent.left
                            anchors.leftMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            width: parent.width - 16
                            elide: Text.ElideMiddle
                            color: index === controller.currentIndex ? "#7ec3f0" : "#bbb"
                            text: modelData.substring(modelData.lastIndexOf("/") + 1)
                        }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: controller.playAt(index)
                        }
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
        color: "#ff6b6b"
        text: controller.error
    }
}
