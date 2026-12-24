pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Всплывающий список подсказок «/» (команды) и «@» (файлы): шесть строк,
// дальше — прокрутка внутри списка.
//
// Выбор возвращается сигналом, а подсветку двигает поле ввода (ComposerInput):
// список не знает ни поля, ни панели, ни контроллера, поэтому его поднимает
// тест без окна приложения (TestComposerSuggest).
Rectangle {
    id: popup

    objectName: "composerSuggest"

    property bool open: false
    property var items: []
    // Номер подсвеченной строки: его держит владелец, чтобы клавиатура и мышь
    // не расходились.
    property int currentIndex: 0

    signal picked(int index)

    visible: popup.open && popup.items.length > 0
    // Высота — по числу строк, но не больше шести: больше всё равно не видно
    // над карточкой композера. Ширину, x и y задаёт владелец (по ширине поля).
    height: Math.min(popup.items.length, 6) * 26 + 8
    radius: Theme.popupRadius
    color: Theme.surfacePopup
    border.width: 1
    border.color: Theme.border
    z: 10

    AppListView {
        id: suggestList
        objectName: "composerSuggestList"
        anchors.fill: parent
        anchors.margins: 4
        clip: true
        model: popup.items
        currentIndex: popup.currentIndex
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: AppScrollBar { }
        onCurrentIndexChanged: positionViewAtIndex(currentIndex, ListView.Contain)

        delegate: Rectangle {
            id: suggestRow
            required property var modelData
            required property int index

            objectName: "composerSuggestRow"
            width: suggestList.width
            height: 26
            radius: Theme.radius
            color: index === popup.currentIndex ? Theme.control
                                                : (rowHover.hovered ? Theme.hover : "transparent")

            HoverHandler { id: rowHover }

            TapHandler {
                onTapped: popup.picked(suggestRow.index)
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                spacing: 8

                Label {
                    objectName: "composerSuggestTitle"
                    // Подсказки приходят от модели и у команды, и у файла:
                    // нет строки — пустая подпись, а не предупреждение в лог.
                    text: suggestRow.modelData.title || ""
                    elide: Text.ElideRight
                    color: Theme.text
                    font.family: Theme.uiFont
                    font.pixelSize: 12
                }

                Label {
                    Layout.fillWidth: true
                    text: suggestRow.modelData.hint || ""
                    elide: Text.ElideMiddle
                    horizontalAlignment: Text.AlignRight
                    color: Theme.textTertiary
                    font.family: Theme.uiFont
                    font.pixelSize: 10
                }
            }
        }
    }
}
