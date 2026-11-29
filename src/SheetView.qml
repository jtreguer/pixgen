import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import Pixgen

// A walk sheet: drawn pose by pose, then the sheet at a whole zoom with the
// selected cell marked and how many candidates it can take.
Item {
    id: view
    property var sheet
    property int cellSelected: 0
    signal selectCell(int index)

    readonly property bool done: sheet && sheet.state === "done"

    Column {
        anchors.centerIn: parent
        spacing: 12
        visible: view.sheet && view.sheet.state === "drawing"
        BusyIndicator { anchors.horizontalCenter: parent.horizontalCenter; running: parent.visible }
        Label {
            anchors.horizontalCenter: parent.horizontalCenter
            color: "#c8c8ce"
            text: {
                translator.language
                if (!view.sheet)
                    return ""
                const locale = Qt.locale()
                return qsTr("Pose %1 of %2: %3").arg(Number(view.sheet.run + 1).toLocaleString(locale, 'f', 0))
                                                .arg(Number(view.sheet.runs).toLocaleString(locale, 'f', 0))
                                                .arg(view.sheet.what || "")
            }
        }
    }

    Label {
        anchors.centerIn: parent
        visible: view.sheet && view.sheet.state === "failed"
        color: "#ffb4a9"
        text: qsTr("No sheet was made.")
    }

    PixelImage {
        id: picture
        anchors.fill: parent
        anchors.bottomMargin: 28
        visible: view.done
        source: view.done ? view.sheet.image : ""
    }

    // The cell marks, over the sheet as drawn.
    Item {
        visible: view.done
        x: picture.x + Math.floor((picture.width - picture.imageSize.width * picture.zoom) / 2)
        y: picture.y + Math.floor((picture.height - picture.imageSize.height * picture.zoom) / 2)
        width: picture.imageSize.width * picture.zoom
        height: picture.imageSize.height * picture.zoom

        Repeater {
            model: view.done ? view.sheet.cells : []
            delegate: Rectangle {
                required property var modelData
                required property int index
                readonly property real w: view.sheet.frameWidth * picture.zoom
                readonly property real h: view.sheet.frameHeight * picture.zoom
                x: (index % view.sheet.columns) * w
                y: Math.floor(index / view.sheet.columns) * h
                width: w
                height: h
                color: "transparent"
                border.width: index === view.cellSelected ? 2 : 0
                border.color: Material.accent
                MouseArea {
                    anchors.fill: parent
                    onClicked: view.selectCell(index)
                }
            }
        }
    }

    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        visible: view.done && view.sheet.kept === true
        radius: Math.min(4, theme.radius)
        color: Material.accent
        width: keptLabel.implicitWidth + 14
        height: keptLabel.implicitHeight + 6
        Label {
            id: keptLabel
            anchors.centerIn: parent
            font.pixelSize: 12
            font.bold: true
            color: theme.accentForeground
            text: qsTr("Kept")
        }
    }

    Label {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        visible: view.done
        color: "#9a9aa0"
        text: {
            translator.language
            if (!view.done)
                return ""
            const cell = view.sheet.cells[view.cellSelected]
            if (!cell)
                return ""
            const locale = Qt.locale()
            return qsTr("%1: candidate %2 of %3; [ and ] change it").arg(cell.name)
                       .arg(Number(cell.choice + 1).toLocaleString(locale, 'f', 0))
                       .arg(Number(cell.choices).toLocaleString(locale, 'f', 0))
        }
    }
}
