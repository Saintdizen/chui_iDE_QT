pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import ChuiIde

// OutlinePanel — карта файла островком (Ctrl+Shift+O): объявления активного
// файла списком, с фильтром.
//
// Строки и отбор живут в FileSymbolsModel (свойство model): здесь только показ
// и клавиши. Поэтому панель не знает ни про языковой сервер, ни про Skeleton,
// а выбор отдаёт сигналом chosen(line) — каретку ставит редактор. Та же карта
// кормит крошки и закреплённую строку: разбор у неё один.
Rectangle {
    id: outline
    // Имя для смоук-проверки вёрстки (CHUI_DEBUG_OUTLINE): вид островка без
    // нажатия Ctrl+Shift+O иначе виден только глазами.
    objectName: "outlinePanel"

    property var model: null
    // Номер выбранной строки в списке (он отфильтрован — это не номер объявления).
    property int current: 0
    readonly property int rowHeight: 22

    signal chosen(int line)
    signal closed()

    visible: false
    z: 30
    color: Theme.surfacePopup
    border.color: Theme.border
    border.width: 1
    radius: Theme.popupRadius

    // Высота — по содержимому: поле, линия, список (с потолком) или заметка.
    implicitHeight: contentColumn.implicitHeight + 2

    // Открыть: пустой фильтр и целый список. Прошлый запрос напоминал бы о себе
    // чужими строками, а список — прошлым файлом.
    function open() {
        current = 0
        if (model)
            model.query = ""
        visible = true
        field.forceActiveFocus()
    }

    function close() {
        if (!visible)
            return
        visible = false
        outline.closed()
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
        const line = model.lineAt(current)
        close()
        if (line > 0)
            outline.chosen(line)
    }

    Column {
        id: contentColumn
        anchors.fill: parent
        anchors.margins: 1
        spacing: 0

        Item {
            id: header
            width: parent.width
            height: 32

            AppTextField {
                id: field
                objectName: "outlineField"
                anchors.fill: parent
                anchors.margins: 4
                placeholderText: qsTr("Символ в файле…")

                onTextChanged: {
                    if (outline.model)
                        outline.model.query = text
                    // Выбор — в начало строки: иначе стрелка вниз отбрасывалась
                    // бы следующей же буквой.
                    outline.current = 0
                }

                Keys.onPressed: (event) => {
                    if (event.key === Qt.Key_Down) {
                        outline.step(1)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Up) {
                        outline.step(-1)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                        outline.accept()
                        event.accepted = true
                    } else if (event.key === Qt.Key_Escape) {
                        outline.close()
                        event.accepted = true
                    }
                }
            }
        }

        Rectangle {
            width: parent.width
            height: 1
            color: Theme.border
        }

        ListView {
            id: list
            objectName: "outlineList"
            width: parent.width
            visible: outline.model ? outline.model.count > 0 : false
            // Потолок — треть островка: список объявлений не должен закрывать
            // собой файл, ради которого его и открыли.
            height: Math.min(contentHeight, 320)
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: outline.model ? outline.model.rows : []
            currentIndex: outline.current
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            delegate: Rectangle {
                id: outlineRow
                required property int index
                required property var modelData

                width: list.width
                height: outline.rowHeight
                color: outlineRow.index === outline.current ? Theme.accentFill : "transparent"

                Text {
                    id: rowName
                    // Отступ — по глубине: метод виден внутри класса, а не рядом
                    // с ним (глубину считает карта, а не список).
                    anchors.left: parent.left
                    anchors.leftMargin: 8 + outlineRow.modelData.depth * 12
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.right: rowDir.left
                    anchors.rightMargin: 8
                    text: outlineRow.modelData.name
                    color: Theme.text
                    font.family: Theme.monoFont
                    font.pixelSize: Theme.editorFontSize - 1
                    elide: Text.ElideRight
                }

                Text {
                    id: rowDir
                    anchors.right: parent.right
                    anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    // Подпись: где объявлено и что это — одинаковые имена
                    // методов разных классов иначе не различить.
                    width: Math.min(implicitWidth, parent.width * 0.45)
                    text: outlineRow.modelData.dir || ""
                    color: Theme.textDim
                    font.pixelSize: Theme.editorFontSize - 2
                    elide: Text.ElideRight
                    horizontalAlignment: Text.AlignRight
                }

                MouseArea {
                    anchors.fill: parent
                    onClicked: {
                        outline.current = outlineRow.index
                        outline.accept()
                    }
                }
            }
        }

        // Пустой список объясняет себя: «Сервер не нашёл объявлений», «Ничего не
        // найдено» (фильтр) и «Объявлений не нашлось» (своя карта) — разные
        // состояния, и человеку важно, какое из них.
        Text {
            objectName: "outlineNote"
            visible: !outline.model || outline.model.count === 0
            width: parent.width
            height: visible ? 34 : 0
            text: outline.model ? outline.model.note : qsTr("Карты файла нет")
            color: Theme.textSecondary
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
            leftPadding: 8
            rightPadding: 8
            font.pixelSize: Theme.fontSize - 1
        }
    }
}
