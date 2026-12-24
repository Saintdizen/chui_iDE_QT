pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
// Свой модуль: файл лежит в qml/panels, и Theme из соседнего каталога больше
// не виден неявно — только через import.
import ChuiIde

// FilePalette — палитра файлов (Ctrl+P) с префиксами.
//
// Строки, разбор запроса и подсказки живут в FilePalette (C++, свойство model):
// здесь только показ и клавиши. Поэтому палитра не знает ни про дерево проекта,
// ни про языковой сервер, а выбор отдаёт сигналом chosen(path, line) — файл
// открывает и каретку ставит владелец окна (Main.qml).
//
// Свойство, а не обращение к контроллеру: так палитру можно собрать в тесте с
// одной моделью, не поднимая всё приложение.
Popup {
    id: paletteRoot
    // Имя для смоук-проверки вёрстки (main.cpp, CHUI_DEBUG_UI): откуда берутся
    // строки, видно только по геометрии. Префикс — чтобы второй такой же попап
    // («Недавние файлы») не спорил с первым по objectName.
    property string namePrefix: "filePalette"
    objectName: namePrefix

    property var model: null
    // Номер выбранной строки в списке (он отфильтрован — это не номер файла).
    property int current: 0

    signal chosen(string path, int line)

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(parent ? parent.width - 120 : 620, 620)
    padding: 0
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape

    // Открыть: пустой запрос и целый список. Прошлый поиск напоминал бы о себе
    // чужими строками, а карта файла — прошлым файлом.
    function open() {
        current = 0
        field.text = ""
        if (model)
            model.reset()
        visible = true
        field.forceActiveFocus()
    }

    // Готовый запрос в поле — для снимков (main.cpp, CHUI_DEBUG_PALETTE):
    // в offscreen префикс не набрать, а строки разных режимов видно только
    // глазами.
    function search(needle) {
        field.text = needle
    }

    function step(delta) {
        const rows = model ? model.count : 0
        if (rows <= 0)
            return
        current = Math.min(Math.max(current + delta, 0), rows - 1)
        list.positionViewAtIndex(current, ListView.Contain)
    }

    function accept() {
        if (!model || current < 0 || current >= model.count)
            return
        model.activate(current)
    }

    onOpened: field.forceActiveFocus()

    // Выбор строки: сигнал идёт из модели (activate), попап закрывается до
    // открытия файла — иначе палитра осталась бы поверх новой вкладки.
    Connections {
        target: paletteRoot.model
        ignoreUnknownSignals: true

        function onActivated(path, line) {
            paletteRoot.close()
            paletteRoot.chosen(path, line)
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
            objectName: paletteRoot.namePrefix + "Field"
            width: parent.width
            // Подсказка меняется с режимом: по ней видно, что делает префикс.
            placeholderText: paletteRoot.model ? paletteRoot.model.hint : qsTr("Имя файла или путь…")
            selectByMouse: true
            font.pixelSize: 15
            leftPadding: 12
            rightPadding: 12

            // Контекстное меню — своё, в стиле окна.
            ContextMenu.menu: AppTextContextMenu { editor: field }

            onTextChanged: {
                if (paletteRoot.model)
                    paletteRoot.model.query = text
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
            objectName: paletteRoot.namePrefix + "List"
            width: parent.width
            // Список показывается, только когда есть строки: пустой ListView
            // нулевой высоты, а место под объяснение занимает подпись ниже.
            visible: paletteRoot.model ? paletteRoot.model.count > 0 : false
            // Высота по числу строк, но с потолком: палитра не должна
            // растягиваться на весь экран на широком фильтре.
            height: Math.min(contentHeight, 380)
            clip: true
            model: paletteRoot.model ? paletteRoot.model.rows : []
            // Полоса нужна, только когда строки не влезли в потолок высоты.
            ScrollBar.vertical: AppScrollBar { }
            currentIndex: paletteRoot.current

            delegate: Rectangle {
                id: fileRow
                required property int index
                required property var modelData

                width: list.width
                height: 40
                color: fileRow.index === paletteRoot.current ? Theme.accentFill
                                                             : "transparent"

                Column {
                    anchors.left: parent.left
                    anchors.leftMargin: 12
                    anchors.right: parent.right
                    anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 1

                    Text {
                        text: fileRow.modelData.name
                        color: Theme.text
                        font.pixelSize: 14
                        elide: Text.ElideRight
                        width: parent.width
                    }

                    Text {
                        // Подпись: каталог у файла, контейнер у символа,
                        // «файл:строка» у совпадения — по ней различают строки
                        // с одинаковыми именами.
                        text: fileRow.modelData.dir
                        visible: text.length > 0
                        color: Theme.textSecondary
                        font.pixelSize: 11
                        elide: Text.ElideLeft
                        width: parent.width
                    }
                }

                MouseArea {
                    anchors.fill: parent
                    onClicked: {
                        paletteRoot.current = fileRow.index
                        paletteRoot.accept()
                    }
                }
            }
        }

        // Пустой список объясняет себя: «Ищем…», «Ничего не найдено», «Сервер не
        // ответил» — это разные состояния, и человеку важно, какое из них.
        Text {
            objectName: paletteRoot.namePrefix + "Note"
            visible: !paletteRoot.model || paletteRoot.model.count === 0
            width: parent.width
            height: visible ? 48 : 0
            text: paletteRoot.model ? paletteRoot.model.note : qsTr("Ничего не найдено")
            color: Theme.textSecondary
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
            leftPadding: 12
            rightPadding: 12
        }
    }
}
