import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The three screens by name and number, and the GPU and memory as last
// measured.
Rectangle {
    id: bar
    property string screen
    signal open(string name)

    implicitHeight: 52
    color: "#141417"

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 16
        anchors.rightMargin: 16
        spacing: 6

        Label {
            text: "pixgen"
            font.pixelSize: 17
            font.bold: true
            Layout.rightMargin: 18
        }

        Repeater {
            model: [
                { name: "sprites", key: "1", label: qsTr("Sprites") },
                { name: "characters", key: "2", label: qsTr("Characters") },
                { name: "animation", key: "3", label: qsTr("Animation") },
            ]
            delegate: Button {
                Material.roundedScale: theme.radius
                required property var modelData
                flat: bar.screen !== modelData.name
                highlighted: bar.screen === modelData.name
                text: modelData.key + "  " + modelData.label
                focusPolicy: Qt.NoFocus
                onClicked: bar.open(modelData.name)
            }
        }

        Item { Layout.fillWidth: true }

        BusyIndicator {
            implicitWidth: 22
            implicitHeight: 22
            running: backend.engineChecking
            visible: running
        }
        Label {
            text: backend.engineChecking ? qsTr("Checking the engine") : backend.gpuText
            color: "#9a9aa0"
            elide: Text.ElideRight
            Layout.maximumWidth: 360
        }
        Label {
            text: backend.memoryText
            color: "#9a9aa0"
            Layout.leftMargin: 12
        }
        Label {
            text: "?"
            color: Material.accent
            font.bold: true
            Layout.leftMargin: 12
            ToolTip.visible: helpArea.containsMouse
            ToolTip.text: qsTr("Shortcuts")
            MouseArea { id: helpArea; anchors.fill: parent; hoverEnabled: true }
        }
    }
}
