import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import Pixgen

// The Animation screen (docs/design.md section 7.4): a kept sprite and a
// motion; the clip as a strip of frames with the cycle's marked, and the
// cycle playing.
Item {
    id: screen
    readonly property bool setupNeeded: !backend.engineReady || !backend.videoSetup.installed
    readonly property var cycle: animation.cycle
    readonly property var clip: animation.clip
    readonly property bool hasCycle: cycle.id !== undefined

    function directionName(id) {
        return id === "front" ? qsTr("front") : id === "back" ? qsTr("back")
             : id === "left" ? qsTr("left") : id === "right" ? qsTr("right") : id
    }
    function poseName(id) {
        return id === "stand" ? qsTr("standing") : id === "walk" ? qsTr("walking")
             : id === "walk-b" ? qsTr("walking, other foot") : id === "arms-raised" ? qsTr("arms raised")
             : id === "jump" ? qsTr("jumping") : id === "lying" ? qsTr("lying") : id
    }
    function motionName(id) {
        return id === "walk" ? qsTr("Walk") : id === "idle" ? qsTr("Idle")
             : id === "bounce" ? qsTr("Bounce") : id === "attack" ? qsTr("Attack") : id
    }

    // Which kept frame shows: forward, or forward and back.
    property int tick: 0
    readonly property int shown: {
        const n = screen.hasCycle ? screen.cycle.count : 0
        if (n <= 1)
            return 0
        if (!screen.cycle.pingpong)
            return tick % n
        const t = tick % (2 * n - 2)
        return t < n ? t : 2 * n - 2 - t
    }
    Timer {
        interval: Math.max(40, screen.hasCycle ? screen.cycle.duration : 100)
        running: screen.visible && screen.hasCycle
        repeat: true
        onTriggered: screen.tick++
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        // The sprites a clip can start from.
        Rectangle {
            Layout.preferredWidth: 220
            Layout.fillHeight: true
            color: "#121215"

            ListView {
                id: list
                anchors.fill: parent
                anchors.margins: 8
                clip: true
                spacing: 4
                model: animation.sprites
                currentIndex: animation.spriteIndex
                onCurrentIndexChanged: positionViewAtIndex(currentIndex, ListView.Contain)
                delegate: Rectangle {
                    required property var modelData
                    required property int index
                    width: list.width
                    height: 64
                    radius: theme.radius
                    color: index === animation.spriteIndex ? "#24242a" : "transparent"
                    border.width: index === animation.spriteIndex ? 1 : 0
                    border.color: Material.accent

                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 6
                        spacing: 8
                        PixelImage {
                            Layout.preferredWidth: 52
                            Layout.preferredHeight: 52
                            source: modelData.image
                        }
                        Label {
                            Layout.fillWidth: true
                            text: {
                                const who = modelData.name !== "" ? modelData.name : modelData.description
                                return modelData.pose === "" ? who
                                       : qsTr("%1, %2 %3").arg(who).arg(screen.directionName(modelData.direction))
                                                           .arg(screen.poseName(modelData.pose))
                            }
                            elide: Text.ElideRight
                            maximumLineCount: 2
                            wrapMode: Text.Wrap
                            font.pixelSize: 13
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: animation.spriteIndex = index
                    }
                }
            }

            Label {
                anchors.centerIn: parent
                width: parent.width - 32
                visible: animation.sprites.length === 0
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignHCenter
                color: "#9a9aa0"
                text: qsTr("No kept sprites yet. K keeps one on the Sprites or Characters screen; N keeps it and comes here.")
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            SetupPanel {
                anchors.fill: parent
                visible: screen.setupNeeded
                kind: "video"
            }

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 16
                spacing: 12
                visible: !screen.setupNeeded

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    Label { text: qsTr("Motion"); color: "#9a9aa0" }
                    Repeater {
                        model: animation.motions
                        delegate: Button {
                            Material.roundedScale: theme.radius
                            required property string modelData
                            required property int index
                            text: screen.motionName(modelData)
                            flat: index !== animation.motionIndex
                            highlighted: index === animation.motionIndex
                            focusPolicy: Qt.NoFocus
                            onClicked: animation.stepMotion(index - animation.motionIndex)
                        }
                    }
                    Label { text: qsTr("Clip"); color: "#9a9aa0"; Layout.leftMargin: 16 }
                    ComboBox {
                        Material.roundedScale: theme.radius
                        Layout.preferredWidth: 150
                        focusPolicy: Qt.NoFocus
                        model: animation.frameCounts.map((n) => qsTr("%1 frames").arg(Number(n).toLocaleString(Qt.locale(), 'f', 0)))
                        currentIndex: animation.frameCounts.indexOf(animation.frames)
                        onActivated: (index) => animation.frames = animation.frameCounts[index]
                    }
                    Item { Layout.fillWidth: true }
                    Button {
                        Material.roundedScale: theme.radius
                        text: qsTr("Animate  Space")
                        highlighted: true
                        enabled: animation.canRun && !animation.running
                        focusPolicy: Qt.NoFocus
                        onClicked: animation.animate()
                    }
                    Button {
                        Material.roundedScale: theme.radius
                        text: qsTr("Stop  Esc")
                        visible: animation.running
                        focusPolicy: Qt.NoFocus
                        onClicked: animation.cancel()
                    }
                }

                // What it costs and whether it can run, before Space.
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    visible: text !== ""
                    color: animation.canRun ? "#c8c8ce" : "#ffb4a9"
                    // A refusal says what is short itself; otherwise the cost.
                    text: animation.running ? "" : animation.canRun ? animation.memoryText : animation.readiness
                }
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    visible: animation.note !== "" && !animation.running
                    color: "#9a9aa0"
                    text: animation.note
                }

                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    Column {
                        anchors.centerIn: parent
                        spacing: 12
                        visible: animation.running
                        BusyIndicator { anchors.horizontalCenter: parent.horizontalCenter; running: parent.visible }
                        Label {
                            anchors.horizontalCenter: parent.horizontalCenter
                            color: "#c8c8ce"
                            text: animation.stageText
                        }
                    }

                    Label {
                        anchors.centerIn: parent
                        width: Math.min(parent.width - 64, 560)
                        visible: !animation.running && screen.clip.id === undefined
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        color: "#9a9aa0"
                        font.pixelSize: 15
                        text: qsTr("Space draws a clip of the sprite with the video model, then picks a cycle from it in the sprite's palette.")
                    }

                    ColumnLayout {
                        anchors.fill: parent
                        visible: !animation.running && screen.clip.id !== undefined
                        spacing: 12

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            spacing: 16

                            // The cycle, playing.
                            Rectangle {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                radius: theme.radius
                                color: "#16161a"
                                border.color: "#2a2a30"
                                PixelImage {
                                    anchors.fill: parent
                                    anchors.margins: 12
                                    visible: screen.hasCycle
                                    source: screen.hasCycle ? screen.cycle.image : ""
                                    region: screen.hasCycle ? Qt.rect(screen.shown * screen.cycle.frameWidth, 0,
                                                                      screen.cycle.frameWidth, screen.cycle.frameHeight)
                                                            : Qt.rect(0, 0, 0, 0)
                                }
                                Label {
                                    anchors.centerIn: parent
                                    width: parent.width - 32
                                    visible: !screen.hasCycle
                                    wrapMode: Text.Wrap
                                    horizontalAlignment: Text.AlignHCenter
                                    color: "#ffb4a9"
                                    text: screen.cycle.error || ""
                                }
                                BusyIndicator {
                                    anchors.right: parent.right
                                    anchors.top: parent.top
                                    anchors.margins: 8
                                    running: animation.remaking
                                    visible: running
                                }
                                Rectangle {
                                    anchors.left: parent.left
                                    anchors.top: parent.top
                                    anchors.margins: 10
                                    visible: screen.cycle.kept === true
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
                            }

                            // What the cycle is.
                            // Its labels fill it, which would make it share the row
                            // with the player; it keeps a fixed width instead.
                            ColumnLayout {
                                Layout.preferredWidth: 280
                                Layout.fillWidth: false
                                Layout.alignment: Qt.AlignTop
                                spacing: 8
                                visible: screen.hasCycle
                                Label {
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    color: "#c8c8ce"
                                    text: {
                                        translator.language
                                        if (!screen.hasCycle)
                                            return ""
                                        const locale = Qt.locale()
                                        const n = (v) => Number(v).toLocaleString(locale, 'f', 0)
                                        return qsTr("%1 frames from frame %2, over a loop of %3%4")
                                            .arg(n(screen.cycle.count)).arg(n(screen.cycle.start))
                                            .arg(n(screen.cycle.period))
                                            .arg(screen.cycle.found ? "" : qsTr(" (no shorter loop found)"))
                                    }
                                }
                                Label {
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    color: "#c8c8ce"
                                    text: screen.cycle.pingpong ? qsTr("Plays forward and back") : qsTr("Plays forward")
                                }
                                Label {
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    color: "#9a9aa0"
                                    text: {
                                        translator.language
                                        if (!screen.hasCycle)
                                            return ""
                                        const locale = Qt.locale()
                                        return qsTr("Flicker %1% before the hold, %2% after")
                                            .arg(Number(screen.cycle.flickerBefore * 100).toLocaleString(locale, 'f', 1))
                                            .arg(Number(screen.cycle.flicker * 100).toLocaleString(locale, 'f', 1))
                                    }
                                }
                                Label {
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    color: "#9a9aa0"
                                    text: qsTr("[ ] first frame, - = loop, , . frames kept, B playing order, K keeps it.")
                                }
                            }
                        }

                        // The clip, frame by frame, the cycle's frames marked.
                        Flickable {
                            Layout.fillWidth: true
                            Layout.preferredHeight: Math.min(strip.implicitHeight, 200)
                            contentHeight: strip.implicitHeight
                            clip: true
                            Flow {
                                id: strip
                                width: parent.width
                                spacing: 3
                                Repeater {
                                    model: screen.clip.frames || 0
                                    delegate: Rectangle {
                                        required property int index
                                        readonly property bool inCycle: screen.hasCycle && screen.cycle.frames.indexOf(index) >= 0
                                        readonly property bool playing: screen.hasCycle && screen.cycle.frames[screen.shown] === index
                                        width: 56
                                        height: 56
                                        color: "#16161a"
                                        radius: Math.min(4, theme.radius)
                                        border.width: inCycle ? 2 : 0
                                        border.color: playing ? "white" : Material.accent
                                        opacity: inCycle ? 1 : 0.55
                                        PixelImage {
                                            anchors.fill: parent
                                            anchors.margins: 3
                                            checker: false
                                            source: screen.clip.image
                                            region: Qt.rect((index % screen.clip.columns) * screen.clip.frameWidth,
                                                            Math.floor(index / screen.clip.columns) * screen.clip.frameHeight,
                                                            screen.clip.frameWidth, screen.clip.frameHeight)
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
