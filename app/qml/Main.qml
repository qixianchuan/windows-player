import QtQuick
import QtQuick.Controls

ApplicationWindow {
    width: 960
    height: 600
    visible: true
    title: qsTr("windows-player")
    color: "#141414"

    Label {
        anchors.centerIn: parent
        text: qsTr("M0 空窗口 ✓\n播放内核开发中（见 docs/PLAN.md）")
        horizontalAlignment: Text.AlignHCenter
        color: "#888"
        font.pixelSize: 16
    }
}
