pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
// Свой модуль: файл лежит в qml/panels, и Theme из соседнего каталога больше
// не виден неявно — только через import.
import ChuiIde

// CommandPalette — палитра команд (Ctrl+Shift+P).
//
// Команды и поиск живут в CommandRegistry (свойство registry): здесь только
// показ строки (заголовок, раздел, сочетание клавиш) и клавиши. Поэтому палитра
// ничего не знает о действиях: выбор уходит сигналом chosen(id), а выполняет
// его владелец окна (Main.qml, runMenuAction) — тем же путём, что и пункт меню.
//
// Свойство, а не обращение к синглтону: так палитру можно собрать в тесте с
// любым реестром, не поднимая всё приложение.
Popup {
    id: paletteRoot
    // Имя для смоук-проверки вёрстки (main.cpp, CHUI_DEBUG_UI=palette): откуда
    // берётся список команд, видно только по геометрии строк.
    objectName: "commandPalette"

    property var registry: null
    // Номер выбранной строки в списке (он отфильтрован, поэтому это не номер
    // команды в реестре).
    property int current: 0

    signal chosen(string id)

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(parent ? parent.width - 120 : 620, 620)
    padding: 0
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape

    // Открыть: пустой запрос и первая строка. Палитра всегда начинает с целого
    // списка — прошлый поиск напоминал бы о себе чужими строками.
    function open() {
        current = 0
        field.text = ""
        if (registry)
            registry.query = ""
        visible = true
        field.forceActiveFocus()
    }

    // Готовый запрос в поле — для снимков (main.cpp, CHUI_DEBUG_PALETTE):
    // в offscreen его не набрать, а отфильтрованные строки видно только глазами.
    function search(needle) {
        field.text = needle
    }

    // Стрелки: сдвиг выбора в пределах видимых строк (дальше края — не уходим).
    function step(delta) {
        const rows = registry ? registry.count : 0
        if (rows <= 0)
            return
        current = Math.min(Math.max(current + delta, 0), rows - 1)
        list.positionViewAtIndex(current, ListView.Contain)
    }

    // Enter: выбранную строку выполняет реестр (он шлёт triggered), а палитра
    // по этому сигналу закрывается и отдаёт ключ действия наружу.
    function accept() {
        if (!registry || current < 0 || current >= registry.count)
            return
        registry.trigger(current)
    }

    onOpened: field.forceActiveFocus()

    // Попап закрыт до выполнения команды: иначе «Палитра команд…» открыла бы
    // его заново поверх ещё не закрытого.
    Connections {
        target: paletteRoot.registry
        ignoreUnknownSignals: true

        function onTriggered(id) {
            paletteRoot.close()
            paletteRoot.chosen(id)
        }
    }

    background: Rectangle {
        color: Theme.surfacePopup
        border.color: Theme.border
        radius: Theme.popupRadius
    }

    contentItem: Column {
        spacing: 0

        AppTextField {
            id: field
            objectName: "commandPaletteField"
            width: parent.width
            placeholderText: qsTr("Команда…")
            selectByMouse: true
            font.pixelSize: 15
            leftPadding: 12
            rightPadding: 12

            // Контекстное меню — своё, в стиле окна.
            ContextMenu.menu: AppTextContextMenu { editor: field }

            onTextChanged: {
                if (paletteRoot.registry)
                    paletteRoot.registry.query = text
                // Сбиваем выбор в начало только когда запрос поменялся: иначе
                // стрелка вниз отбрасывалась бы следующей же буквой.
                paletteRoot.current = 0
            }

            Keys.onPressed: (event) => {
                if (event.key === Qt.Key_Down) {
                    paletteRoot.step(1)
                    event.accepted = true
                } else if (event.key === Qt.Key_Up) {
                    paletteRoot.step(-1)
                    event.accepted = true
                } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                    paletteRoot.accept()
                    event.accepted = true
                }
            }
        }

        Rectangle {
            width: parent.width
            height: 1
            color: Theme.border
        }

        AppListView {
            id: list
            objectName: "commandPaletteList"
            width: parent.width
            // Высота по числу строк, но с потолком: на широком запросе палитра
            // не должна растягиваться на весь экран.
            height: Math.min(contentHeight, 360)
            clip: true
            model: paletteRoot.registry
            // Полоса нужна, только когда строки не влезли в потолок высоты.
            ScrollBar.vertical: AppScrollBar { }
            currentIndex: paletteRoot.current

            delegate: Rectangle {
                id: row
                required property int index
                required property string title
                required property string section
                required property string shortcut

                width: list.width
                height: 40
                color: row.index === paletteRoot.current ? Theme.accentFill : "transparent"

                Column {
                    anchors.left: parent.left
                    anchors.leftMargin: 12
                    anchors.right: keys.left
                    anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 1

                    Text {
                        text: row.title
                        color: Theme.text
                        font.pixelSize: 14
                        elide: Text.ElideRight
                        width: parent.width
                    }

                    // Раздел — подписью: по нему видно, откуда команда.
                    Text {
                        text: row.section
                        color: Theme.textSecondary
                        font.pixelSize: 11
                        elide: Text.ElideRight
                        width: parent.width
                    }
                }

                // Сочетание клавиш — справа: его и ищут глазами, набрав команду.
                Text {
                    id: keys
                    anchors.right: parent.right
                    anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    text: row.shortcut
                    visible: text.length > 0
                    color: Theme.textSecondary
                    font.pixelSize: 11
                }

                MouseArea {
                    anchors.fill: parent
                    onClicked: {
                        paletteRoot.current = row.index
                        paletteRoot.accept()
                    }
                }
            }
        }

        Text {
            visible: !paletteRoot.registry || paletteRoot.registry.count === 0
            width: parent.width
            height: visible ? 48 : 0
            text: qsTr("Ничего не найдено")
            color: Theme.textSecondary
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
    }
}
