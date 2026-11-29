import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The Sprites screen (docs/design.md section 7.2): the description, size,
// palette and background, and the four drafts.
Item {
    id: screen
    property int selected: 0
    property bool showRaw: false
    readonly property bool typing: description.activeFocus
    readonly property bool setupNeeded: !backend.engineReady || !backend.imageSetup.installed
    signal select(int index)
    signal open(int index)

    function editDescription() { description.forceActiveFocus() }
    function leaveField() { focusSink.forceActiveFocus() }

    Item { id: focusSink; focus: true }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 12

            TextField {

                Material.roundedScale: theme.radius
                id: description
                Layout.fillWidth: true
                placeholderText: qsTr("What the sprite shows, such as knight with a lantern")
                text: sprites.description
                onTextEdited: sprites.description = text
                onAccepted: {
                    screen.leaveField()
                    sprites.draw()
                }
            }
            Button {
                Material.roundedScale: theme.radius
                text: qsTr("Draw  Space")
                highlighted: true
                enabled: sprites.canRun && !sprites.running
                focusPolicy: Qt.NoFocus
                onClicked: sprites.draw()
            }
            Button {
                Material.roundedScale: theme.radius
                text: qsTr("Stop  Esc")
                visible: sprites.running
                focusPolicy: Qt.NoFocus
                onClicked: sprites.cancel()
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Label { text: qsTr("Size"); color: "#9a9aa0"; Layout.rightMargin: 4 }
            Repeater {
                model: sprites.sizes
                delegate: Button {
                    Material.roundedScale: theme.radius
                    required property int modelData
                    text: Number(modelData).toLocaleString(Qt.locale(), 'f', 0)
                    flat: sprites.size !== modelData
                    highlighted: sprites.size === modelData
                    focusPolicy: Qt.NoFocus
                    onClicked: sprites.size = modelData
                }
            }

            Label { text: qsTr("Palette"); color: "#9a9aa0"; Layout.leftMargin: 16 }
            ComboBox {
                Material.roundedScale: theme.radius
                id: paletteBox
                Layout.preferredWidth: 260
                focusPolicy: Qt.NoFocus
                model: backend.palettes.map((p, i) => i === 0 ? qsTr("Extracted, up to 32 colours") : p.name)
                currentIndex: sprites.paletteIndex
                onActivated: (index) => sprites.paletteIndex = index
                ToolTip.visible: hovered
                ToolTip.delay: 600
                ToolTip.text: qsTr("Palette files (.gpl, .hex) in %1 are listed here.").arg(backend.palettesFolder)
            }
            Row {
                spacing: 1
                visible: sprites.paletteIndex > 0
                Repeater {
                    model: sprites.paletteIndex > 0 ? backend.palettes[sprites.paletteIndex].colors.slice(0, 32) : []
                    delegate: Rectangle {
                        required property string modelData
                        width: 10
                        height: 20
                        color: modelData
                    }
                }
            }

            Item { Layout.fillWidth: true }

            Button {

                Material.roundedScale: theme.radius
                text: sprites.background === "green" ? qsTr("On green  B") : qsTr("On magenta  B")
                flat: true
                focusPolicy: Qt.NoFocus
                onClicked: sprites.toggleBackground()
                ToolTip.visible: hovered
                ToolTip.delay: 600
                ToolTip.text: qsTr("The flat colour the model draws on, removed afterwards. Green suits magenta and pink subjects.")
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

            GridLayout {
                anchors.fill: parent
                visible: !screen.setupNeeded && sprites.drafts.length > 0
                columns: 2
                rowSpacing: 12
                columnSpacing: 12

                Repeater {
                    model: sprites.drafts
                    delegate: DraftTile {
                        required property var modelData
                        required property int index
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        draft: modelData
                        selected: index === screen.selected
                        showRaw: screen.showRaw
                        onClicked: screen.select(index)
                        onDoubleClicked: screen.open(index)
                    }
                }
            }

            Label {
                anchors.centerIn: parent
                width: Math.min(parent.width - 64, 560)
                visible: !screen.setupNeeded && sprites.drafts.length === 0
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                color: "#9a9aa0"
                font.pixelSize: 15
                text: sprites.canRun
                      ? qsTr("Space draws four sprites of the description. K keeps one, C makes it a character, N animates it.")
                      : sprites.readiness
            }
        }

        Label {
            Layout.fillWidth: true
            visible: !screen.setupNeeded && !sprites.canRun && sprites.drafts.length > 0 && !sprites.running
            wrapMode: Text.Wrap
            color: "#ffb4a9"
            text: sprites.readiness
        }
    }
}
