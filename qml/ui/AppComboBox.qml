pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import ChuiIde

// Выпадающий список в стиле приложения: поле 24 px по Theme.surface с рамкой
// Theme.border (в фокусе — accent), стрелка-уголок справа и попап-карточка
// surfacePopup со строками 26 px. До этого одинаковый код на сорок строк жил
// в каждом месте вызова; теперь на месте остаются только model и onActivated.
ComboBox {
    id: box

    implicitWidth: 120
    implicitHeight: 24
    padding: 0
    hoverEnabled: true
    font.family: Theme.uiFont
    font.pixelSize: 12
    font.variableAxes: Theme.textAxes

    // Текст пункта списка: и строки модели, и объекты по textRole — одним
    // путём. Пустая строка вместо «[object Object]», если роли нет.
    function itemText(data) {
        if (data !== null && typeof data === "object")
            return box.textRole.length > 0 && data[box.textRole] !== undefined
                    ? String(data[box.textRole]) : "";
        return (data === null || data === undefined) ? "" : String(data);
    }

    contentItem: Item {
        Text {
            anchors.fill: parent
            leftPadding: 10
            rightPadding: 26
            visible: !box.editable
            text: box.displayText
            color: box.enabled ? Theme.text : Theme.textDisabled
            font: box.font
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }

        // Редактируемый список вводит текст сам; поле — то же, что у
        // AppTextField, чтобы каретка и выделение вели себя привычно.
        TextInput {
            id: edit
            anchors.fill: parent
            leftPadding: 10
            rightPadding: 26
            visible: box.editable
            enabled: box.editable
            color: box.enabled ? Theme.text : Theme.textDisabled
            font: box.font
            verticalAlignment: TextInput.AlignVCenter
            clip: true
            selectByMouse: true
            text: box.editable ? box.editText : box.displayText
            onTextEdited: if (box.editable)
                              box.editText = text

            // Правка руками ломает биндинг text: внешние изменения editText
            // (пресет, сброс, «Проверить») догоняем сигналом, пока поле не в фокусе.
            Connections {
                target: box
                function onEditTextChanged() {
                    if (box.editable && !edit.activeFocus)
                        edit.text = box.editText;
                }
            }

            Keys.onReturnPressed: box.accepted()
            Keys.onEnterPressed: box.accepted()
        }
    }

    // Уголок вместо картинки: стрелка базового стиля приходит из системной
    // темы и на тёмном фоне читается чужой.
    indicator: Text {
        x: box.width - width - 8
        y: (box.height - height) / 2
        text: "▾"
        color: box.enabled ? Theme.textTertiary : Theme.textDisabled
        font.pixelSize: 10
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        rotation: box.popup.visible ? 180 : 0
        Behavior on rotation { NumberAnimation { duration: 120 } }
    }

    background: Rectangle {
        radius: Theme.radius
        color: Theme.surface
        border.width: 1
        border.color: box.popup.visible || box.activeFocus
                      ? Theme.accent
                      : box.hovered ? Theme.borderHover : Theme.border
        Behavior on border.color { ColorAnimation { duration: 90 } }
    }

    delegate: ItemDelegate {
        id: row
        required property var modelData
        required property int index

        width: box.popup.availableWidth
        height: 26
        padding: 0
        // Без этого row.hovered всегда false и Popup не ведёт highlightedIndex
        // за курсором: клавиатура работает, мышь — нет.
        hoverEnabled: box.hoverEnabled
        highlighted: box.highlightedIndex === row.index

        contentItem: Text {
            leftPadding: 8
            rightPadding: 8
            text: box.itemText(row.modelData)
            color: row.highlighted ? Theme.text : Theme.textSecondary
            font.family: Theme.uiFont
            font.pixelSize: 12
            // Текущий пункт помечен начертанием, как в штатном делегате:
            // подсветка ходит за курсором и сама по себе его не показывает.
            font.weight: box.currentIndex === row.index ? Font.DemiBold : Font.Normal
            font.variableAxes: Theme.textAxes
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }

        background: Rectangle {
            radius: Theme.radius
            color: row.highlighted ? Theme.control : "transparent"
        }

        // Выбор — тот же путь, что был у списков на месте: сначала текущий
        // индекс, потом сигнал (по нему читают currentIndex), потом закрыть.
        onClicked: {
            box.currentIndex = row.index;
            box.activated(row.index);
            box.popup.close();
        }
    }

    popup: Popup {
        y: box.height + 2
        width: box.width
        implicitHeight: Math.min(contentItem.implicitHeight + topPadding + bottomPadding, 280)
        padding: 4

        contentItem: AppListView {
            clip: true
            implicitHeight: contentHeight
            model: box.popup.visible ? box.delegateModel : null
            currentIndex: box.highlightedIndex
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: AppScrollBar { policy: ScrollBar.AsNeeded }
        }

        background: Rectangle {
            radius: Theme.radiusLarge
            color: Theme.popup
            border.width: 1
            border.color: Theme.border
        }
    }
}
