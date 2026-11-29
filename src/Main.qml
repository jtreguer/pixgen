import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The window (docs/design.md section 8): three screens, a status line, and
// every key binding. Layout and keys only; the desks hold the state.
ApplicationWindow {
    id: win
    width: 1280
    height: 860
    minimumWidth: 900
    minimumHeight: 620
    visible: true
    title: "pixgen"
    color: "#0e0e10"

    Material.theme: Material.Dark
    Material.accent: theme.accent
    Material.roundedScale: theme.radius

    // "sprites", "characters" or "animation".
    property string screen: "sprites"
    property bool helpVisible: false
    property bool fullView: false
    property bool showRaw: false
    property bool quitting: false
    // The selection on each screen: a draft, a candidate, or a sheet's cell.
    property int spriteSelected: 0
    property int poseSelected: 0
    property int cellSelected: 0

    readonly property var desk: screen === "sprites" ? sprites : screen === "characters" ? characters : animation
    readonly property bool typing: spritesScreen.typing
    readonly property bool dialogOpen: quitDialog.opened || nameDialog.opened
    // Single-letter keys are off while the user types or a dialog is up;
    // under the help only ? and Q act, so nothing changes out of sight.
    readonly property bool keysFree: !typing && !dialogOpen
    readonly property bool actionKeysFree: keysFree && !helpVisible
    readonly property bool spriteKeys: actionKeysFree && screen === "sprites"
    readonly property bool characterKeys: actionKeysFree && screen === "characters"
    readonly property bool animationKeys: actionKeysFree && screen === "animation"
    readonly property int unkept: sprites.unkept + characters.unkept + animation.unkept

    readonly property var selectedSprite: sprites.drafts.length > spriteSelected ? sprites.drafts[spriteSelected] : null
    readonly property var selectedPose: characters.mode === "poses" && characters.candidates.length > poseSelected
                                        ? characters.candidates[poseSelected] : null
    // What F shows: a sprite (or its raw image with O), a sheet, or a cycle.
    readonly property var fullSource: {
        if (screen === "sprites" && selectedSprite)
            return showRaw || selectedSprite.sprite === "" ? selectedSprite.raw : selectedSprite.sprite
        if (screen === "characters" && characters.mode === "poses" && selectedPose)
            return showRaw || selectedPose.sprite === "" ? selectedPose.raw : selectedPose.sprite
        if (screen === "characters" && characters.mode === "sheet")
            return characters.sheet.image || ""
        if (screen === "animation")
            return animation.cycle.image || ""
        return ""
    }

    function openScreen(name) {
        helpVisible = false
        fullView = false
        screen = name
        if (name === "animation") {
            backend.refreshMemory()
            animation.refresh()
        }
        spritesScreen.leaveField()
    }

    function requestQuit() {
        if (backend.busy || unkept > 0) {
            quitDialog.open()
            return
        }
        quitting = true
        Qt.quit()
    }

    function move(dx, dy) {
        if (screen === "sprites") {
            const n = sprites.drafts.length
            const column = spriteSelected % 2 + dx, row = Math.floor(spriteSelected / 2) + dy
            if (column >= 0 && column <= 1 && row >= 0 && row * 2 + column < n)
                spriteSelected = row * 2 + column
        } else if (screen === "characters" && characters.mode === "poses") {
            const next = poseSelected + dx
            if (next >= 0 && next < characters.candidates.length)
                poseSelected = next
        } else if (screen === "characters" && characters.mode === "sheet") {
            const columns = characters.sheet.columns || 4, rows = characters.sheet.rows || 4
            const column = cellSelected % columns + dx, row = Math.floor(cellSelected / columns) + dy
            if (column >= 0 && column < columns && row >= 0 && row < rows)
                cellSelected = row * columns + column
        }
    }

    function keep() {
        if (screen === "sprites")
            sprites.keep(spriteSelected)
        else if (screen === "characters")
            characters.mode === "sheet" ? characters.keepSheet() : characters.keep(poseSelected)
        else
            animation.keep()
    }

    function animateSelected() {
        const id = screen === "sprites" ? sprites.keepForAnimation(spriteSelected)
                                        : characters.keepForAnimation(poseSelected)
        if (id !== "") {
            animation.select(id)
            openScreen("animation")
        }
    }

    function askCharacterName() {
        if (!selectedSprite || selectedSprite.spriteId === "")
            return
        nameDialog.index = spriteSelected
        nameField.text = sprites.suggestedName(spriteSelected)
        nameDialog.open()
    }

    onClosing: (close) => {
        if ((backend.busy || unkept > 0) && !quitting) {
            close.accepted = false
            quitDialog.open()
        }
    }

    // A new job starts with its first draft selected and the drafts shown.
    readonly property bool spritesRunning: sprites.running
    onSpritesRunningChanged: if (spritesRunning) { spriteSelected = 0; fullView = false }
    readonly property bool charactersRunning: characters.running
    onCharactersRunningChanged: if (charactersRunning) { poseSelected = 0; cellSelected = 0; fullView = false }

    Shortcut { sequence: "?"; context: Qt.ApplicationShortcut; enabled: win.keysFree; onActivated: win.helpVisible = !win.helpVisible }
    Shortcut { sequence: "Q"; context: Qt.ApplicationShortcut; enabled: win.keysFree; onActivated: win.requestQuit() }
    Shortcut { sequence: "1"; context: Qt.ApplicationShortcut; enabled: win.actionKeysFree; onActivated: win.openScreen("sprites") }
    Shortcut { sequence: "2"; context: Qt.ApplicationShortcut; enabled: win.actionKeysFree; onActivated: win.openScreen("characters") }
    Shortcut { sequence: "3"; context: Qt.ApplicationShortcut; enabled: win.actionKeysFree; onActivated: win.openScreen("animation") }
    Shortcut {
        sequence: "Space"
        context: Qt.ApplicationShortcut
        enabled: win.actionKeysFree && !win.fullView
        onActivated: win.screen === "sprites" ? sprites.draw() : win.screen === "characters" ? characters.drawPoses() : animation.animate()
    }
    Shortcut { sequence: "R"; context: Qt.ApplicationShortcut; enabled: win.actionKeysFree && !win.fullView; onActivated: win.desk.rerun() }
    Shortcut { sequence: "K"; context: Qt.ApplicationShortcut; enabled: win.actionKeysFree; onActivated: win.keep() }
    Shortcut {
        sequence: "F"
        context: Qt.ApplicationShortcut
        enabled: win.actionKeysFree
        onActivated: win.fullView = !win.fullView && win.fullSource !== ""
    }
    Shortcut { sequence: "O"; context: Qt.ApplicationShortcut; enabled: win.actionKeysFree && win.screen !== "animation"; onActivated: win.showRaw = !win.showRaw }
    Shortcut { sequence: "Left"; context: Qt.ApplicationShortcut; enabled: win.actionKeysFree && !win.fullView; onActivated: win.move(-1, 0) }
    Shortcut { sequence: "Right"; context: Qt.ApplicationShortcut; enabled: win.actionKeysFree && !win.fullView; onActivated: win.move(1, 0) }
    Shortcut { sequence: "Up"; context: Qt.ApplicationShortcut; enabled: win.actionKeysFree && !win.fullView; onActivated: win.move(0, -1) }
    Shortcut { sequence: "Down"; context: Qt.ApplicationShortcut; enabled: win.actionKeysFree && !win.fullView; onActivated: win.move(0, 1) }

    // Sprites.
    Shortcut { sequence: "E"; context: Qt.ApplicationShortcut; enabled: win.spriteKeys; onActivated: spritesScreen.editDescription() }
    Shortcut { sequence: "-"; context: Qt.ApplicationShortcut; enabled: win.spriteKeys; onActivated: sprites.stepSize(-1) }
    Shortcut { sequences: ["=", "+"]; context: Qt.ApplicationShortcut; enabled: win.spriteKeys; onActivated: sprites.stepSize(1) }
    Shortcut { sequence: "P"; context: Qt.ApplicationShortcut; enabled: win.spriteKeys; onActivated: sprites.stepPalette(1) }
    Shortcut { sequence: "Shift+P"; context: Qt.ApplicationShortcut; enabled: win.spriteKeys; onActivated: sprites.stepPalette(-1) }
    Shortcut { sequence: "B"; context: Qt.ApplicationShortcut; enabled: win.spriteKeys; onActivated: sprites.toggleBackground() }
    Shortcut { sequence: "C"; context: Qt.ApplicationShortcut; enabled: win.spriteKeys; onActivated: win.askCharacterName() }
    Shortcut { sequence: "N"; context: Qt.ApplicationShortcut; enabled: win.spriteKeys || (win.characterKeys && characters.mode === "poses"); onActivated: win.animateSelected() }

    // Characters.
    Shortcut { sequence: "PgUp"; context: Qt.ApplicationShortcut; enabled: win.characterKeys; onActivated: characters.stepCharacter(-1) }
    Shortcut { sequence: "PgDown"; context: Qt.ApplicationShortcut; enabled: win.characterKeys; onActivated: characters.stepCharacter(1) }
    Shortcut { sequence: "D"; context: Qt.ApplicationShortcut; enabled: win.characterKeys; onActivated: characters.stepDirection(1) }
    Shortcut { sequence: "Shift+D"; context: Qt.ApplicationShortcut; enabled: win.characterKeys; onActivated: characters.stepDirection(-1) }
    Shortcut { sequence: "P"; context: Qt.ApplicationShortcut; enabled: win.characterKeys; onActivated: characters.stepPose(1) }
    Shortcut { sequence: "Shift+P"; context: Qt.ApplicationShortcut; enabled: win.characterKeys; onActivated: characters.stepPose(-1) }
    Shortcut { sequence: "W"; context: Qt.ApplicationShortcut; enabled: win.characterKeys; onActivated: characters.drawSheet() }
    Shortcut { sequence: "["; context: Qt.ApplicationShortcut; enabled: win.characterKeys; onActivated: characters.swapCell(win.cellSelected, -1) }
    Shortcut { sequence: "]"; context: Qt.ApplicationShortcut; enabled: win.characterKeys; onActivated: characters.swapCell(win.cellSelected, 1) }

    // Animation.
    Shortcut { sequence: "PgUp"; context: Qt.ApplicationShortcut; enabled: win.animationKeys; onActivated: animation.stepSprite(-1) }
    Shortcut { sequence: "PgDown"; context: Qt.ApplicationShortcut; enabled: win.animationKeys; onActivated: animation.stepSprite(1) }
    Shortcut { sequence: "M"; context: Qt.ApplicationShortcut; enabled: win.animationKeys; onActivated: animation.stepMotion(1) }
    Shortcut { sequence: "Shift+M"; context: Qt.ApplicationShortcut; enabled: win.animationKeys; onActivated: animation.stepMotion(-1) }
    Shortcut { sequence: "["; context: Qt.ApplicationShortcut; enabled: win.animationKeys; onActivated: animation.moveStart(-1) }
    Shortcut { sequence: "]"; context: Qt.ApplicationShortcut; enabled: win.animationKeys; onActivated: animation.moveStart(1) }
    Shortcut { sequence: "-"; context: Qt.ApplicationShortcut; enabled: win.animationKeys; onActivated: animation.stepPeriod(-1) }
    Shortcut { sequences: ["=", "+"]; context: Qt.ApplicationShortcut; enabled: win.animationKeys; onActivated: animation.stepPeriod(1) }
    Shortcut { sequence: ","; context: Qt.ApplicationShortcut; enabled: win.animationKeys; onActivated: animation.stepPick(-1) }
    Shortcut { sequence: "."; context: Qt.ApplicationShortcut; enabled: win.animationKeys; onActivated: animation.stepPick(1) }
    Shortcut { sequence: "B"; context: Qt.ApplicationShortcut; enabled: win.animationKeys; onActivated: animation.togglePingpong() }

    // Esc closes what is open, leaves the text field, or stops the job, in
    // that order. Dialogs handle their own Esc.
    Shortcut {
        sequence: "Esc"
        context: Qt.ApplicationShortcut
        enabled: !win.dialogOpen
        onActivated: {
            if (win.helpVisible)
                win.helpVisible = false
            else if (win.fullView)
                win.fullView = false
            else if (win.typing)
                spritesScreen.leaveField()
            else if (win.desk.running)
                win.desk.cancel()
        }
    }

    // Right-to-left languages mirror the window; the Translator sets the
    // application's layout direction.
    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            TopBar {
                Layout.fillWidth: true
                screen: win.screen
                onOpen: (name) => win.openScreen(name)
            }

            StackLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                currentIndex: win.screen === "sprites" ? 0 : win.screen === "characters" ? 1 : 2

                SpritesScreen {
                    id: spritesScreen
                    selected: win.spriteSelected
                    showRaw: win.showRaw
                    onSelect: (index) => win.spriteSelected = index
                    onOpen: (index) => { win.spriteSelected = index; win.fullView = win.fullSource !== "" }
                }
                CharactersScreen {
                    poseSelected: win.poseSelected
                    cellSelected: win.cellSelected
                    showRaw: win.showRaw
                    onSelectPose: (index) => win.poseSelected = index
                    onSelectCell: (index) => win.cellSelected = index
                    onOpen: win.fullView = win.fullSource !== ""
                }
                AnimationScreen {}
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                Layout.topMargin: 6
                Layout.bottomMargin: 8
                spacing: 16

                Label {
                    Layout.fillWidth: true
                    text: backend.status
                    wrapMode: Text.Wrap
                    maximumLineCount: 3
                    elide: Text.ElideRight
                    color: backend.statusIsError ? "#ffb4a9" : "#9a9aa0"
                }
                Label {
                    text: win.desk.estimate
                    color: "#9a9aa0"
                }
            }
        }

        FullView {
            anchors.fill: parent
            visible: win.fullView && win.fullSource !== ""
            source: win.fullSource
            onClosed: win.fullView = false
        }

        HelpOverlay {
            anchors.fill: parent
            visible: win.helpVisible
            screen: win.screen
        }
    }

    Dialog {
        id: quitDialog
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("Quit pixgen?")
        width: Math.min(win.width - 64, 480)
        Overlay.modal: Rectangle { color: "#a0000000" }

        Label {
            width: parent.width
            wrapMode: Text.Wrap
            text: backend.gpuJob !== ""
                  ? qsTr("A job is running. Quitting stops it, and what it made is not kept.")
                  : backend.downloading
                    ? qsTr("A download is running. Quitting pauses it; it resumes where it stopped next time.")
                    : qsTr("%n drafts were not kept. Quitting removes them; K keeps a draft.", "", win.unkept)
        }

        footer: DialogButtonBox {
            Button {
                Material.roundedScale: theme.radius
                text: qsTr("Keep working")
                flat: true
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
            Button {
                Material.roundedScale: theme.radius
                text: qsTr("Quit")
                highlighted: true
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
        }
        onAccepted: {
            backend.stopAll()
            win.quitting = true
            Qt.quit()
        }
    }

    Dialog {
        id: nameDialog
        property int index: -1
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("Make a character")
        width: Math.min(win.width - 64, 480)
        Overlay.modal: Rectangle { color: "#a0000000" }
        onOpened: { nameField.forceActiveFocus(); nameField.selectAll() }

        function accept() {
            if (nameField.text.trim() === "")
                return
            const id = sprites.makeCharacter(nameDialog.index, nameField.text)
            nameDialog.close()
            if (id !== "") {
                characters.select(id)
                win.openScreen("characters")
            }
        }

        ColumnLayout {
            width: parent.width
            spacing: 12
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: "#c8c8ce"
                text: qsTr("The sprite is kept, its palette is locked, and its raw image becomes the reference for new poses.")
            }
            TextField {
                Material.roundedScale: theme.radius
                id: nameField
                Layout.fillWidth: true
                placeholderText: qsTr("Name")
                onAccepted: nameDialog.accept()
            }
        }

        footer: DialogButtonBox {
            Button {
                Material.roundedScale: theme.radius
                text: qsTr("Cancel")
                flat: true
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
            Button {
                Material.roundedScale: theme.radius
                text: qsTr("Make the character")
                highlighted: true
                enabled: nameField.text.trim() !== ""
                onClicked: nameDialog.accept()
            }
        }
    }
}
