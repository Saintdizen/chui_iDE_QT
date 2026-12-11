pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import ChuiIde

// PeekPanel — «определение в просмотре» (Alt+F12): ответ
// textDocument/definition островком над текстом, а не новой вкладкой.
//
// Строки, отрывок и выбор цели живут в DefinitionPeekModel (свойство model):
// здесь только показ и клавиши. Стрелки листают цели (их бывает несколько:
// объявление и определение, перегрузки), Enter открывает выбранную место
// вкладкой — это уже дело того, кто слушает chosen.
Rectangle {
    id: peek
    // Имя для смоук-проверки вёрстки: вид островка без Alt+F12 иначе виден
    // только глазами.
    objectName: "peekPanel"

    property var model: null
    // Целей несколько — показываем их списком: без него «какое из двух мест»
    // решалось бы за человека.
    readonly property bool manyTargets: model ? model.count > 1 : false

    signal chosen(string path, int line)
    signal closed()

    visible: false
    z: 30
    color: Theme.surfacePopup
    border.color: Theme.border
    border.width: 1
    radius: Theme.popupRadius

    implicitHeight: Math.min(contentColumn.implicitHeight + 2, 420)

    // Открыть: модель к этому моменту уже сброшена контроллером (новый запрос),
    // а ответ может прийти и позже — панель просто покажет его, когда придёт.
    function open() {
        visible = true
        forceActiveFocus()
    }

    function close() {
        if (!visible)
            return
        visible = false
        peek.closed()
    }

    // Стрелки: шаг по целям. За края не выходит — это дело модели.
    function step(delta) {
        if (model)
            model.step(delta)
    }

    // Enter: открыть выбранную цель вкладкой (файл и строку знает модель).
    function accept() {
        if (!model || model.count === 0)
            return
        const target = model.targets[model.current]
        if (!target)
            return
        const path = target.path
        const line = target.line
        close()
        if (path)
            peek.chosen(path, line)
    }

    Keys.onPressed: (event) => {
        if (event.key === Qt.Key_Escape) {
            peek.close()
            event.accepted = true
        } else if (event.key === Qt.Key_Down) {
            peek.step(1)
            event.accepted = true
        } else if (event.key === Qt.Key_Up) {
            peek.step(-1)
            event.accepted = true
        } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
            peek.accept()
            event.accepted = true
        }
    }

    Column {
        id: contentColumn
        anchors.fill: parent
        anchors.margins: 1
        spacing: 0

        // Шапка: что смотрим и где. Подпись и место — из модели, поэтому шапка
        // не гадает о том, что показано ниже.
        Item {
            id: header
            width: parent.width
            height: 30

            Row {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 4
                spacing: 6

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Определение")
                    color: Theme.textDim
                    font.pixelSize: 11
                    font.bold: true
                }

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth, header.width * 0.3)
                    text: peek.model ? peek.model.symbol : ""
                    color: Theme.textSecondary
                    font.family: Theme.monoFont
                    font.pixelSize: 11
                    elide: Text.ElideRight
                }

                Text {
                    id: placeText
                    anchors.verticalCenter: parent.verticalCenter
                    text: {
                        if (!peek.model || peek.model.count === 0)
                            return ""
                        const where = peek.model.file + ":" + peek.model.line
                        // Несколько целей: видно, какая из них на экране.
                        return peek.manyTargets
                                ? where + " · " + (peek.model.current + 1) + " из " + peek.model.count
                                : where
                    }
                    color: Theme.text
                    font.family: Theme.monoFont
                    font.pixelSize: 11
                    elide: Text.ElideMiddle
                    width: Math.max(0, header.width - 260)
                }

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: {
                        if (!peek.model)
                            return ""
                        // Пустая заметка — ответа ещё нет: молчание не выдаём ни
                        // за «объявления нет», ни за «сервер не умеет».
                        return peek.model.note.length > 0 ? peek.model.note
                                                          : qsTr("спрашиваю сервер…")
                    }
                    color: Theme.textTertiary
                    font.pixelSize: 11
                    elide: Text.ElideRight
                    width: Math.max(0, header.width - 320)
                }
            }

            // Крестик — тот же Esc, но мышью.
            Item {
                anchors.right: parent.right
                anchors.rightMargin: 4
                anchors.verticalCenter: parent.verticalCenter
                width: 22
                height: 20

                Rectangle {
                    anchors.fill: parent
                    radius: Theme.radius
                    color: closeHover.hovered ? Theme.control : "transparent"
                }

                Text {
                    anchors.centerIn: parent
                    text: "\u00d7"
                    color: closeHover.hovered ? Theme.text : Theme.textDim
                    font.pixelSize: 14
                }

                HoverHandler { id: closeHover }
                TapHandler { onTapped: peek.close() }
            }
        }

        Rectangle {
            width: parent.width
            height: 1
            color: Theme.border
        }

        // Цели, если их несколько: путь, строка и сама строка файла.
        ListView {
            id: targetList
            objectName: "peekTargets"
            width: parent.width
            visible: peek.manyTargets
            height: visible ? Math.min(contentHeight, 3 * 30) : 0
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: peek.model ? peek.model.targets : []
            currentIndex: peek.model ? peek.model.current : -1
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            delegate: Item {
                id: targetRow
                required property int index
                required property var modelData

                readonly property bool current: peek.model && targetRow.index === peek.model.current

                width: targetList.width
                height: 30

                Rectangle {
                    anchors.fill: parent
                    anchors.margins: 1
                    radius: Theme.radius
                    color: targetRow.current ? Theme.accentFill
                                             : (rowHover.hovered ? Theme.hover : "transparent")
                }

                Column {
                    anchors.fill: parent
                    anchors.leftMargin: 8
                    anchors.rightMargin: 8

                    Text {
                        width: parent.width
                        text: targetRow.modelData.file + ":" + targetRow.modelData.line
                        color: targetRow.current ? Theme.text : Theme.textSecondary
                        font.pixelSize: 10
                        elide: Text.ElideMiddle
                    }

                    Text {
                        width: parent.width
                        text: targetRow.modelData.text
                        color: targetRow.current ? Theme.text : Theme.textSecondary
                        font.family: Theme.monoFont
                        font.pixelSize: 11
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                    }
                }

                HoverHandler { id: rowHover }

                MouseArea {
                    anchors.fill: parent
                    onClicked: {
                        if (peek.model)
                            peek.model.current = targetRow.index
                    }
                    onDoubleClicked: peek.accept()
                }
            }
        }

        Rectangle {
            width: parent.width
            height: peek.manyTargets ? 1 : 0
            color: Theme.border
        }

        // Тело: отрывок файла вокруг объявления — номера строк и текст, строка
        // объявления подсвечена. Читать отрывок глазами дешевле, чем открывать
        // чужой файл вкладкой.
        ListView {
            id: previewList
            objectName: "peekPreview"
            width: parent.width
            // Потолок — треть островка: объявление не должно закрыть собой файл.
            height: Math.min(contentHeight, 320)
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: peek.model ? peek.model.preview : []
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            delegate: Rectangle {
                id: previewRow
                required property var modelData

                width: previewList.width
                height: 16
                color: previewRow.modelData.target ? Theme.accentFill : "transparent"

                Row {
                    anchors.fill: parent
                    spacing: 8

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        width: 34
                        text: previewRow.modelData.number
                        color: Theme.textDim
                        font.family: Theme.monoFont
                        font.pixelSize: Theme.editorFontSize - 2
                        horizontalAlignment: Text.AlignRight
                    }

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        width: previewList.width - 50
                        text: previewRow.modelData.text
                        color: Theme.text
                        font.family: Theme.monoFont
                        font.pixelSize: Theme.editorFontSize - 2
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                    }
                }
            }
        }

        // Пустой отрывок объясняет себя: «файл не читается», «строки N в файле
        // нет», «объявление не найдено» — разные состояния.
        Text {
            objectName: "peekNote"
            visible: !peek.model || peek.model.preview.length === 0
            width: parent.width
            height: visible ? 34 : 0
            text: {
                if (!peek.model)
                    return qsTr("Нет ответа сервера")
                if (peek.model.previewNote.length > 0)
                    return peek.model.previewNote
                return peek.model.note.length > 0 ? peek.model.note : qsTr("спрашиваю сервер…")
            }
            color: Theme.textSecondary
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            leftPadding: 8
            rightPadding: 8
            font.pixelSize: Theme.fontSize - 1
            elide: Text.ElideRight
        }

        // Подсказка клавиш: Enter — вкладкой, Esc — закрыть. Без неё про
        // «Открыть» догадаться неоткуда.
        Text {
            width: parent.width
            height: 20
            text: qsTr("Enter — открыть вкладкой, Esc — закрыть")
            color: Theme.textDim
            font.pixelSize: 10
            horizontalAlignment: Text.AlignRight
            rightPadding: 8
            verticalAlignment: Text.AlignVCenter
        }
    }
}
