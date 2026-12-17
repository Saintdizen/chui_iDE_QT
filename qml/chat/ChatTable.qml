pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
// Свой модуль: файл лежит в qml/chat, и Theme из соседнего каталога больше
// не виден неявно — только через import.
import ChuiIde

// Таблица ответа модели (kind: "table").
// Ячейки приходят готовым html (инлайн-разметка собирается в Markdown.cpp),
// а ширины — относительными весами: колонка с длинным текстом получает больше
// места, но ни одна не сжимается в точку. Готовый HTML-<table> не подошёл бы:
// StyledText не растягивает таблицу по ширине ленты и не даёт темизировать
// линии, поэтому строки собирает делегат.
Column {
    id: table

    // Ячейки шапки и строк: массивы html-строк. rows — массив массивов.
    property var header: []
    property var rows: []
    // Выравнивание колонок: 0 — влево, 1 — центр, 2 — вправо.
    property var aligns: []
    property var weights: []
    // Цвет текста — как у остальных блоков реплики (ошибка — красным).
    property color textColor: Theme.text

    readonly property int columnCount: weights.length
    readonly property int rowCount: rows.length
    readonly property real weightSum: {
        let sum = 0;
        for (let col = 0; col < weights.length; ++col)
            sum += Number(weights[col]) || 1;
        return sum > 0 ? sum : 1;
    }

    // Ширина колонки по её весу: сумма ширин всех колонок — ровно width,
    // поэтому шапка и строки сходятся по вертикалям без зазоров.
    function columnWidth(col) {
        const weight = Number(weights[col]) || 1;
        return table.width * weight / table.weightSum;
    }

    function alignmentOf(col) {
        const align = Number(aligns[col] || 0);
        return align === 1 ? Text.AlignHCenter
             : align === 2 ? Text.AlignRight
                           : Text.AlignLeft;
    }

    spacing: 0

    // Шапка: подложка карточки — колонки читаются и без вертикальных линеек.
    Rectangle {
        width: table.width
        height: headRow.implicitHeight
        color: Theme.chatCard

        Row {
            id: headRow
            width: parent.width
            spacing: 0

            Repeater {
                objectName: "tableHeader"
                model: table.header

                delegate: Label {
                    required property var modelData
                    required property int index

                    width: table.columnWidth(index)
                    text: modelData || ""
                    textFormat: Text.RichText
                    wrapMode: Text.Wrap
                    color: table.textColor
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.chatFontSize
                    font.variableAxes: Theme.boldAxes
                    lineHeight: Theme.chatLineHeight
                    horizontalAlignment: table.alignmentOf(index)
                    leftPadding: 6
                    rightPadding: 6
                    topPadding: 4
                    bottomPadding: 4
                }
            }
        }
    }

    Repeater {
        objectName: "tableBody"
        model: table.rows

        delegate: Item {
            id: tableRow
            required property var modelData
            required property int index

            width: table.width
            height: cellRow.implicitHeight + 1

            Row {
                id: cellRow
                width: parent.width
                spacing: 0

                Repeater {
                    objectName: "tableCells"
                    model: tableRow.modelData

                    delegate: Label {
                        required property var modelData
                        required property int index

                        width: table.columnWidth(index)
                        text: modelData || ""
                        textFormat: Text.RichText
                        wrapMode: Text.Wrap
                        color: table.textColor
                        font.family: Theme.uiFont
                        font.pixelSize: Theme.chatFontSize
                        lineHeight: Theme.chatLineHeight
                        horizontalAlignment: table.alignmentOf(index)
                        leftPadding: 6
                        rightPadding: 6
                        topPadding: 4
                        bottomPadding: 4
                    }
                }
            }

            // Линия под строкой: последняя тоже нужна — она закрывает таблицу.
            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Theme.border
            }
        }
    }
}
