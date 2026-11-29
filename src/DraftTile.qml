import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import Pixgen

// One draft: its preview while it is drawn, then the sprite at a whole
// zoom on a checkerboard (or the raw image with O), what it is, and
// whether it was kept.
Rectangle {
    id: tile

    property var draft
    property bool selected: false
    property bool showRaw: false
    readonly property string phase: draft ? draft.state : "waiting"
    readonly property bool finished: phase === "done" || phase === "failed" || phase === "lost"
    signal clicked()
    signal doubleClicked()

    radius: theme.radius
    color: "#16161a"
    border.width: selected ? 2 : 1
    border.color: selected ? Material.accent : "#2a2a30"
    clip: true

    PixelImage {
        anchors.fill: parent
        anchors.margins: 12
        anchors.bottomMargin: 40
        visible: tile.finished
        source: !tile.draft ? "" : tile.showRaw || !tile.draft.sprite ? (tile.draft.raw || "") : tile.draft.sprite
    }

    // The engine's preview of the raw image, before the finish.
    Image {
        anchors.fill: parent
        anchors.margins: 12
        anchors.bottomMargin: 40
        visible: !tile.finished
        fillMode: Image.PreserveAspectFit
        asynchronous: true
        cache: false
        retainWhileLoading: true
        smooth: true
        source: tile.draft && tile.draft.preview ? tile.draft.preview : ""
    }

    BusyIndicator {
        anchors.centerIn: parent
        running: visible
        visible: !tile.finished && !(tile.draft && tile.draft.preview)
    }

    Row {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.margins: 10
        spacing: 6

        Rectangle {
            visible: tile.draft !== null && tile.draft !== undefined && tile.draft.kept === true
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
        Rectangle {
            visible: tile.draft !== null && tile.draft !== undefined && tile.draft.nearCopy === true
            radius: Math.min(4, theme.radius)
            color: "#3a3a42"
            width: copyLabel.implicitWidth + 14
            height: copyLabel.implicitHeight + 6
            Label {
                id: copyLabel
                anchors.centerIn: parent
                font.pixelSize: 12
                color: "#e4e4e4"
                text: qsTr("Near-copy of the reference")
            }
        }
        Rectangle {
            visible: tile.showRaw && tile.finished
            radius: Math.min(4, theme.radius)
            color: "#3a3a42"
            width: rawLabel.implicitWidth + 14
            height: rawLabel.implicitHeight + 6
            Label {
                id: rawLabel
                anchors.centerIn: parent
                font.pixelSize: 12
                color: "#e4e4e4"
                text: qsTr("Raw image")
            }
        }
    }

    Item {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 36

        Label {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.leftMargin: 10
            anchors.rightMargin: 10
            anchors.verticalCenter: parent.verticalCenter
            anchors.verticalCenterOffset: tile.finished ? 0 : -3
            elide: Text.ElideRight
            font.pixelSize: 13
            color: tile.phase === "failed" || tile.phase === "lost" ? "#ffb4a9" : "#c8c8ce"
            // Read translator.language so the numbers follow a switch.
            text: {
                translator.language
                const d = tile.draft
                if (!d)
                    return ""
                const locale = Qt.locale()
                if (tile.phase === "done")
                    return qsTr("%1 × %2").arg(Number(d.width).toLocaleString(locale, 'f', 0))
                                          .arg(Number(d.height).toLocaleString(locale, 'f', 0))
                if (tile.phase === "failed" || tile.phase === "lost")
                    return d.error || ""
                if (tile.phase === "sampling")
                    return qsTr("Step %1 of %2").arg(Number(d.step).toLocaleString(locale, 'f', 0))
                                                .arg(Number(d.steps).toLocaleString(locale, 'f', 0))
                if (tile.phase === "sampled")
                    return qsTr("Drawn; finished when all four are")
                return qsTr("Waiting")
            }
        }

        ProgressBar {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            visible: !tile.finished
            from: 0
            to: 1
            value: !tile.draft || !(tile.draft.steps > 0) ? 0
                   : tile.phase === "sampled" ? 1 : tile.draft.step / tile.draft.steps
        }
    }

    MouseArea {
        anchors.fill: parent
        onClicked: tile.clicked()
        onDoubleClicked: tile.doubleClicked()
    }
}
