pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Нижняя панель «Вывод»: то, что напечатал запущенный инструмент — Python
// (файл, pytest, ruff) или node. Сверху — упавшие тесты (клик открывает файл),
// ниже — сам вывод.
//
// Модель одна на всё: у активного раннера (controller.activeRunner) одинаковые
// свойства output/commandLine/summary/running/exitCode/failures — поэтому
// панели всё равно, python это или node. Кнопки зовут controller, чтобы точка
// входа (и «сохранить перед запуском») была ровно одна.
Island {
    id: panel

    // Активный раннер из контроллера (controller.activeRunner): PythonRunner
    // или NodeRunner.
    property var runner: null
    // Кнопки pytest/ruff — только у Python: у node таких инструментов нет.
    property bool pythonTools: true
    // Контроллер: им запускаются команды и открываются файлы упавших тестов.
    property var controller: null

    signal closeRequested()
    signal failureActivated(string path)

    backgroundColor: Theme.islandBg
    headerVisible: true
    headerSeparator: false

    readonly property bool running: runner ? runner.running : false

    // Кнопка шапки: узкая, с подписью и подсказкой. В шапке 22 пикселя по
    // высоте, поэтому подпись — мелким шрифтом, а смысл дублирует ToolTip.
    component HeaderButton: Item {
        id: headerButton

        property string label: ""
        property string tip: ""
        property bool accent: false
        property bool enabledButton: true
        signal clicked()

        implicitWidth: headerLabel.implicitWidth + 14
        implicitHeight: 20

        Rectangle {
            anchors.fill: parent
            radius: Theme.radius
            color: headerButton.accent && headerButton.enabledButton ? Theme.accent
                                                                    : (headerHover.hovered ? Theme.control : "transparent")
            opacity: headerButton.enabledButton ? 1 : 0.4
        }
        Text {
            id: headerLabel
            anchors.centerIn: parent
            text: headerButton.label
            color: headerButton.accent && headerButton.enabledButton ? Theme.background
                                                                    : (headerHover.hovered ? Theme.text : Theme.textDim)
            font.pixelSize: 11
        }
        HoverHandler { id: headerHover }
        TapHandler {
            onTapped: {
                if (headerButton.enabledButton)
                    headerButton.clicked()
            }
        }

        ToolTip.visible: headerHover.hovered && headerButton.tip.length > 0
        ToolTip.text: headerButton.tip
        ToolTip.delay: 600
    }

    titleBar: Component {
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 10
            anchors.rightMargin: 4
            spacing: 4

            Text {
                text: qsTr("Вывод")
                color: Theme.textDim
                font.pixelSize: 11
                font.bold: true
                verticalAlignment: Text.AlignVCenter
            }

            // Итог последнего прогона: «3 failed, 12 passed in 0.8s» или «код 0».
            Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: panel.runner ? (panel.runner.summary.length > 0
                                      ? panel.runner.summary
                                      : (panel.runner.commandLine || ""))
                                   : ""
                color: panel.runner && panel.runner.exitCode !== 0 ? Theme.warning : Theme.textTertiary
                font.pixelSize: 11
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
            }

            HeaderButton {
                label: qsTr("▶ Запуск")
                tip: qsTr("Запустить активный файл (F5)")
                accent: true
                enabledButton: !panel.running
                onClicked: if (panel.controller) panel.controller.runActiveFile()
            }
            HeaderButton {
                visible: panel.pythonTools
                label: qsTr("Тесты")
                tip: qsTr("pytest по проекту (Ctrl+Shift+T)")
                enabledButton: !panel.running
                onClicked: if (panel.controller) panel.controller.runTests("")
            }
            HeaderButton {
                visible: panel.pythonTools
                label: qsTr("Линт")
                tip: qsTr("ruff check по активному файлу")
                enabledButton: !panel.running
                onClicked: if (panel.controller) panel.controller.lintActive()
            }
            HeaderButton {
                visible: panel.pythonTools
                label: qsTr("Формат")
                tip: qsTr("Форматировать файл (Shift+Alt+F): .py — ruff, остальное — сервер")
                enabledButton: !panel.running
                onClicked: if (panel.controller) panel.controller.formatActive()
            }
            HeaderButton {
                label: qsTr("■ Стоп")
                tip: qsTr("Остановить процесс")
                enabledButton: panel.running
                // stopRun гасит и python, и node: в панели может быть любой.
                onClicked: if (panel.controller) panel.controller.stopRun()
            }
            HeaderButton {
                label: "✕"
                tip: qsTr("Скрыть панель (F6)")
                onClicked: panel.closeRequested()
            }
        }
    }

    // Упавшие тесты: строка на тест. Показываем только когда есть что
    // показывать — иначе вывод занимал бы всю высоту панели.
    ListView {
        id: failureList
        width: parent.width
        height: Math.min(contentHeight, Math.max(0, panel.height * 0.45))
        visible: count > 0
        anchors.top: parent.top
        anchors.topMargin: 4
        clip: true
        model: panel.runner ? panel.runner.failures : []
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        delegate: Item {
            id: failureRow
            width: failureList.width
            height: 24

            required property var modelData

            Rectangle {
                anchors.fill: parent
                anchors.leftMargin: 6
                anchors.rightMargin: 6
                radius: Theme.radius
                color: failureHover.hovered ? Theme.control : "transparent"
            }
            Text {
                anchors.left: parent.left
                anchors.leftMargin: 12
                anchors.right: parent.right
                anchors.rightMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                text: (failureRow.modelData.status || "FAILED") + "  "
                      + (failureRow.modelData.file || "") + "::"
                      + (failureRow.modelData.test || "")
                      + (failureRow.modelData.message
                         ? "  —  " + failureRow.modelData.message : "")
                color: Theme.warning
                font.pixelSize: 11
                elide: Text.ElideRight
            }
            HoverHandler { id: failureHover }
            TapHandler {
                onTapped: {
                    if (failureRow.modelData.path)
                        panel.failureActivated(failureRow.modelData.path)
                }
            }
        }
    }

    // Вывод целиком: TextEdit, а не Label — нужны выделение и копирование
    // (traceback люди пересылают), и без переносов по словам: в traceback
    // важны отступы.
    Flickable {
        id: flick
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: failureList.visible ? failureList.bottom : parent.top
        anchors.bottom: parent.bottom
        anchors.margins: 4
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        contentWidth: width
        contentHeight: outputEdit.implicitHeight + 12

        TextEdit {
            id: outputEdit
            x: 8
            y: 6
            width: flick.width - 24
            readOnly: true
            selectByMouse: true
            textFormat: TextEdit.PlainText
            wrapMode: TextEdit.WrapAnywhere
            font.family: Theme.monoFont
            font.pixelSize: Theme.fontSize - 1
            color: Theme.text
            text: panel.runner && panel.runner.output.length > 0
                  ? panel.runner.output
                  : (panel.pythonTools
                     ? qsTr("Здесь появится вывод: F5 — запустить файл, «Тесты» — pytest, "
                            + "«Линт» — ruff check.")
                     : qsTr("Здесь появится вывод: F5 — запустить .js через node."))
            // Новый вывод всегда прокручивается вниз: панель открывают, чтобы
            // увидеть конец прогона, а не его начало.
            onTextChanged: Qt.callLater(() => {
                flick.contentY = Math.max(0, flick.contentHeight - flick.height)
            })
        }
    }
}
