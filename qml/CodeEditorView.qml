import QtQuick
import QtQuick.Controls
import ChuiIde

// CodeEditorView — C++-item (QQuickItem) + нативный TextEdit сверху.
//
// Отдельный QML-файл нужен потому, что QML-компонент с тем же именем, что у
// C++-типа, затеняет его: файл CodeEditorItem.qml объявлял бы сам себя.
//
// Сам item не рисует: он только держит связь с документом модели. TextEdit
// создаёт собственный QQuickTextDocument, и через attachTextDocument() item
// подсаживает в него QTextDocument активного файла. Отсюда нативные курсор,
// IME, выделение и ввод — без ручного render() в pixmap.
CodeEditorItem {
    id: root

    readonly property alias view: view

    // Запас прокрутки справа/снизу: без него каретка в конце самой длинной
    // строки упирается в правую рамку вплотную (плюс есть куда доскроллить
    // последнюю строку, а не прилипать ею к нижнему краю).
    readonly property int scrollMargin: 16

    // TextEdit создаётся раньше, чем приходит document из панели: в
    // onCompleted привязка ещё null. Перепривязываемся на изменение document.
    onDocumentChanged: {
        attachTextDocument(view.textDocument)
        setEditorFont(view.font)
    }

    Flickable {
        id: fl
        anchors.fill: parent
        // Весь скролл — только здесь; клипает текст тоже Flickable.
        clip: true
        // +scrollMargin: запас справа и снизу, иначе каретка липнет к рамке
        // (в конце самой длинной строки прокрутка упирается в contentWidth).
        contentWidth: Math.max(view.contentWidth + root.scrollMargin, width)
        contentHeight: Math.max(view.contentHeight + root.scrollMargin, height)
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.AutoFlickDirection
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }

        TextEdit {
            id: view
            // Размер — по всему тексту. Было height: fl.height и clip: true:
            // Qt тогда рисует только первые строки (layout обрезан по высоте
            // item), и после любой прокрутки экран был пустой — виден был
            // только самый верх файла. За пределы панели текст не вылезает:
            // клипает сам Flickable.
            // Ширина — по самой длинной строке, но не меньше вьюпорта.
            // Внимание: привязываться к view.contentWidth / view.implicitWidth
            // нельзя — Qt даёт binding loop на width (проверено в живом
            // приложении). root.contentWidth считает C++ по
            // QTextDocument::idealWidth и от width не зависит.
            // А при width: fl.width Qt не рисует текст правее рамки item —
            // проверено попиксельно: после прокрутки вправо в строке было 0
            // тёмных точек. +8 — чтобы округление не срезало последний глиф.
            width: Math.max(fl.width, root.contentWidth + 8)
            height: view.contentHeight
            textFormat: TextEdit.PlainText
            color: Theme.text
            selectionColor: Theme.accent
            selectedTextColor: Theme.surface
            font.family: Theme.monoFont
            font.pixelSize: Theme.fontSize
            wrapMode: TextEdit.NoWrap
            persistentSelection: true
            focus: true

            // Flickable не следит за кареткой: без этого курсор уезжает за край
            // и набираемый текст не виден.
            onCursorRectangleChanged: view.followCursor()
            onActiveFocusChanged: if (activeFocus) view.followCursor()

            function followCursor() {
                if (fl.width <= 0 || fl.height <= 0)
                    return
                const r = cursorRectangle
                if (r.y < fl.contentY)
                    fl.contentY = Math.max(0, r.y)
                else if (r.y + r.height > fl.contentY + fl.height)
                    fl.contentY = Math.min(Math.max(0, fl.contentHeight - fl.height),
                                           r.y + r.height - fl.height)
                if (r.x < fl.contentX)
                    fl.contentX = Math.max(0, r.x)
                else if (r.x + r.width > fl.contentX + fl.width)
                    fl.contentX = Math.min(Math.max(0, fl.contentWidth - fl.width),
                                           r.x + r.width - fl.width)
            }

            // Tab по умолчанию уводит фокус на следующий элемент: редактор
            // терял клавиатуру. Enter сохраняет отступ текущей строки.
            Keys.onPressed: (event) => {
                if (event.key === Qt.Key_Tab) {
                    view.indentSelection(false)
                    event.accepted = true
                } else if (event.key === Qt.Key_Backtab) {
                    view.indentSelection(true)
                    event.accepted = true
                } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                    const pos = cursorPosition
                    const lineStart = text.lastIndexOf("\n", pos - 1) + 1
                    const indent = text.substring(lineStart, pos).match(/^[ \t]*/)[0]
                    view.typeText("\n" + indent)
                    event.accepted = true
                }
            }

            // Вставка с заменой выделения: insert() выделение не убирает.
            function typeText(str) {
                const from = Math.min(selectionStart, selectionEnd)
                const to = Math.max(selectionStart, selectionEnd)
                if (from !== to)
                    remove(from, to)
                insert(from === to ? cursorPosition : from, str)
            }

            // Начала строк, попадающих в [from, to] — с конца, чтобы индексы
            // не съезжали при вставке/удалении отступа.
            function lineStartsIn(from, to) {
                const starts = []
                let i = text.lastIndexOf("\n", from - 1) + 1
                while (i <= to) {
                    starts.push(i)
                    const nl = text.indexOf("\n", i)
                    if (nl < 0 || nl >= to)
                        break
                    i = nl + 1
                }
                return starts.reverse()
            }

            function indentSelection(outdent) {
                const from = Math.min(selectionStart, selectionEnd)
                const to = Math.max(selectionStart, selectionEnd)
                const starts = lineStartsIn(from, to)
                if (!outdent && starts.length <= 1) {
                    view.typeText("    ")
                    return
                }
                for (const s of starts) {
                    if (!outdent) {
                        insert(s, "    ")
                    } else if (text.charAt(s) === "\t") {
                        remove(s, s + 1)
                    } else if (text.substring(s, s + 4) === "    ") {
                        remove(s, s + 4)
                    }
                }
            }

            Component.onCompleted: {
                root.attachTextDocument(textDocument)
                root.setEditorFont(view.font)
            }

        }
    }
}
