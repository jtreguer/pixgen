import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import Pixgen

// The Characters screen (docs/design.md section 7.3): the characters, the
// chosen one with its palette and kept work, its poses and its walk sheet.
Item {
    id: screen
    property int poseSelected: 0
    property int cellSelected: 0
    property bool showRaw: false
    readonly property bool setupNeeded: !backend.engineReady || !backend.imageSetup.installed
    readonly property var chosen: characters.character
    signal selectPose(int index)
    signal selectCell(int index)
    signal open()

    // Directions and poses by name in the user's language; the ids stay as
    // the commands and sidecars spell them.
    function directionName(id) {
        return id === "front" ? qsTr("Front") : id === "back" ? qsTr("Back")
             : id === "left" ? qsTr("Left") : id === "right" ? qsTr("Right") : id
    }
    function poseName(id) {
        return id === "stand" ? qsTr("Standing") : id === "walk" ? qsTr("Walking")
             : id === "walk-b" ? qsTr("Walking, other foot") : id === "arms-raised" ? qsTr("Arms raised")
             : id === "jump" ? qsTr("Jumping") : id === "lying" ? qsTr("Lying") : id
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        // The characters.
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
                model: backend.characters
                currentIndex: characters.characterIndex
                delegate: Rectangle {
                    required property var modelData
                    required property int index
                    width: list.width
                    height: 64
                    radius: theme.radius
                    color: index === characters.characterIndex ? "#24242a" : "transparent"
                    border.width: index === characters.characterIndex ? 1 : 0
                    border.color: Material.accent

                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 6
                        spacing: 8
                        PixelImage {
                            Layout.preferredWidth: 52
                            Layout.preferredHeight: 52
                            source: modelData.sprite
                        }
                        Label {
                            Layout.fillWidth: true
                            text: modelData.name
                            elide: Text.ElideRight
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: characters.characterIndex = index
                    }
                }
            }

            Label {
                anchors.centerIn: parent
                width: parent.width - 32
                visible: backend.characters.length === 0
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignHCenter
                color: "#9a9aa0"
                text: qsTr("No characters yet. On the Sprites screen, C makes one of the selected sprite.")
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            SetupPanel {
                anchors.fill: parent
                visible: screen.setupNeeded
                kind: "image"
            }

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 16
                spacing: 12
                visible: !screen.setupNeeded && screen.chosen.id !== undefined

                // The character: its sprite, name, description and palette.
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 16
                    PixelImage {
                        Layout.preferredWidth: 96
                        Layout.preferredHeight: 96
                        source: screen.chosen.sprite || ""
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        Label {
                            text: screen.chosen.name || ""
                            font.pixelSize: 18
                            font.bold: true
                        }
                        Label {
                            Layout.fillWidth: true
                            text: screen.chosen.description || ""
                            color: "#c8c8ce"
                            wrapMode: Text.Wrap
                            maximumLineCount: 2
                            elide: Text.ElideRight
                        }
                        Flow {
                            Layout.fillWidth: true
                            spacing: 1
                            Repeater {
                                model: screen.chosen.colors || []
                                delegate: Rectangle {
                                    required property string modelData
                                    width: 12
                                    height: 12
                                    color: modelData
                                }
                            }
                        }
                    }
                }

                // The pose to draw.
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    Label { text: qsTr("Direction"); color: "#9a9aa0" }
                    Repeater {
                        model: characters.directions
                        delegate: Button {
                            Material.roundedScale: theme.radius
                            required property string modelData
                            required property int index
                            text: screen.directionName(modelData)
                            flat: index !== characters.directionIndex
                            highlighted: index === characters.directionIndex
                            focusPolicy: Qt.NoFocus
                            onClicked: characters.stepDirection(index - characters.directionIndex)
                        }
                    }
                    Label { text: qsTr("Pose"); color: "#9a9aa0"; Layout.leftMargin: 16 }
                    Repeater {
                        model: characters.poses
                        delegate: Button {
                            Material.roundedScale: theme.radius
                            required property string modelData
                            required property int index
                            text: screen.poseName(modelData)
                            flat: index !== characters.poseIndex
                            highlighted: index === characters.poseIndex
                            focusPolicy: Qt.NoFocus
                            onClicked: characters.stepPose(index - characters.poseIndex)
                        }
                    }
                    Item { Layout.fillWidth: true }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 12
                    Button {
                        Material.roundedScale: theme.radius
                        text: qsTr("Draw poses  Space")
                        highlighted: true
                        enabled: characters.canRun && !characters.running
                        focusPolicy: Qt.NoFocus
                        onClicked: characters.drawPoses()
                    }
                    Button {
                        Material.roundedScale: theme.radius
                        text: qsTr("Walk sheet  W")
                        enabled: characters.canRun && !characters.running
                        focusPolicy: Qt.NoFocus
                        onClicked: characters.drawSheet()
                    }
                    Button {
                        Material.roundedScale: theme.radius
                        text: qsTr("Stop  Esc")
                        visible: characters.running
                        focusPolicy: Qt.NoFocus
                        onClicked: characters.cancel()
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: characters.canRun || characters.running ? "#9a9aa0" : "#ffb4a9"
                        text: characters.running ? "" : characters.canRun ? characters.sheetEstimate : characters.readiness
                    }
                }

                // The work: four candidates, or the walk sheet.
                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    RowLayout {
                        anchors.fill: parent
                        visible: characters.mode === "poses"
                        spacing: 12
                        Repeater {
                            model: characters.candidates
                            delegate: DraftTile {
                                required property var modelData
                                required property int index
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                draft: modelData
                                selected: index === screen.poseSelected
                                showRaw: screen.showRaw
                                onClicked: screen.selectPose(index)
                                onDoubleClicked: { screen.selectPose(index); screen.open() }
                            }
                        }
                    }

                    SheetView {
                        anchors.fill: parent
                        visible: characters.mode === "sheet"
                        sheet: characters.sheet
                        cellSelected: screen.cellSelected
                        onSelectCell: (index) => screen.selectCell(index)
                    }

                    Label {
                        anchors.centerIn: parent
                        width: Math.min(parent.width - 64, 560)
                        visible: characters.mode === ""
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        color: "#9a9aa0"
                        font.pixelSize: 15
                        text: qsTr("Space draws four candidates of the pose; W draws a 4×4 walk sheet. Every pose keeps the character's palette.")
                    }
                }

                // What was kept of the character.
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 4
                    visible: characters.kept.length > 0
                    Label {
                        text: qsTr("Kept in the library")
                        color: "#9a9aa0"
                    }
                    ListView {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 76
                        orientation: ListView.Horizontal
                        spacing: 6
                        clip: true
                        model: characters.kept
                        delegate: Rectangle {
                            required property var modelData
                            width: 76
                            height: 76
                            radius: theme.radius
                            color: "#16161a"
                            border.color: "#2a2a30"
                            PixelImage {
                                anchors.fill: parent
                                anchors.margins: 4
                                source: modelData.image
                                // A cycle shows its first frame.
                                region: modelData.kind === "cycle" ? Qt.rect(0, 0, modelData.width, modelData.height) : Qt.rect(0, 0, 0, 0)
                            }
                            ToolTip.visible: keptArea.containsMouse
                            ToolTip.text: modelData.id
                            MouseArea { id: keptArea; anchors.fill: parent; hoverEnabled: true }
                        }
                    }
                }
            }
        }
    }
}
