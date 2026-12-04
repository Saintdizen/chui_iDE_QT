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
        id: tabsText
        anchors.right: parent.right
        anchors.rightMargin: 10
        anchors.verticalCenter: parent.verticalCenter
        text: bar.controller ? qsTr("Вкладок: %1").arg(bar.controller.tabCount) : ""
        color: Theme.textDim
        font.pixelSize: Theme.fontSize - 1
    }

    // Счётчики диагностики: видны всегда, даже когда панель «Проблемы» скрыта,
    // иначе ошибка сервера потеряется в закрытой панели.
    Text {
        anchors.right: tabsText.left
        anchors.rightMargin: 12
        anchors.verticalCenter: parent.verticalCenter
        readonly property var diagnostics: bar.controller ? bar.controller.diagnostics : null
        visible: diagnostics !== null
                 && (diagnostics.errorCount > 0 || diagnostics.warningCount > 0)
        text: diagnostics
              ? "⛔ " + diagnostics.errorCount + "  ⚠ " + diagnostics.warningCount
              : ""
        color: diagnostics && diagnostics.errorCount > 0 ? Theme.textError : Theme.warning
        font.pixelSize: Theme.fontSize - 1
    }
}