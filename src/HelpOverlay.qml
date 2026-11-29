import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Every shortcut that works on the screen shown (docs/design.md section 8),
// over a dimmed window. ? or Esc closes it.
Rectangle {
    id: overlay
    color: "#cc0e0e10"

    property string screen: "sprites"

    MouseArea { anchors.fill: parent }

    readonly property var common: [
        ["1  2  3", qsTr("Sprites, Characters, Animation")],
        ["R", qsTr("The last job of this screen again, with new seeds")],
        ["K", qsTr("Keep the selected draft in the library")],
        ["F", qsTr("Show it full size")],
        ["Esc", qsTr("Close what is open, leave the text field, or stop the job")],
        ["?", qsTr("Show or hide this list")],
        ["Q", qsTr("Quit (asks first while work would be lost)")],
    ]
    readonly property var spriteRows: [
        ["Space", qsTr("Draw four sprites of the description")],
        ["E", qsTr("Edit the description; Enter draws")],
        ["←  →  ↑  ↓", qsTr("Move between the drafts")],
        ["-  =", qsTr("A smaller or larger sprite; the drafts are finished again")],
        ["P  Shift+P", qsTr("The next or previous palette; the drafts are finished again")],
        ["B", qsTr("Draw on green instead of magenta, or back")],
        ["O", qsTr("Show the raw images, as the model drew them")],
        ["C", qsTr("Keep the selected sprite and make it a character")],
        ["N", qsTr("Keep the selected sprite and animate it")],
    ]
    readonly property var characterRows: [
        ["Space", qsTr("Draw four candidates of the pose, best first")],
        ["W", qsTr("Draw the 4×4 walk sheet")],
        ["Page Up  Page Down", qsTr("The previous or next character")],
        ["D  Shift+D", qsTr("The next or previous direction")],
        ["P  Shift+P", qsTr("The next or previous pose")],
        ["←  →  ↑  ↓", qsTr("Move between the candidates, or the sheet's cells")],
        ["[  ]", qsTr("Put the previous or next candidate in the selected cell")],
        ["O", qsTr("Show the raw images, as the model drew them")],
        ["N", qsTr("Keep the selected pose and animate it")],
    ]
    readonly property var animationRows: [
        ["Space", qsTr("Animate the sprite: a clip, then a cycle")],
        ["Page Up  Page Down", qsTr("The previous or next sprite")],
        ["M  Shift+M", qsTr("The next or previous motion")],
        ["[  ]", qsTr("Move the cycle's first frame")],
        ["-  =", qsTr("A shorter or longer loop")],
        [",  .", qsTr("Fewer or more frames kept")],
        ["B", qsTr("Play forward only, or forward and back")],
    ]
    readonly property var rows: (screen === "sprites" ? spriteRows : screen === "characters" ? characterRows : animationRows).concat(common)

    Rectangle {
        anchors.centerIn: parent
        width: Math.min(parent.width - 64, 640)
        height: Math.min(parent.height - 48, list.implicitHeight + 48)
        radius: theme.radius
        color: "#1c1c21"
        border.color: "#3a3a40"

        GridLayout {
            id: list
            anchors.fill: parent
            anchors.margins: 24
            columns: 2
            columnSpacing: 24
            rowSpacing: 8

            Label { text: qsTr("Shortcuts"); font.pixelSize: 18; font.bold: true; Layout.columnSpan: 2 }

            Repeater {
                model: overlay.rows.length * 2
                delegate: Label {
                    required property int index
                    readonly property var row: overlay.rows[Math.floor(index / 2)]
                    text: index % 2 === 0 ? row[0] : row[1]
                    font.bold: index % 2 === 0
                    color: index % 2 === 0 ? Material.accent : "#e4e4e4"
                    Layout.fillWidth: index % 2 === 1
                    wrapMode: Text.Wrap
                }
            }
        }
    }
}
