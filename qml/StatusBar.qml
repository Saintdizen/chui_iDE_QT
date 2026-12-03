import QtQuick
import ChuiIde

Rectangle {
    id: bar
    // Прозрачна: фон и скругления рисует слой окна, иначе статусбар
    // закрывал бы нижние углы своим прямоугольником.
    color: "transparent"

    property var controller: null
    property string message: ""

    Text {
        id: leftText
        anchors.left: parent.left
        anchors.leftMargin: 10
        anchors.verticalCenter: parent.verticalCenter
        text: bar.message.length > 0 ? bar.message
                                     : (bar.controller && bar.controller.activeDocument
                                        ? bar.controller.activeDocument.filePath : qsTr("Готово"))
        color: Theme.textDim
        font.pixelSize: Theme.fontSize - 1
        elide: Text.ElideLeft
        width: parent.width - 200
    }

    Text {
        anchors.right: parent.right
        anchors.rightMargin: 10
        anchors.verticalCenter: parent.verticalCenter
        text: bar.controller ? qsTr("Вкладок: %1").arg(bar.controller.tabCount) : ""
        color: Theme.textDim
        font.pixelSize: Theme.fontSize - 1
    }
}