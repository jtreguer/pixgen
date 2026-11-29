import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// What a model needs before it runs here (docs/design.md section 7.1): the
// engine, then the files to download with each licence and its class, the
// size and the disk space, and for video the memory. Nothing downloads
// until the button is pressed.
Item {
    id: panel
    // "image" or "video".
    property string kind: "image"
    readonly property var setup: kind === "video" ? backend.videoSetup : backend.imageSetup
    readonly property bool mine: backend.downloadKind === kind

    Rectangle {
        anchors.centerIn: parent
        width: Math.min(parent.width - 48, 680)
        height: Math.min(parent.height - 32, column.implicitHeight + 48)
        radius: theme.radius
        color: "#16161a"
        border.color: "#2a2a30"

        ScrollView {
            anchors.fill: parent
            anchors.margins: 24
            clip: true
            contentWidth: availableWidth

            ColumnLayout {
                id: column
                width: parent.width
                spacing: 12

                Label {
                    Layout.fillWidth: true
                    font.pixelSize: 18
                    font.bold: true
                    wrapMode: Text.Wrap
                    text: backend.engineChecking ? qsTr("Checking the engine and the GPU")
                          : !backend.engineReady ? qsTr("The engine cannot run")
                          : panel.kind === "video" ? qsTr("Animation needs the video model")
                          : qsTr("pixgen needs its image model")
                }

                Label {
                    Layout.fillWidth: true
                    visible: !backend.engineChecking && !backend.engineReady
                    wrapMode: Text.Wrap
                    color: "#ffb4a9"
                    text: backend.engineProblem
                }
                Button {
                    Material.roundedScale: theme.radius
                    visible: !backend.engineChecking && !backend.engineReady
                    text: qsTr("Check again")
                    onClicked: backend.recheckEngine()
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    visible: backend.engineReady
                    spacing: 10

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: "#c8c8ce"
                        text: backend.gpuText + (backend.memoryText ? "; " + backend.memoryText : "")
                    }
                    Label {
                        Layout.fillWidth: true
                        visible: panel.setup.ramText !== ""
                        wrapMode: Text.Wrap
                        color: panel.setup.ramEnough ? "#c8c8ce" : "#ffb4a9"
                        text: panel.setup.ramText + (panel.setup.ramEnough ? ""
                              : " " + qsTr("Close other programs, or add memory; sprites and walk sheets work without it."))
                    }

                    Repeater {
                        model: panel.setup.items || []
                        delegate: ColumnLayout {
                            required property var modelData
                            Layout.fillWidth: true
                            spacing: 2
                            Label {
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                font.bold: true
                                text: modelData.title
                            }
                            Label {
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                color: modelData.cls === "sellable" ? "#9a9aa0" : "#ffb4a9"
                                // The class is a fixed word; the summary is the publisher's terms in short.
                                text: qsTr("Licence %1 (%2). %3").arg(modelData.licence)
                                          .arg(modelData.cls === "sellable" ? qsTr("you may sell what it makes")
                                               : modelData.cls === "restricted" ? qsTr("conditions apply")
                                               : qsTr("not for a game that is sold"))
                                          .arg(modelData.summary)
                            }
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: panel.setup.size + (panel.setup.disk ? "; " + panel.setup.disk : "")
                        color: panel.setup.fits ? "#c8c8ce" : "#ffb4a9"
                    }

                    ProgressBar {
                        Layout.fillWidth: true
                        visible: panel.mine
                        from: 0
                        to: 1
                        value: backend.downloadFraction
                    }
                    Label {
                        visible: panel.mine
                        color: "#9a9aa0"
                        text: backend.downloadText
                    }

                    RowLayout {
                        spacing: 12
                        Button {
                            Material.roundedScale: theme.radius
                            text: panel.mine ? qsTr("Pause") : qsTr("Download")
                            highlighted: !panel.mine
                            enabled: panel.mine || (!backend.downloading && panel.setup.fits)
                            onClicked: panel.mine ? backend.pauseDownload() : backend.startDownload(panel.kind)
                        }
                        Label {
                            Layout.fillWidth: true
                            visible: backend.downloading && !panel.mine
                            wrapMode: Text.Wrap
                            color: "#9a9aa0"
                            text: qsTr("Another download is running.")
                        }
                    }
                }
            }
        }
    }
}
