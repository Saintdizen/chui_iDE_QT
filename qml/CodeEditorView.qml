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

    // Ищем сразу на C++-стороне (QTextDocument::find) и храним совпадения как
    // позиции: подсветка в TextEdit не может перерисовать себя сама.
    property string findNeedle: ""
    property int findCurrent: -1
    property var findHits: []
    property bool inSearch: false
    // На документе сейчас лежит подсветка вхождений: нужна, чтобы не гонять
    // полный проход mergeCharFormat по файлу на каждое нажатие в редакторе.
    property bool highlightsActive: false
    // Видимость панели — отдельное свойство, а не производное от findNeedle:
    // иначе Ctrl+F с пустым полем ничего бы не показывал.
    property bool findPanelOpened: false
    readonly property bool findOpen: findPanelOpened

    // Строка, к которой надо перейти после привязки документа. Панель поиска
    // по проекту открывает файл и сразу просит строку, а текст с новым
    // документом приходит чуть позже — ждём привязки.
    property int pendingLine: -1

    // ── Наведение и переход к определению ───────────────────────────────
    // Контроллер приложения: через него уходят вопросы языковому серверу.
    property var controller: null
    // Текст подсказки и место над ним (координаты root). Пустая строка —
    // подсказки нет.
    property string hoverText: ""
    property point hoverAt: Qt.point(0, 0)
    // Позиция документа, о которой спросили: по ней сверяется ответ.
    property int hoverPending: -1

    function scheduleHover() {
        hoverText = ""
        if (hover.hovered && controller && view.selectionStart === view.selectionEnd)
            hoverTimer.restart()
        else
            hoverTimer.stop()
    }

    function requestHoverNow() {
        if (!hover.hovered || !controller)
            return
        // positionAt ждёт координаты TextEdit, а попап живёт в root:
        // разница — прокрутка Flickable.
        const p = hover.point.position
        hoverAt = Qt.point(p.x - fl.contentX, p.y - fl.contentY)
        hoverPending = view.positionAt(p.x, p.y)
        controller.requestHover(hoverPending)
    }

    function requestDefinitionAt(position) {
        if (controller && position >= 0)
            controller.requestDefinition(position)
    }

    // Замены идут через C++ блоком правок, чтобы Ctrl+Z снимал замену целиком.
    function replaceCurrent(replacement) {
        if (findCurrent < 0 || findCurrent >= findHits.length)
            return
        const hit = findHits[findCurrent]
        setSelection(hit.start, hit.start + hit.length)
        deleteSelectedText()
        setSelection(hit.start, hit.start)
        insertPlainText(replacement)
        // Сдвиг длин меняет все последующие позиции — пересчитываем заново,
        // а не правим список вручную.
        searchChanged()
        if (findHits.length > 0) {
            findCurrent = Math.min(findCurrent, findHits.length - 1)
            jumpToCurrentHit()
        }
    }

    function replaceAll(replacement) {
        if (findHits.length === 0)
            return
        beginUndoBlock()
        // С конца: правка с начала сдвигала бы все следующие позиции.
        for (let i = findHits.length - 1; i >= 0; --i) {
            const hit = findHits[i]
            setSelection(hit.start, hit.start + hit.length)
            deleteSelectedText()
            setSelection(hit.start, hit.start)
            insertPlainText(replacement)
        }
        endUndoBlock()
        searchChanged()
    }

    // Подсветку рисует C++ (ExtraSelection): у TextEdit нет своего слоя
    // подсветки, не ломающего выделение. QML только присылает C++ строку и
    // просит пересчитать список вхождений.
    function searchChanged() {
        // Подсветка меняет форматы документа, а TextEdit отвечает на это
        // textChanged — без флага searchChanged вызывал бы сам себя.
        if (inSearch)
            return
        inSearch = true
        findHits = findNeedle.length > 0 ? searchAll(findNeedle) : []
        findCurrent = findHits.length > 0 ? Math.min(Math.max(findCurrent, 0), findHits.length - 1) : -1
        // Пустой запрос без подсветки — нечего снимать: clearHighlights()
        // перебирает весь документ, а onTextChanged зовёт нас на каждый символ.
        if (findNeedle.length > 0 || highlightsActive) {
            highlightMatches(findNeedle, findHits, findCurrent)
            highlightsActive = findNeedle.length > 0
        }
        inSearch = false
    }

    // QTextDocument::find живёт в C++: на QML его не вынести без дублирования
    // логики wrap-around и case-sensitivity.
    function searchAll(needle) {
        return needle.length > 0 ? findMatches(needle) : []
    }

    function syncSelection() {
        // TextEdit с keepCursorVisible переносит каретку сам, но C++ о новых
        // границах не знает — синхронизируем зеркало явно.
        setSelection(view.selectionStart, view.selectionEnd)
    }

    // ── Поиск ──────────────────────────────────────────────────────────────

    function openFind() {
        findPanelOpened = true
        focusFindField()
    }

    function closeFind() {
        findPanelOpened = false
        findNeedle = ""
        findHits = []
        findCurrent = -1
        clearHighlights()
        highlightsActive = false
        view.forceActiveFocus()
    }

    function focusFindField() {
        // Поле создаётся только при findPanelOpened: даём ему жизнь в том
        // же тике, иначе forceActiveFocus() уйдёт в никуда.
        Qt.callLater(() => { if (findField) findField.forceActiveFocus() })
    }

    function findNext() {
        if (findHits.length === 0) {
            // Панель закрыта, а F3 всё равно нажали — открываем и ищем.
            if (findNeedle.length === 0)
                openFind()
            return
        }
        findCurrent = (findCurrent + 1) % findHits.length
        jumpToCurrentHit()
    }

    function findPrev() {
        if (findHits.length === 0)
            return
        findCurrent = (findCurrent - 1 + findHits.length) % findHits.length
        jumpToCurrentHit()
    }

    function jumpToCurrentHit() {
        if (findCurrent < 0 || findCurrent >= findHits.length)
            return
        const hit = findHits[findCurrent]
        highlightMatches(findNeedle, findHits, findCurrent)
        // Выделяем вхождение — пользователь сразу видит, куда попал, и может
        // заменить его набором с клавиатуры.
        view.select(hit.start, hit.start + hit.length)
        view.cursorPosition = hit.start + hit.length
        view.forceActiveFocus()
    }

    // ── Переход к строке ────────────────────────────────────────────────
    // Из панели поиска по проекту: файл открывает контроллер, редактор только
    // ставит каретку. Строка считается по text самого TextEdit — так же, как
    // cursorLine, и не зависит от того, чем QTextDocument считает переводы строк.
    function gotoLine(line) {
        if (line <= 0)
            return
        pendingLine = line
        applyPendingLine()
    }

    function applyPendingLine() {
        if (pendingLine <= 0 || view.length === 0)
            return
        const text = view.text
        let pos = 0
        for (let l = 1; l < pendingLine; ++l) {
            const nl = text.indexOf("\n", pos)
            if (nl < 0) {
                pos = text.length
                break
            }
            pos = nl + 1
        }
        pendingLine = -1
        setSelection(pos, pos)
        view.cursorPosition = pos
        view.forceActiveFocus()
        view.followCursor()
    }

    // ── Редактирование ──────────────────────────────────────────────────
    // Табуляция: при выделении — по строкам, без выделения — четыре пробела.
    function indentSelection(outdent) {
        syncSelection()
        const from = Math.min(view.selectionStart, view.selectionEnd)
        const to = Math.max(view.selectionStart, view.selectionEnd)
        if (!outdent && from === to) {
            insertPlainText("    ")
            return
        }
        if (outdent)
            outdentLines(from, to)
        else
            indentLines(from, to)
    }

    // ── Сдвиг строк ────────────────────────────────────────────────────────
    // Правим по одной строке с конца: вставка в начале строки сместила бы
    // позиции всех последующих, и правка уехала бы на соседние строки.
    function indentLines(from, to) {
        const starts = lineStartsIn(from, to)
        for (let i = starts.length - 1; i >= 0; --i)
            insertAt(starts[i], "    ")
    }

    function outdentLines(from, to) {
        const starts = lineStartsIn(from, to)
        for (let i = starts.length - 1; i >= 0; --i) {
            const start = starts[i]
            let strip = 0
            while (strip < 4 && view.text.charAt(start + strip) === " ")
                ++strip
            // Табуляция снимается целиком — иначе один Shift+Tab съедал бы
            // её лоскутками.
            if (strip === 0 && view.text.charAt(start) === "\t")
                strip = 1
            if (strip > 0)
                removeAt(start, strip)
        }
    }

    // Вставка/удаление по абсолютной позиции — через C++, чтобы попасть в
    // документ и остаться одной записью undo-стека.
    function insertAt(pos, text) {
        setSelection(pos, pos)
        insertPlainText(text)
    }

    function removeAt(pos, length) {
        setSelection(pos, pos + length)
        deleteSelection()
    }

    // Начала всех строк, задетых [from, to]; если выделение кончается в
    // колонке 0 — последняя строка не входит.
    function lineStartsIn(from, to) {
        const text = view.text
        const starts = [from === 0 ? 0 : text.lastIndexOf("\n", from - 1) + 1]
        let i = starts[0]
        while (i <= to) {
            const nl = text.indexOf("\n", i)
            if (nl < 0 || nl >= to)
                break
            starts.push(nl + 1)
            i = nl + 1
        }
        return starts
    }

    // Tab при каретке сразу после открывающей скобки уводит на уровень
    // вложенности. Возвращает false, если скобки нет — вызывающий сделает
    // обычный отступ.
    function indentToBracketTab() {
        syncSelection()
        const pos = view.cursorPosition
        if (view.selectionStart !== view.selectionEnd)
            return false
        const before = view.text.substring(Math.max(0, pos - 1), pos)
        if (before !== "{" && before !== "(" && before !== "[")
            return false
        // Вставляем утроенный отступ и ставим каретку перед вставленными
        // символами: это "надевание" пустого блока {\n    \n}.
        const lineStart = view.text.lastIndexOf("\n", pos - 1) + 1
        const base = view.text.substring(lineStart, pos).match(/^[ \t]*/)[0]
        const nl = view.text.charAt(pos)
        if (nl !== "\n")
            return false
        const closing = view.text.substring(pos + 1).match(/^[ \t]*/)[0]
        const inner = base + "    "
        insertPlainText("\n" + inner + "\n" + base)
        // Каретка теперь в конце вставки — вернуть её на строку inner.
        setSelection(pos + 1 + inner.length, pos + 1 + inner.length)
        view.cursorPosition = pos + 1 + inner.length
        void closing
        return true
    }

    // Ctrl+/ — закомментировать или раскомментировать строки выделения.
    // Одинарный prefix для C/C++/JS/QML; для языков с '#' вызов приходит
    // с другим prefix снаружи.
    function toggleComment(prefix) {
        prefix = prefix || "//"
        syncSelection()
        // Имя важно: метод C++ называется toggleLineComment, иначе эта обёртка
        // вызывала бы сама себя.
        root.toggleLineComment(prefix)
        view.cursorPosition = Math.min(view.cursorPosition, view.length)
    }

    // Удаление выделения через документ: QTextDocument должен увидеть правку,
    // иначе undo-стек не получит записи и Ctrl+Z вернёт не то.
    function deleteSelection() {
        syncSelection()
        if (view.selectionStart === view.selectionEnd)
            return
        deleteSelectedText()
    }

    function typeNewline() {
        syncSelection()
        const pos = view.cursorPosition
        const text = view.text
        const lineStart = text.lastIndexOf("\n", pos - 1) + 1
        const current = text.substring(lineStart, pos)
        const base = current.match(/^[ \t]*/)[0]
        const trimmed = current.substring(base.length)

        // После '{' углубляемся на шаг; если каретка стоит перед закрывающей
        // скобкой — сначала уводим её вниз на уровень наружу, потом углубляемся.
        const opens = /[\{\[\(]$/.test(trimmed)
        const closesAhead = /^[ \t]*[\]\}\)]/.test(text.substring(pos))
        const closesLine = /^[ \t]*[\]\}\)][ \t]*$/.test(current) && base.length >= 4

        const inner = (opens || closesAhead) ? base + "    " : (closesLine ? base.substring(4) : base)

        // Одна правка — одна запись в undo-стеке: C++ пишет блоком.
        if (opens && closesAhead) {
            insertPlainText("\n" + inner + "\n" + base)
            // Возвращаем каретку на «внутреннюю» строку, между скобками.
            view.cursorPosition = pos + 1 + inner.length
        } else {
            insertPlainText("\n" + inner)
            view.cursorPosition = pos + 1 + inner.length
        }
    }
    // TextEdit создаётся раньше, чем приходит document из панели: в
    // onCompleted привязка ещё null. Перепривязываемся на изменение document.
    onDocumentChanged: {
        attachTextDocument(view.textDocument)
        setEditorFont(view.font)
        findHits = []
        findCurrent = -1
        // Файл из панели поиска уже ждёт строку: текст появился только сейчас.
        applyPendingLine()
    }

    // Текущая позиция каретки — строкой и столбцом (1-based), как в статусбаре IDE.
    readonly property int cursorLine: {
        void view.cursorPosition
        const s = view.text
        let line = 1
        const upto = Math.min(view.cursorPosition, s.length)
        for (let i = 0; i < upto; ++i)
            if (s.charCodeAt(i) === 10)
                ++line
        return line
    }

    readonly property int cursorColumn: {
        void view.cursorPosition
        const s = view.text
        const upto = Math.min(view.cursorPosition, s.length)
        const nl = s.lastIndexOf("\n", upto - 1)
        return upto - nl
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

            // Наведение: запрос уходит, только когда мышь остановилась —
            // таймер перезапускается на каждое движение.
            HoverHandler {
                id: hover
                acceptedDevices: PointerDevice.Mouse
                onHoveredChanged: root.scheduleHover()
                onPointChanged: root.scheduleHover()
            }

            // Ctrl+клик — переход к определению. Без Ctrl обработчик выключен,
            // иначе перехватывал бы обычные клики и каретка не ставилась бы.
            TapHandler {
                acceptedButtons: Qt.LeftButton
                enabled: (hover.point.modifiers & Qt.ControlModifier) !== 0
                onSingleTapped: (eventPoint) => root.requestDefinitionAt(
                    view.positionAt(eventPoint.position.x, eventPoint.position.y))
            }

            // Tab по умолчанию уводит фокус на следующий элемент: редактор
            // терял клавиатуру. Enter сохраняет отступ текущей строки.
            Keys.onPressed: (event) => {
                // Отмена/повтор. QTextEdit сам ловит Ctrl+Z только когда
                // забирает клавиатуру целиком; здесь фокус наш, событие
                // до него не доходит — гоняем по undo-стеку документа вручную.
                if (event.matches(StandardKey.Undo)) {
                    root.undo()
                    event.accepted = true
                    return
                }
                if (event.matches(StandardKey.Redo)) {
                    root.redo()
                    event.accepted = true
                    return
                }
                // F12 — переход к определению под кареткой.
                if (event.key === Qt.Key_F12) {
                    root.requestDefinitionAt(view.cursorPosition)
                    event.accepted = true
                    return
                }
                // Ctrl+F — открыть строку поиска. Esc в поле закрывает её.
                if (event.key === Qt.Key_F && (event.modifiers & Qt.ControlModifier)) {
                    root.openFind()
                    event.accepted = true
                    return
                }
                // F3 / Shift+F3 — следующее/предыдущее вхождение без открытия панели.
                if (event.key === Qt.Key_F3) {
                    if (event.modifiers & Qt.ShiftModifier)
                        root.findPrev()
                    else
                        root.findNext()
                    event.accepted = true
                    return
                }
                // Ctrl+/ — закомментировать/раскомментировать строки выделения.
                // Идёт до проверки Tab: раскладка может слать другой модификатор.
                if ((event.key === Qt.Key_Slash && (event.modifiers & Qt.ControlModifier))) {
                    root.toggleComment()
                    event.accepted = true
                    return
                }
                if (event.key === Qt.Key_Tab) {
                    // С брекетом под кареткой Tab уводит на уровень вложенности,
                    // иначе — обычный отступ.
                    if (selectionStart === selectionEnd && !root.indentToBracketTab())
                        root.indentSelection(false)
                    event.accepted = true
                } else if (event.key === Qt.Key_Backtab) {
                    root.indentSelection(true)
                    event.accepted = true
                } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                    // Отступ новой строки — либо глубже текущего (после '{'),
                    // либо как у текущего, но при закрывающей скобке — на уровень
                    // наружу. Логика в C++, здесь только вызов.
                    root.typeNewline()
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

            // Показ «3 из 17» и подсветка вхождений — в CodeEditorView.search*.
            // Здесь только перевод курсора к началу найденного и обновление
            // счётчика: саму подсветку кладёт C++ через ExtraSelection.
            onTextChanged: {
                // Подсказка наведения относится к прежнему тексту — после
                // правки её место уже не то.
                root.hoverText = ""
                root.searchChanged()
            }

            // C++ не видит выделение QML-объекта — держим зеркало актуальным.
            onCursorPositionChanged: root.syncSelection()
            onSelectionStartChanged: root.syncSelection()
            onSelectionEndChanged: root.syncSelection()

            Component.onCompleted: {
                root.attachTextDocument(textDocument)
                root.setEditorFont(view.font)
                // Undo-стек QTextDocument готов к работе сразу: QML правит текст
                // только через root.* (insert/surround/toggle), а они пишут в
                // документ блоком правок — Ctrl+Z на TextEdit тогда откатывает
                // весь блок целиком, а не по символу.
            }

        }
    }

    // Ответ сервера на наведение. Показываем, только если мышь всё ещё там,
    // о чём спрашивали: иначе подсказка всплывала бы над другим местом.
    Connections {
        target: root.controller
        ignoreUnknownSignals: true

        function onHoverInfo(text, line, character) {
            if (!hover.hovered || !root.controller)
                return
            const p = hover.point.position
            const where = root.lineColumnAt(view.positionAt(p.x, p.y))
            if (!where || where.line !== line || where.character !== character)
                return
            root.hoverText = text
        }
    }

    Timer {
        id: hoverTimer
        interval: 450
        onTriggered: root.requestHoverNow()
    }

    // Подсказка наведения: сервер отдаёт текст с разметкой Markdown, но
    // показываем его как есть — подсветки разметки в подсказке нет.
    Rectangle {
        id: hoverPopup
        visible: root.hoverText.length > 0
        x: Math.max(4, Math.min(root.hoverAt.x + 12, root.width - width - 4))
        y: Math.max(4, Math.min(root.hoverAt.y + 18, root.height - height - 4))
        width: Math.min(hoverLabel.implicitWidth + 16, 460)
        height: hoverLabel.implicitHeight + 12
        color: Theme.surfacePopup
        border.color: Theme.border
        border.width: 1
        radius: Theme.radius
        z: 20

        Text {
            id: hoverLabel
            x: 8
            y: 6
            width: parent.width - 16
            text: root.hoverText
            color: Theme.text
            font.family: Theme.monoFont
            font.pixelSize: Theme.fontSize - 1
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
    }

    // Панель поиска — поверх верхнего края, а не соседний элемент: Flickable
    // занял весь root, и соседа класть некуда без сдвига текста.
    Rectangle {
        id: findPanel
        visible: root.findPanelOpened
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.margins: 8
        width: Math.min(parent.width - 16, 460)
        // Две строки: поиск и замена. Высота следует за содержимым, а не
        // константа — иначе вторая строка вылезала бы за рамку.
        height: 40 + (replaceRow.visible ? 36 : 0)
        radius: 6
        color: Theme.surfacePopup
        border.color: Theme.border
        border.width: 1
        z: 10

        TextField {
            id: findField
            anchors.left: parent.left
            anchors.leftMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width - findCount.width - 76
            placeholderText: qsTr("Найти…")
            text: root.findNeedle
            selectByMouse: true
            font.family: view.font.family
            font.pixelSize: view.font.pixelSize

            // Набор в поле перезапускает поиск: подсветка идёт за кареткой.
            onTextChanged: {
                root.findNeedle = text
                root.findCurrent = -1
                root.searchChanged()
            }

            Keys.onPressed: (event) => {
                // Enter/F3 — следующее, Shift+Enter — предыдущее.
                if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                        || event.key === Qt.Key_F3) {
                    if (event.modifiers & Qt.ShiftModifier)
                        root.findPrev()
                    else
                        root.findNext()
                    event.accepted = true
                } else if (event.key === Qt.Key_Escape) {
                    root.closeFind()
                    event.accepted = true
                }
            }
        }

        Text {
            id: findCount
            anchors.right: closeButton.left
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            // «3 из 17»: при пустом вводе — прочерк, а не «0 из 0».
            text: root.findHits.length === 0
                  ? (root.findNeedle.length > 0 ? qsTr("нет") : "")
                  : (root.findCurrent + 1) + " / " + root.findHits.length
            color: root.findHits.length === 0 && root.findNeedle.length > 0
                   ? Theme.red : Theme.text
            font.family: view.font.family
            font.pixelSize: 12
        }

        Button {
            id: closeButton
            anchors.right: parent.right
            anchors.rightMargin: 4
            anchors.top: parent.top
            anchors.topMargin: 6
            width: 28
            height: 28
            flat: true
            text: "×"
            onClicked: root.closeFind()
        }

        Row {
            id: replaceRow
            // Не visible: false — строка показывается всегда, но при отсутствии
            // вхождений пустует. Прятать её — значит дёргать высоту панели на
            // каждом нажатии клавиши в поле поиска.
            visible: true
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            anchors.top: parent.top
            anchors.topMargin: 42
            spacing: 6

            TextField {
                id: replaceField
                // Ширина от панели, а не от Row: у Row width — сумма детей,
                // и parent.width здесь дал бы циклическую зависимость.
                width: findPanel.width - replaceOne.width - replaceAllButton.width - 30
                placeholderText: qsTr("Заменить на…")
                selectByMouse: true
                font.family: view.font.family
                font.pixelSize: view.font.pixelSize

                Keys.onPressed: (event) => {
                    // Enter из поля замены — заменить текущее и перейти дальше,
                    // это привычно из редакторов.
                    if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                        root.replaceCurrent(text)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Escape) {
                        root.closeFind()
                        event.accepted = true
                    }
                }
            }

            Button {
                id: replaceOne
                text: qsTr("Заменить")
                enabled: root.findHits.length > 0
                onClicked: root.replaceCurrent(replaceField.text)
            }

            Button {
                id: replaceAllButton
                enabled: root.findHits.length > 0
                // Необратимая на вид операция — подтверждаем количеством:
                // «Все (17)» лучше, чем диалог на каждый случай.
                text: root.findHits.length > 1 ? qsTr("Все (%1)").arg(root.findHits.length) : qsTr("Все")
                onClicked: root.replaceAll(replaceField.text)
            }
        }
    }
}
