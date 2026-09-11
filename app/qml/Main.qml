import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs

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
                width: sourceSize.width > 0 ? Math.min(videoArea.width, sourceSize.width * videoArea.height / sourceSize.height) : 0
                height: width > 0 ? width * sourceSize.height / sourceSize.width : 0
                fillMode: Image.PreserveAspectFit
                cache: false
                source: controller.playing && frameTick > 0
                        ? "image://videoframes/frame?" + frameTick
                        : ""
                visible: source !== ""

                property int frameTick: 0
                Connections {
                    target: root.controller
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

            Row {
                anchors.verticalCenter: parent.verticalCenter
                spacing: 10

                Button {
                    text: qsTr("打开文件")
                    onClicked: fileDialog.open()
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
            }
        }
    }

    FileDialog {
        id: fileDialog
        title: qsTr("选择视频文件")
        nameFilters: [qsTr("视频文件 (*.mp4 *.mkv *.avi *.mov *.webm *.flv *.ts)")]
        onAccepted: controller.open(selectedFile.toString().replace(/^file:\/\/\//, ""))
    }

    Label {
        anchors.bottom: bar.top
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottomMargin: 12
        visible: controller.error !== ""
        color: "#ff6b6b"
        text: controller.error
    }
}
