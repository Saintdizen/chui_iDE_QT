pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import ChuiIde

// ── Попап автодополнения редактора ───────────────────────────────────────
// Список вариантов у каретки. Своё состояние — только подсветка строки под
// курсором; какие варианты показывать и что делать с выбранным, решает
// редактор: он знает и про документ, и про языковой сервер.
//
// Фокус остаётся в редакторе: клик по варианту забирает клавиатуру только
// на себя (MouseArea без focus), иначе после выбора некуда печатать.
Rectangle {
    id: popup
    objectName: "completionPopup"

    // Варианты: [{ label, detail, kindName }] — как их отдаёт CompletionModel.
    property var items: []
    // Номер подсвеченного варианта; редактор ведёт его стрелками.
    property int currentIndex: 0
    // Шрифт редактора: попап должен совпадать с ним по кеглю и семейству.
    property font listFont

    // Выбран вариант (кликом). Клавиатурный выбор обрабатывает редактор сам.
    signal chosen(int index)

    readonly property int rowHeight: 22
    readonly property int maxRows: 9

    // Цвет метки по роду варианта — тот же, что у подсветки кода.
    function colorFor(kindName) {
        if (kindName === "function" || kindName === "method" || kindName === "constructor")
            return Theme.yellow
        if (kindName === "class" || kindName === "struct" || kindName === "interface"
                || kindName === "typeParameter" || kindName === "enum" || kindName === "module")
            return Theme.green
        if (kindName === "keyword" || kindName === "snippet" || kindName === "operator")
            return Theme.purple
        if (kindName === "constant" || kindName === "enumMember" || kindName === "value")
            return Theme.accent
        return Theme.textSecondary
    }

    visible: false
    width: 360
    implicitHeight: Math.min(items.length, maxRows) * rowHeight + 6
    height: implicitHeight
    color: Theme.surfacePopup
    border.color: Theme.border
    border.width: 1
    radius: Theme.radius
    z: 15

    AppListView {
        id: completionList
        anchors.fill: parent
        anchors.margins: 3
        model: popup.items
        currentIndex: popup.currentIndex
        // Строка под курсором всегда на виду: список длиннее попапа, и
        // без этого стрелка уводила выбор за нижний край.
        onCurrentIndexChanged: positionViewAtIndex(currentIndex, ListView.Contain)
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: AppScrollBar { }

        delegate: Rectangle {
            id: completionRow
            required property var modelData
            required property int index
            width: ListView.view ? ListView.view.width : 0
            height: popup.rowHeight
            color: completionRow.index === popup.currentIndex ? Theme.selection
                                                              : "transparent"

            Text {
                id: kindMark
                anchors.left: parent.left
                anchors.leftMargin: 4
                anchors.verticalCenter: parent.verticalCenter
                text: "●"
                color: popup.colorFor(completionRow.modelData.kindName)
                font.pixelSize: 9
            }

            Text {
                anchors.left: kindMark.right
                anchors.leftMargin: 6
                anchors.right: kindDetail.left
                anchors.rightMargin: 6
                anchors.verticalCenter: parent.verticalCenter
                text: completionRow.modelData.label
                color: Theme.text
                font.family: popup.listFont.family
                font.pixelSize: popup.listFont.pixelSize - 1
                elide: Text.ElideRight
            }

            Text {
                id: kindDetail
                anchors.right: parent.right
                anchors.rightMargin: 4
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, parent.width * 0.45)
                text: completionRow.modelData.detail || ""
                color: Theme.textDim
                font.family: popup.listFont.family
                font.pixelSize: popup.listFont.pixelSize - 2
                elide: Text.ElideRight
                horizontalAlignment: Text.AlignRight
            }

            // Клик — выбор варианта. MouseArea без focus: клавиатура
            // остаётся у редактора.
            MouseArea {
                anchors.fill: parent
                onClicked: popup.chosen(completionRow.index)
            }
        }
    }
}
