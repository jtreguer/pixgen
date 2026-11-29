import QtQuick
import QtQuick.Controls
import Pixgen

// One image as large as the window allows, at a whole zoom. F, Esc or a
// click closes it.
Rectangle {
    id: view
    property string source
    signal closed()

    color: "#f00e0e10"

    PixelImage {
        id: picture
        anchors.fill: parent
        anchors.margins: 32
        anchors.bottomMargin: 56
        source: view.source
    }

    Label {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 18
        color: "#9a9aa0"
        text: {
            translator.language
            const locale = Qt.locale()
            return qsTr("%1 × %2 at %3×").arg(Number(picture.imageSize.width).toLocaleString(locale, 'f', 0))
                                         .arg(Number(picture.imageSize.height).toLocaleString(locale, 'f', 0))
                                         .arg(Number(picture.zoom).toLocaleString(locale, 'f', picture.zoom >= 1 ? 0 : 2))
        }
    }

    MouseArea {
        anchors.fill: parent
        onClicked: view.closed()
    }
}
