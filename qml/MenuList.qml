pragma ComponentBehavior: Bound

import QtQuick
import ChuiIde

// Список строк выпадающего меню: пункт с сочетанием клавиш справа,
// разделитель, пункт с подменю (угол справа). Один компонент на оба уровня
// гамбургер-меню — на список разделов и на раскрытое подменю, поэтому строки
// выглядят одинаково, а вёрстка не разъезжается при правке одной из половин.
Column {
    id: menuList

    // Записи меню: { t: текст, k: сочетание клавиш, a: ключ действия,
    //                sep: разделитель, items: пункты подменю,
    //                enabled: false — серый неактивный пункт }.
    property var items: []

    // Пункт с действием выбран: a — ключ, разбирает владелец меню.
    signal activated(string action)
    // Курсор встал на пункт с подменю (items) или по нему щёлкнули:
    // владелец раскрывает подменю справа от этой строки.
    signal submenuRequested(var entry, Item row)

    spacing: 1

    Repeater {
        model: menuList.items

        delegate: Item {
            id: menuRow

            required property var modelData
            required property int index

            readonly property bool isSeparator: !!modelData.sep
            // Пункт с подменю: у раздела верхнего уровня его пункты лежат в items.
            readonly property bool hasSubmenu: !!modelData.items
            readonly property bool selectable: !isSeparator
            readonly property string label: modelData.t ? modelData.t : ""
            readonly property string keys: modelData.k ? modelData.k : ""
            readonly property bool dimmed: modelData.enabled === false

            width: menuList.width
            height: isSeparator ? 9 : 28

            Rectangle {
                visible: menuRow.isSeparator
                anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter
                    leftMargin: 2; rightMargin: 2 }
                height: 1
                color: Theme.border
            }

            Item {
                visible: menuRow.selectable
                anchors.fill: parent

                // Подсветка пункта — та же «таблетка», что у кнопок шапки
                Rectangle {
                    anchors.fill: parent
                    radius: Theme.radius
                    color: rowHover.hovered ? Theme.control : "transparent"
                }

                // Сочетание клавиш справа — те же, что в Shortcut окна
                Text {
                    id: shortcut
                    anchors { right: parent.right; rightMargin: 10; verticalCenter: parent.verticalCenter }
                    visible: !menuRow.hasSubmenu && menuRow.keys.length > 0
                    text: menuRow.keys
                    color: Theme.textDim
                    font.pixelSize: Theme.fontSize - 2
                }

                // Подменю: угол справа, как у раскрывашек приложения
                Chevron {
                    visible: menuRow.hasSubmenu
                    expanded: false
                    width: 10
                    height: 10
                    anchors { right: parent.right; rightMargin: 10; verticalCenter: parent.verticalCenter }
                }

                Text {
                    anchors {
                        left: parent.left
                        leftMargin: 10
                        right: parent.right
                        rightMargin: menuRow.hasSubmenu ? 26
                                   : (shortcut.visible ? 12 + shortcut.implicitWidth : 10)
                        verticalCenter: parent.verticalCenter
                    }
                    text: menuRow.label
                    elide: Text.ElideRight
                    color: menuRow.dimmed ? Theme.textDisabled : Theme.text
                    font.pixelSize: Theme.fontSize - 1
                }

                HoverHandler {
                    id: rowHover
                    onHoveredChanged: {
                        if (hovered && menuRow.hasSubmenu)
                            menuList.submenuRequested(menuRow.modelData, menuRow)
                    }
                }
                TapHandler {
                    acceptedButtons: Qt.LeftButton
                    onTapped: {
                        // Раздел раскрывает подменю, пункт — выполняет действие.
                        if (menuRow.hasSubmenu) {
                            menuList.submenuRequested(menuRow.modelData, menuRow)
                            return
                        }
                        menuList.activated(menuRow.modelData.a ? menuRow.modelData.a : "")
                    }
                }
            }
        }
    }
}
