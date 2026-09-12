import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

ApplicationWindow {
    id: root
    width: 960
    height: 600
    visible: true
    title: qsTr("windows-player — M1")
    color: "#141414"

    // controller（PlayerController）由 main.cpp 以上下文属性注入

    // 命令行传入视频路径时启动即播放（无人值守验证用）
    Component.onCompleted: {
        if (startupFile && startupFile !== "")
            controller.open(startupFile)
    }

    Column {
        anchors.fill: parent
        spacing: 0

        // 视频画面：frameReady 时轮换 requestId 触发重新取图
        Item {
            id: videoArea
            width: parent.width
            height: parent.height - bar.height

            Image {
                id: videoFrame
                anchors.centerIn: parent
                // 注意：不能用 sourceSize（那是输入属性，默认 0x0），
                // 图片实际尺寸在 implicitWidth/implicitHeight 里
                width: implicitWidth > 0
                       ? Math.min(videoArea.width, videoArea.height * implicitWidth / implicitHeight)
                       : 0
                height: implicitWidth > 0 ? width * implicitHeight / implicitWidth : 0
                cache: false
                source: controller.playing && frameTick > 0
                        ? "image://videoframes/frame?" + frameTick
                        : ""
                visible: source !== ""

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
                text: qsTr("M1 视频解码上屏\n点击下方“打开文件”选择一个 mp4")
                horizontalAlignment: Text.AlignHCenter
                color: "#888"
                font.pixelSize: 16
            }
        }

        // 控制栏
        Frame {
            id: bar
            width: parent.width
            padding: 8
            background: Rectangle { color: "#1e1e1e" }

            Column {
                width: parent.width
                spacing: 4

                // 进度条（M4）：拖动 seek；拖动中暂停跟随，松手跳转
                Slider {
                    id: seekBar
                    width: parent.width
                    enabled: controller.playing && controller.duration > 0
                    // 拖动时用户接管值，positionChanged 不再覆盖
                    property bool dragging: pressed
                    value: dragging ? value : (controller.duration > 0 ? controller.position / controller.duration : 0)
                    onMoved: if (!dragging) controller.seek(value * controller.duration)
                    onPressedChanged: {
                        if (!pressed && controller.duration > 0)
                            controller.seek(value * controller.duration)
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
                        text: controller.playing && !controller.paused ? qsTr("暂停") : qsTr("播放")
                        enabled: controller.playing
                        onClicked: controller.togglePause()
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

                    // 音量条（M4）：滚轮/拖动调软件音量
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
                            WheelHandler {
                                onWheel: {
                                    volumeBar.value += (wheel.angleDelta.y > 0 ? 0.05 : -0.05)
                                    controller.setVolume(volumeBar.value)
                                }
                            }
                        }
                        Label {
                            anchors.verticalCenter: parent.verticalCenter
                            color: "#888"
                            text: Math.round(volumeBar.value * 100) + "%"
                        }

                        // 倍速档位（M4）：0.5x~2x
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
                                    onClicked: controller.setSpeed(parseFloat(spd))
                                }
                            }
                        }
                    }
                }
            }
        }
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
        // bar 在 Column 里不是兄弟节点，不能锚定它——用 parent.bottom + bar 高度偏移
        anchors.bottom: parent.bottom
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottomMargin: bar.height + 12
        visible: controller.error !== ""
        color: "#ff6b6b"
        text: controller.error
    }
}
