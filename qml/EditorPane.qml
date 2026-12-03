import QtQuick
import QtQuick.Controls
import ChuiIde

Rectangle {
    id: pane
    // Фон даёт островок; панель лишь лежит поверх него.
    color: "transparent"

    property var controller: null

    CodeEditorView {
        id: editor
        objectName: "codeEditor"
        anchors.fill: parent
        anchors.margins: 4
        document: pane.controller ? pane.controller.activeDocument : null
        visible: pane.controller && pane.controller.tabCount > 0
    }

    Text {
        anchors.centerIn: parent
        visible: !(pane.controller && pane.controller.tabCount > 0)
        text: qsTr("Нет открытых файлов")
        color: Theme.textDim
        font.pixelSize: Theme.fontSize + 1
    }
}
