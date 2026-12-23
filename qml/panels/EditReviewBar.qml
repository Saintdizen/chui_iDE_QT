pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import ChuiIde

// ── Плашка обзора правки агента (F7) ─────────────────────────────────────
// Изменённые строки подсвечены фоном в самом документе; здесь — кто это,
// «было/стало», переход по участкам и приёмка по кускам. Старый текст
// показывает плашка, а не сам документ: подмена текста сбила бы каретку,
// undo и языковой сервер.
//
// Своё состояние у неё есть — какая половина правки показана (было/стало) и
// на каком участке стоит обзор — и живёт оно в модели, которую плашка ведёт
// сама. Редактору остаётся сказать, к какому документу относится модель
// (document), и выполнить то, что плашка просит: приёмку, возврат к снимку и
// закрытие обзора — всё это пишет в документ, а не в плашку.
Rectangle {
    id: bar

    // Модель обзора (EditReviewModel) и документ, который сейчас открыт:
    // плашка видна, только пока обзор идёт по этому же документу.
    property var model: null
    property var document: null

    readonly property var hunk: model !== null && model.current !== undefined
                                ? model.current : ({})
    readonly property bool open: model !== null && model.active
                                 && document !== null
                                 && model.document === document
    readonly property string shownText: {
        if (!open || hunk.oldText === undefined)
            return ""
        const text = model.showBefore ? hunk.oldText : hunk.newText
        if (text.length > 0)
            return text
        return model.showBefore ? qsTr("(до правки этих строк не было)")
                                : qsTr("(правка убрала эти строки)")
    }

    // Что плашка просит у редактора. Тот же, кто и открыл обзор, знает, как
    // перекрасить подсветку строк после приёмки или возврата.
    signal acceptRequested()
    signal revertRequested()
    signal closeRequested()

    objectName: "editReviewBar"
    visible: open
    anchors.left: parent.left
    anchors.right: parent.right
    anchors.bottom: parent.bottom
    anchors.leftMargin: 8
    anchors.rightMargin: 8
    anchors.bottomMargin: 10
    height: open ? barColumn.implicitHeight + 16 : 0
    color: Theme.surfacePopup
    border.color: Theme.border
    border.width: 1
    radius: Theme.radius
    z: 12

    Column {
        id: barColumn
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: 10
        anchors.rightMargin: 10
        anchors.topMargin: 8
        spacing: 6

        Row {
            width: parent.width
            spacing: 14

            Text {
                objectName: "editReviewTitle"
                text: bar.hunk.label !== undefined ? bar.hunk.label : ""
                color: Theme.text
                font.family: Theme.uiFont
                font.pixelSize: 11
            }

            Text {
                objectName: "editReviewToggle"
                text: bar.model && bar.model.showBefore
                      ? qsTr("стало") : qsTr("было")
                color: toggleMouse.containsMouse ? Theme.accent : Theme.textTertiary
                font.family: Theme.uiFont
                font.pixelSize: 10

                MouseArea {
                    id: toggleMouse
                    anchors.fill: parent
                    anchors.margins: -4
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        if (bar.model)
                            bar.model.toggleBefore()
                    }
                }
            }

            Text {
                objectName: "editReviewAccept"
                text: qsTr("оставить")
                color: acceptMouse.containsMouse ? Theme.accent : Theme.textTertiary
                font.family: Theme.uiFont
                font.pixelSize: 10

                MouseArea {
                    id: acceptMouse
                    anchors.fill: parent
                    anchors.margins: -4
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: bar.acceptRequested()
                }
            }

            Text {
                objectName: "editReviewRevert"
                text: qsTr("вернуть как было")
                color: revertMouse.containsMouse ? Theme.accent : Theme.textTertiary
                font.family: Theme.uiFont
                font.pixelSize: 10

                // Сказано вслух: снимки делает агент (write_file/edit_file)
                // и сохранение из редактора. Правки из run_command и из
                // терминала (форматтеры, генераторы, git checkout) в них не
                // попадают — вернуть их этой кнопкой нельзя.
                ToolTip.visible: revertMouse.containsMouse
                ToolTip.delay: 600
                ToolTip.text: qsTr("Вернуть файл к снимку до правки агента. "
                                   + "Правки из run_command и из терминала в снимки не попадают.")

                MouseArea {
                    id: revertMouse
                    anchors.fill: parent
                    anchors.margins: -4
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: bar.revertRequested()
                }
            }

            Text {
                objectName: "editReviewStep"
                text: qsTr("F7 / Shift+F7")
                color: Theme.textTertiary
                font.family: Theme.uiFont
                font.pixelSize: 10
            }

            Text {
                objectName: "editReviewClose"
                text: qsTr("закрыть")
                color: closeMouse.containsMouse ? Theme.accent : Theme.textTertiary
                font.family: Theme.uiFont
                font.pixelSize: 10

                MouseArea {
                    id: closeMouse
                    anchors.fill: parent
                    anchors.margins: -4
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: bar.closeRequested()
                }
            }
        }

        Rectangle {
            width: parent.width
            height: Math.min(reviewText.implicitHeight + 12, 140)
            color: Theme.codeBlockBackground
            radius: Theme.radiusSmall
            clip: true

            Text {
                id: reviewText
                objectName: "editReviewText"
                x: 6
                y: 6
                width: parent.width - 12
                text: bar.shownText
                color: Theme.text
                font.family: Theme.monoFont
                font.pixelSize: Theme.fontSize - 1
                wrapMode: Text.Wrap
            }
        }
    }
}
