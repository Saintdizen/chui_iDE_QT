pragma ComponentBehavior: Bound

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
    // История поиска (find.json): панель открывается с прошлым запросом, а
    // Up/Down в поле листают прежние. Список перечитывается явно после записи:
    // Q_INVOKABLE в привязке не даёт сигнала об изменении.
    property var findHistory: []
    // Смещение листания: -1 — поле не из истории.
    property int findHistoryIndex: -1
    // Вторая половина той же истории — строки замены. Отдельный список, а не
    // пары «искал → заменил»: замена живёт своей жизнью (её правят перед
    // нажатием), а поле «Заменить на…» начинается с прошлой, а не с пустоты.
    property var findReplaceHistory: []
    property int findReplaceHistoryIndex: -1
    // Поле «к строке» (Ctrl+G) — та же мысль: отдельное свойство видимости,
    // иначе открыть поле без номера было бы нечем.
    property bool gotoPanelOpened: false

    // Строка, к которой надо перейти после привязки документа. Панель поиска
    // по проекту открывает файл и сразу просит строку, а текст с новым
    // документом приходит чуть позже — ждём привязки.
    property int pendingLine: -1
    // Столбец того же перехода (0 — в начало строки): место каретки в закрытой
    // вкладке помнит и его.
    property int pendingColumn: 0

    // ── Контекстное меню ───────────────────────────────────────────────
    // «Спросить об этом» — единственное действие меню, которое знает не только
    // редактор: что именно выделено, собирает EditorPane (ему виден документ
    // и путь файла), поэтому наружу уходит только сигнал.
    signal askRequested()
    // «Переписать выделенное…»: та же дорога, что у «Спросить об этом», но
    // композер открывается с командой /rewrite — по ней контроллер добавляет
    // инструкцию править именно эти строки и только через edit_file (снимок
    // хода, дифф и «Вернуть как было» уже висят на нём).
    signal rewriteRequested()
    // Shift+F12: список ссылок на слово под кареткой. Запрос ушёл в контроллер,
    // а панель показывает Main — редактор про нижние панели не знает.
    signal referencesRequested()
    // Alt+F12: определение островком. Запрос ушёл в контроллер, а островок
    // показывает EditorPane — редактор про островки над собой не знает.
    signal peekDefinitionRequested()
    readonly property bool hasSelection: view.selectionStart !== view.selectionEnd

    function requestReferences() {
        if (!root.controller)
            return
        root.controller.requestReferencesAt(view.cursorPosition)
        root.referencesRequested()
    }

    // Shift+Alt+F по выделению: сервер выравнивает только выделенные строки, а не
    // весь файл. Смещения уходят как есть (выделение мышью снизу вверх бывает
    // перевёрнутым), а строки из них считает контроллер: документ и LSP-
    // координаты — там. false — выделения нет, и Main форматирует файл целиком.
    function formatSelection() {
        if (!root.controller)
            return false
        const from = Math.min(view.selectionStart, view.selectionEnd)
        const to = Math.max(view.selectionStart, view.selectionEnd)
        if (from === to)
            return false
        root.controller.formatSelection(from, to)
        return true
    }

    // Открыть меню у мыши: правый клик в offscreen не сделать — отсюда же
    // зовёт отладочный хук. atX/atY — точка щелчка в координатах редактора;
    // без них (хук, клавиатура) — у каретки: popup() без точки открывал меню
    // в левом верхнем углу окна (10, 10), где бы ни был курсор.
    function openContextMenu(atX, atY) {
        let x = atX
        let y = atY
        if (x === undefined || y === undefined) {
            x = view.cursorRectangle.x - fl.contentX
            y = view.cursorRectangle.y - fl.contentY + view.cursorRectangle.height
        }
        // Меню не вылезает за окно: у самого края оно раскрывалось бы
        // за границей и часть пунктов было бы не нажать.
        const w = Math.max(editMenu.implicitWidth, editMenu.width)
        const h = Math.max(editMenu.implicitHeight, editMenu.height)
        const px = Math.round(Math.max(4, Math.min(x, root.width - w - 4)))
        const py = Math.round(Math.max(4, Math.min(y, root.height - h - 4)))
        editMenu.popup(root, px, py)
    }

    // ── Правка агента в самом редакторе (F7) ─────────────────────────────
    // Модель обзора — у контроллера (EditReviewModel): одна правка за раз.
    // У заглушки контроллера в тестах её может не быть.
    readonly property var review: root.controller && root.controller.editReview !== undefined
                                  ? root.controller.editReview : null

    // Метки участков в документе — только для своей вкладки: обзор один на всё
    // окно, а вкладок много, и подсветка чужих строк — это подсветка наугад.
    function syncReviewMarks() {
        if (!root.review || !root.document || !root.review.active
                || root.review.document !== root.document) {
            root.clearDiffMarks()
            return
        }
        root.setDiffMarks(root.review.marks)
    }

    // Каретка к текущему участку — по нему же и «было/стало».
    function jumpToReviewHunk() {
        if (!root.review || !root.review.active || !root.document
                || root.review.document !== root.document)
            return
        const line = root.review.currentLine
        if (line > 0)
            root.gotoLine(line)
    }

    function reviewStep(delta) {
        if (!root.review || !root.review.active)
            return
        const moved = delta < 0 ? root.review.prev() : root.review.next()
        if (moved)
            root.jumpToReviewHunk()
    }

    // Решения по текущему участку — одна дорога для плашки и клавиш: после
    // решения участок мог исчезнуть вместе с обзором, поэтому проверка внутри.
    function reviewAccept() {
        if (!root.review || !root.review.active)
            return
        root.review.accept(root.review.currentIndex)
        root.syncReviewMarks()
        root.jumpToReviewHunk()
    }

    function reviewRevert() {
        if (!root.review || !root.review.active)
            return
        root.review.revert(root.review.currentIndex)
        root.syncReviewMarks()
        root.jumpToReviewHunk()
    }

    // ── Мультикурсор ───────────────────────────────────────────────────
    // Каретка, которой владеет TextEdit, остаётся одна (нативный ввод, IME,
    // выделение мышью), а дополнительные живут в C++: там же и правки — одной
    // записью undo-стека. Здесь — только отрисовка и клавиши.
    property var multiCarets: []

    // Каретка TextEdit и список для отрисовки. Единственный путь, которым
    // правка из C++ возвращается в TextEdit: кареткой владеет сам TextEdit и о
    // правках через документ не знает.
    function takeCarets() {
        // Список — первым делом: правка уже уменьшила текст, и отрисовка,
        // пересчитанная на изменении размеров, иначе успела бы взять старые
        // смещения (и спросить у TextEdit место за концом текста).
        multiCarets = extraCursors()
        const limit = Math.max(0, view.length)
        const a = Math.max(0, Math.min(caretPosition, limit))
        const b = Math.max(0, Math.min(anchorPosition, limit))
        // cursorPosition трогаем только без выделения: его установка снимает
        // выделение (QTextCursor::setPosition двигает и якорь) — после Ctrl+D
        // слово осталось бы с кареткой вместо рамки.
        if (a === b)
            view.cursorPosition = a
        else
            view.select(Math.min(a, b), Math.max(a, b))
    }

    // Прямоугольники кареток и их выделений — в координатах текста: TextEdit
    // рисует только свою каретку, остальные — слой поверх (см. Repeater ниже).
    function buildCaretRects() {
        const list = multiCarets
        // Зависимость от раскладки: шрифт и ширина меняют координаты символов.
        void (view.contentWidth + view.contentHeight + indentPixels)
        // Потолок — по тексту: смещения из списка могли быть посчитаны до
        // последней правки, а TextEdit на позицию за концом ругается в лог.
        const limit = Math.max(0, view.length)
        const out = []
        for (let i = 0; i < list.length; ++i) {
            const from = Math.max(0, Math.min(Math.min(list[i].start, list[i].end), limit))
            const to = Math.max(0, Math.min(Math.max(list[i].start, list[i].end), limit))
            if (from === to) {
                const caret = view.positionToRectangle(from)
                out.push({ x: caret.x, y: caret.y, w: 2, h: caret.height, caret: true })
                continue
            }
            // Выделение может идти на несколько строк: по прямоугольнику на
            // строку — иначе оно легло бы косой через весь файл.
            let pos = from
            for (let guard = 0; pos < to && guard < 500; ++guard) {
                const nextLine = positionAtLine(lineAt(pos) + 1)
                const segEnd = (nextLine > pos && nextLine <= to) ? nextLine - 1 : to
                const first = view.positionToRectangle(pos)
                const last = view.positionToRectangle(segEnd)
                out.push({
                             x: first.x,
                             y: first.y,
                             w: Math.max(1, last.x - first.x),
                             h: first.height,
                             caret: false
                         })
                pos = segEnd + 1
            }
        }
        return out
    }

    readonly property var multiCaretRects: buildCaretRects()

    // ── Парная скобка ──────────────────────────────────────────────────
    // Позиция парной скобки у каретки (-1 — пары нет): по ней Ctrl+M решает,
    // есть ли куда переходить. Считает C++ по тексту файла, без сервера.
    property int bracketMatch: -1

    // Подсветка пары под кареткой. Зовётся на каждое движение каретки и на
    // правку; C++ сравнивает пару со своей и не трогает формат, если она та же.
    function refreshBracketHighlight() {
        bracketMatch = root.highlightBracketPair(view.cursorPosition)
    }

    // Ctrl+M — каретка на парную скобку. false — пары у каретки нет.
    function jumpToBracket() {
        if (root.bracketMatch < 0)
            return false
        view.cursorPosition = root.bracketMatch
        return true
    }

    // ── Вхождения слова под кареткой (Ctrl+Shift+F7) ─────────────────
    // Фон кладёт C++ (тёплый, чтобы не спорить с синим фоном поиска и голубой
    // парой скобок), а QML помнит слово и число: по ним решается, что делает
    // повторное нажатие и когда подсветку надо снять.
    property string occurrenceWord: ""
    property int occurrenceHits: 0

    // Снять подсветку и забыть слово — одним местом: иначе половина состояния
    // осталась бы от прежнего слова.
    function clearOccurrences() {
        clearOccurrenceHighlight()
        occurrenceWord = ""
        occurrenceHits = 0
    }

    // Ctrl+Shift+F7 — подсветить все вхождения слова под кареткой, повторное
    // нажатие снимает (JetBrains). false — под кареткой не идентификатор:
    // тогда подсвечивать нечего и подсветка снимается.
    function toggleOccurrences() {
        if (occurrenceHits > 0) {
            root.clearOccurrences()
            return true
        }
        const caret = view.cursorPosition
        const word = identifierAt(caret)
        if (word.length === 0) {
            root.clearOccurrences()
            return false
        }
        occurrenceHits = highlightOccurrencesAt(caret)
        occurrenceWord = occurrenceHits > 0 ? word : ""
        return occurrenceHits > 0
    }

    // Пересчёт после правки: текст сдвинулся, а вхождения посчитаны по
    // прежнему — красить заново (слово то же, поэтому оно и передаётся).
    function refreshOccurrences() {
        if (occurrenceHits === 0)
            return
        occurrenceHits = highlightOccurrences(occurrenceWord)
        if (occurrenceHits < 0)
            root.clearOccurrences()
    }

    // Каретка ушла из слова — подсветка больше не про это место (как в JetBrains).
    function noteCaretForOccurrences() {
        if (occurrenceHits === 0)
            return
        if (identifierAt(view.cursorPosition) !== occurrenceWord)
            root.clearOccurrences()
    }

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

    // Ctrl+F12 и Ctrl+Alt+F12 — реализация и тип символа (VS Code, JetBrains):
    // вопрос тот же, что у определения, а место в ответе другое. У заглушки
    // контроллера в тестах таких вызовов может и не быть — тогда молчим.
    function requestImplementationAt(position) {
        if (controller && position >= 0
                && typeof controller.requestImplementation === "function")
            controller.requestImplementation(position)
    }

    function requestTypeDefinitionAt(position) {
        if (controller && position >= 0
                && typeof controller.requestTypeDefinition === "function")
            controller.requestTypeDefinition(position)
    }

    // Alt+F12 — определение в просмотре: тот же вопрос к серверу, но ответ
    // ложится в островок (EditorPane), а не открывает вкладку. false — спрашивать
    // некого: у заглушки контроллера в тестах такого вызова может и не быть.
    function peekDefinitionAt(position) {
        if (!controller || position < 0
                || typeof controller.requestPeekDefinition !== "function")
            return false
        controller.requestPeekDefinition(position)
        root.peekDefinitionRequested()
        return true
    }

    // ── Сворачивание по отступу ──────────────────────────────────────────
    // Само состояние живёт в документе (см. CodeEditorItem.h): спрятанная
    // строка остаётся в тексте с нулевой высотой, поэтому файл, undo и
    // языковой сервер видят его целиком. Здесь — только запрос и разворот
    // там, куда пришла каретка.
    function foldAtCaret() {
        return root.toggleFold(view.cursorPosition)
    }

    function foldAllRegions() {
        return root.foldAll()
    }

    function unfoldAllRegions() {
        return root.unfoldAll()
    }

    // Меню редактора: отмена/повтор и буфер обмена — через документ и через
    // сам TextEdit (как у Ctrl+C/Ctrl+V), плюс «Спросить об этом» — то, ради
    // чего меню и появилось.
    AppMenu {
        id: editMenu
        objectName: "editorContextMenu"

        AppMenuItem {
            objectName: "editorMenuUndo"
            text: qsTr("Отменить")
            enabled: root.isUndoAvailable()
            onTriggered: root.undo()
        }
        AppMenuItem {
            text: qsTr("Повторить")
            enabled: root.isRedoAvailable()
            onTriggered: root.redo()
        }
        AppMenuSeparator {}
        AppMenuItem {
            text: qsTr("Вырезать")
            enabled: root.hasSelection
            onTriggered: view.cut()
        }
        AppMenuItem {
            text: qsTr("Копировать")
            enabled: root.hasSelection
            onTriggered: view.copy()
        }
        AppMenuItem {
            text: qsTr("Вставить")
            enabled: view.canPaste
            onTriggered: view.paste()
        }
        AppMenuItem {
            text: qsTr("Удалить")
            enabled: root.hasSelection
            onTriggered: view.remove(view.selectionStart, view.selectionEnd)
        }
        AppMenuSeparator {}
        AppMenuItem {
            objectName: "editorMenuFold"
            // Один пункт на свернуть и развернуть: состояние уже в документе,
            // и по заголовку видно, что именно будет.
            text: root.canFoldAtLine(root.lineAt(view.cursorPosition))
                  ? qsTr("Свернуть / развернуть область") : qsTr("Свернуть область")
            enabled: root.canFoldAtLine(root.lineAt(view.cursorPosition))
            onTriggered: root.foldAtCaret()
        }
        AppMenuItem {
            objectName: "editorMenuUnfoldAll"
            text: qsTr("Развернуть все области")
            enabled: root.foldedLineCount > 0
            onTriggered: root.unfoldAllRegions()
        }
        AppMenuSeparator {}
        AppMenuItem {
            objectName: "editorMenuAsk"
            // Спрашивать о выделенном без выделения нельзя: «об этом» тогда
            // ничего не значит. О файле спрашивает чип контекста в композере.
            text: qsTr("Спросить об этом")
            enabled: root.hasSelection
            onTriggered: root.askRequested()
        }
        AppMenuItem {
            objectName: "editorMenuRewrite"
            // Переписать можно только то, что выделено: «это» без выделения
            // не имеет границ, а правка без границ — это переписанный файл.
            text: qsTr("Переписать выделенное…")
            enabled: root.hasSelection
            onTriggered: root.rewriteRequested()
        }
        AppMenuItem {
            text: qsTr("Выделить всё")
            enabled: view.length > 0
            onTriggered: view.selectAll()
        }
    }

    // ── Действия сервера у каретки (Ctrl+.) ──────────────────────────────
    // Список и заметку держит контроллер — тот же путь, что у панели
    // «Проблемы» (`requestCodeActions`): редактор только просит по позиции
    // каретки и показывает меню. Модель проблем здесь не участвует — сервер
    // предлагает правки и там, где диагностики нет (refactor, извлечение).
    // Свойства контроллера проверяются на существование: в тестах редактор
    // собирается с заглушкой, у которой их может и не быть (как у карты файла).
    readonly property var codeActions: controller && controller.codeActions !== undefined
                                       ? controller.codeActions : []
    readonly property string codeActionsNote: controller && controller.codeActionsNote !== undefined
                                              ? controller.codeActionsNote : ""
    property int codeActionIndex: 0

    function openCodeActions() {
        if (!controller)
            return
        codeActionIndex = 0
        actionsPopup.visible = true
        controller.requestCodeActionsAtCursor(view.cursorPosition)
    }

    function closeCodeActions() {
        actionsPopup.visible = false
    }

    // Шаг по списку по кругу: «вниз» с последнего ведёт на первый.
    function moveCodeAction(delta) {
        if (codeActions.length === 0)
            return
        codeActionIndex = (codeActionIndex + delta + codeActions.length) % codeActions.length
    }

    // Применяет правку сервера: контроллер сам пишет файл тем же путём, что
    // `edit_file` у агента, и перечитывает открытую вкладку.
    function acceptCodeAction() {
        if (codeActionIndex < 0 || codeActionIndex >= codeActions.length)
            return
        const action = codeActions[codeActionIndex]
        if (action.disabled)
            return
        controller.applyCodeAction(action.index)
        closeCodeActions()
    }

    // ── Подсказка параметров ─────────────────────────────────────────────
    // Ответ сервера: {signatures: [{label, documentation, parameters}],
    // activeSignature, activeParameter}. Пустой signatures — попапа нет.
    property var signatureHelp: ({})
    readonly property bool signatureOpen: signaturePopup.visible

    // Каретка внутри вызова? Идём назад от неё, считая закрытые скобки:
    // незакрытая «(» — вызов. Строки и комментарии не разбираем: это только
    // повод не спрашивать сервер на каждый символ, а не разбор языка.
    function insideCallAt(position) {
        const text = view.text
        let depth = 0
        const floor = Math.max(0, position - 4000)
        for (let i = Math.min(position, text.length) - 1; i >= floor; --i) {
            const ch = text.charAt(i)
            if (ch === ")")
                ++depth
            else if (ch === "(") {
                if (depth === 0)
                    return true
                --depth
            }
        }
        return false
    }

    function activeSignature() {
        const list = signatureHelp.signatures || []
        if (list.length === 0)
            return null
        const index = Math.max(0, Math.min(signatureHelp.activeSignature || 0, list.length - 1))
        return list[index]
    }

    // Активный параметр — отдельной строкой: в label подписи его не выделить
    // без разбора офсетов, а имя параметра и есть самое нужное.
    function signatureParameterText() {
        const sig = activeSignature()
        if (!sig)
            return ""
        const params = sig.parameters || []
        const index = signatureHelp.activeParameter || 0
        if (index < 0 || index >= params.length)
            return ""
        return "параметр " + (index + 1) + "/" + params.length + ": "
                + (params[index].label || "")
    }

    function closeSignatureHelp() {
        signatureTimer.stop()
        signaturePopup.visible = false
        signatureHelp = ({})
    }

    function requestSignatureHelpNow() {
        signatureTimer.stop()
        if (!controller)
            return
        const caret = view.cursorPosition
        if (!insideCallAt(caret)) {
            closeSignatureHelp()
            return
        }
        controller.requestSignatureHelp(caret)
    }

    // ( и , — единственные моменты, когда набор меняет активный параметр;
    // запрос с паузой, потому что сервер синхронизирует документ с задержкой.
    function textChangedForSignature() {
        const caret = view.cursorPosition
        const typed = caret > 0 ? view.text.charAt(caret - 1) : ""
        if (typed === "(" || typed === ",") {
            signatureTimer.restart()
            return
        }
        if (signatureOpen && !insideCallAt(caret))
            closeSignatureHelp()
    }

    // Ответ пришёл на место, где каретки уже нет, или каретка вышла из вызова —
    // попап не про это место.
    function takeSignatureHelp(position, help) {
        if (position !== view.cursorPosition || !insideCallAt(position)) {
            closeSignatureHelp()
            return
        }
        signatureHelp = help || ({})
        signaturePopup.visible = (signatureHelp.signatures || []).length > 0
    }

    // ── Подсказки в коде (inlayHint) ──────────────────────────────────────
    // Сервер присылает выведенные типы и имена параметров; рисуем их плашкой
    // сразу после позиции. Запрос — только для видимой части документа.
    property var inlayHints: []

    function requestInlayHintsNow() {
        inlayTimer.stop()
        if (!controller)
            return
        const top = view.positionAt(4, Math.max(0, fl.contentY))
        const bottom = view.positionAt(4, fl.contentY + fl.height)
        controller.requestInlayHints(top, bottom)
    }

    function takeInlayHints(hints) {
        inlayHints = hints || []
    }

    // ── Автодополнение ──────────────────────────────────────────────────
    // Варианты приходят от языкового сервера: по Ctrl+Space и сама собой после
    // набора буквы. Попап — отдельный Rectangle поверх текста: внутри Flickable
    // его не положить, там всё содержимое — TextEdit.
    property var completionItems: [] // всё, что ответил сервер (по sortText)
    property var completionShown: [] // то же после фильтра по префиксу
    property int completionAnchor: -1 // начало слова, от которого считаем префикс
    property int completionIndex: 0
    readonly property bool completionOpen: completionPopup.visible

    // Начало слова под кареткой (wordStartAt) считает документ в C++: прежний
    // вариант брал view.text — копию всего файла на каждый запрос вариантов.

    // Набранное после позиции запроса — это префикс, только если там нет
    // пробелов и переводов строки: иначе каретка уже в другом месте и варианты
    // относятся к чему-то ещё.
    function isPrefixText(text) {
        return !/\s/.test(text)
    }

    function completionPrefix() {
        if (completionAnchor < 0 || view.cursorPosition < completionAnchor)
            return ""
        return view.text.substring(completionAnchor, view.cursorPosition)
    }

    // Каретка всё ещё в том же слове, про которое спрашивали?
    function completionFits() {
        return completionAnchor >= 0 && view.cursorPosition >= completionAnchor
                && isPrefixText(view.text.substring(completionAnchor, view.cursorPosition))
    }

    function requestCompletionNow() {
        completionTimer.stop()
        if (!controller)
            return
        const caret = view.cursorPosition
        // Спрашиваем у сервера место каретки — он сам выделит слово, — а
        // фильтровать будем от его начала.
        completionAnchor = wordStartAt(caret)
        completionItems = []
        completionShown = []
        completionIndex = 0
        completionPopup.visible = false
        controller.requestCompletion(caret)
    }

    // Набор: пока попап открыт — фильтруем уже полученное (без новых запросов),
    // пока закрыт — заказываем варианты, когда набрано хотя бы две буквы или
    // поставлена точка (обращение к полю).
    function textChangedForCompletion() {
        if (completionOpen) {
            refilterCompletion()
            return
        }
        const caret = view.cursorPosition
        if (caret <= 0) {
            completionTimer.stop()
            return
        }
        const typed = view.text.charAt(caret - 1)
        const member = typed === "." || typed === ">"
        if (!member && !/[A-Za-z0-9_]/.test(typed)) {
            completionTimer.stop()
            return
        }
        if (!member && caret - wordStartAt(caret) < 2) {
            completionTimer.stop()
            return
        }
        completionTimer.restart()
    }

    function refilterCompletion() {
        if (!completionFits()) {
            closeCompletion()
            return
        }
        const needle = completionPrefix().toLowerCase()
        const shown = []
        const raw = completionItems
        for (let i = 0; i < raw.length && shown.length < 200; ++i) {
            const item = raw[i]
            const label = (item.label || "").toLowerCase()
            const key = (item.filterText ? item.filterText.toLowerCase() : label)
            if (needle.length === 0 || key.indexOf(needle) === 0 || label.indexOf(needle) >= 0)
                shown.push(item)
        }
        completionShown = shown
        if (completionIndex >= shown.length)
            completionIndex = 0
        completionPopup.visible = shown.length > 0
        completionList.positionViewAtIndex(completionIndex, ListView.Contain)
    }

    function takeCompletion(position, items) {
        // Ответ на прежнее место: каретка уже не там (или в строке появился
        // пробел) — попап открывать не над чем.
        if (position < 0 || view.cursorPosition < position)
            return
        if (!isPrefixText(view.text.substring(position, view.cursorPosition)))
            return
        if (completionAnchor < 0)
            completionAnchor = wordStartAt(position)
        completionItems = items || []
        completionIndex = 0
        refilterCompletion()
    }

    function moveCompletion(delta) {
        if (completionShown.length === 0)
            return
        let i = completionIndex + delta
        if (i < 0)
            i = 0
        if (i >= completionShown.length)
            i = completionShown.length - 1
        completionIndex = i
        completionList.positionViewAtIndex(i, ListView.Contain)
    }

    function closeCompletion() {
        completionTimer.stop()
        completionPopup.visible = false
        completionItems = []
        completionShown = []
        completionAnchor = -1
        completionIndex = 0
    }

    // Смещение в тексте по LSP-координатам: сервер считает строки и колонки
    // с нуля и в UTF-16 — ровно как индексы QString.
    function offsetAt(line, character) {
        const text = view.text
        let pos = 0
        for (let l = 0; l < line; ++l) {
            const nl = text.indexOf("\n", pos)
            if (nl < 0) {
                pos = text.length
                break
            }
            pos = nl + 1
        }
        return Math.min(pos + character, text.length)
    }

    function acceptCompletion() {
        if (completionShown.length === 0)
            return
        const index = Math.max(0, Math.min(completionIndex, completionShown.length - 1))
        applyCompletion(completionShown[index])
    }

    // Вставка варианта. Диапазон берём у сервера (textEdit), а если его нет —
    // заменяем набранное слово. Дополнительные правки (например, #include)
    // едут вместе с вариантом и попадают в тот же шаг undo.
    function applyCompletion(item) {
        const mainText = item.newText !== undefined && item.newText !== null
              ? item.newText : item.label
        let mainFrom = completionAnchor
        let mainTo = view.cursorPosition
        if (item.edit && item.edit.newText !== undefined) {
            mainFrom = offsetAt(item.edit.line, item.edit.character)
            mainTo = offsetAt(item.edit.endLine, item.edit.endCharacter)
        } else if (mainFrom < 0) {
            mainFrom = mainTo
        }
        const edits = [{ from: mainFrom, to: mainTo, text: mainText }]
        const extra = item.additionalEdits || []
        for (let i = 0; i < extra.length; ++i) {
            const e = extra[i]
            edits.push({
                           from: offsetAt(e.line, e.character),
                           to: offsetAt(e.endLine, e.endCharacter),
                           text: e.newText || ""
                       })
        }
        // С конца: правка в начале сдвинула бы смещения всех следующих.
        edits.sort((a, b) => b.from - a.from)
        beginUndoBlock()
        for (let i = 0; i < edits.length; ++i) {
            const e = edits[i]
            if (e.to > e.from)
                removeAt(e.from, e.to - e.from)
            if (e.text.length > 0)
                insertAt(e.from, e.text)
        }
        // Каретка — за вставленным текстом основного варианта.
        const caret = mainFrom + mainText.length
        endUndoBlock()
        setSelection(caret, caret)
        view.cursorPosition = caret
        closeCompletion()
        view.forceActiveFocus()
    }

    // Маркер слева различает варианты по виду: искать функцию среди переменных
    // глазами по detail — лишняя работа.
    function completionColor(kindName) {
        if (kindName === "function" || kindName === "method" || kindName === "constructor")
            return Theme.yellow
        if (kindName === "class" || kindName === "struct" || kindName === "interface"
                || kindName === "typeParameter" || kindName === "enum" || kindName === "module")
            return Theme.green
        if (kindName === "keyword" || kindName === "snippet" || kindName === "operator")
            return Theme.purple
        if (kindName === "constant" || kindName === "enumMember" || kindName === "value")
            return Theme.accent
        return Theme.textSecondary
    }

    // Замены идут через C++ блоком правок, чтобы Ctrl+Z снимал замену целиком.
    function replaceCurrent(replacement) {
        if (findCurrent < 0 || findCurrent >= findHits.length)
            return
        rememberReplace(replacement)
        const hit = findHits[findCurrent]
        setSelection(hit.start, hit.start + hit.length)
        deleteSelectedText()
        setSelection(hit.start, hit.start)
        insertPlainText(replacement)
        // Сдвиг длин меняет все последующие позиции — пересчитываем заново,
        // а не правим список вручную. Здесь без паузы: список нужен сразу.
        searchTimer.stop()
        searchChanged()
        if (findHits.length > 0) {
            findCurrent = Math.min(findCurrent, findHits.length - 1)
            jumpToCurrentHit()
        }
    }

    function replaceAll(replacement) {
        if (findHits.length === 0)
            return
        rememberReplace(replacement)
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
        searchTimer.stop()
        searchChanged()
    }

    // Подсветку кладёт C++ форматом символов (ExtraSelection у QTextDocument
    // нет): QML только присылает строку и просит пересчитать список вхождений.
    function searchChanged() {
        // Подсветка меняет форматы документа, а TextEdit отвечает на это
        // textChanged — без флага searchChanged вызывал бы сам себя.
        if (inSearch)
            return
        inSearch = true
        findHits = findNeedle.length > 0 ? searchAll(findNeedle) : []
        findCurrent = findHits.length > 0 ? Math.min(Math.max(findCurrent, 0), findHits.length - 1) : -1
        // Пустой запрос без подсветки — нечего снимать: вызов clearHighlights()
        // на каждый символ текста был бы лишним.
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

    // Enter/F3 не должны ждать паузы searchTimer: если пересчёт придержан,
    // считаем вхождения сейчас — иначе первое нажатие после набора уходило бы в
    // пустой список и выглядело как «ничего не найдено».
    function flushSearch() {
        if (!searchTimer.running)
            return
        searchTimer.stop()
        searchChanged()
    }

    function syncSelection() {
        // TextEdit с keepCursorVisible переносит каретку сам, но C++ о новых
        // границах не знает — синхронизируем зеркало явно.
        setSelection(view.selectionStart, view.selectionEnd)
    }

    // ── Поиск ──────────────────────────────────────────────────────────────

    function openFind() {
        findPanelOpened = true
        // История могла появиться позже запуска (контроллер приходит
        // свойством): перед подстановкой перечитываем пустой список.
        if (findHistory.length === 0)
            loadFindHistory()
        // Панель начинается с прошлого запроса: обычно ищут то же, что и в
        // прошлый раз, а пустое поле заставляет набирать заново.
        if (findNeedle.length === 0 && findHistory.length > 0) {
            findNeedle = findHistory[0]
            findCurrent = -1
            // Подсветка сразу: строку не набирали, ждать паузы набора
            // незачем.
            searchChanged()
        }
        // Строка замены — тот же прошлый раз: поле создаётся этим же тиком,
        // поэтому текст ставим после, когда оно уже есть.
        if (findReplaceHistory.length > 0) {
            const last = findReplaceHistory[0]
            Qt.callLater(() => {
                if (replaceField && replaceField.text.length === 0)
                    replaceField.text = last
            })
        }
        focusFindField()
    }

    function loadFindHistory() {
        findHistory = root.controller ? root.controller.findHistory() : []
        findReplaceHistory = root.controller ? root.controller.findReplaceHistory() : []
    }

    // Запомнить запрос: Enter и закрытие панели — это «искал», а набор по
    // буквам — нет, иначе история заполнялась бы префиксами одного слова.
    function rememberFind() {
        if (!root.controller || findNeedle.trim().length === 0)
            return
        root.controller.rememberFind(findNeedle)
        root.loadFindHistory()
        root.findHistoryIndex = -1
    }

    // Запомнить замену: Enter/кнопка — это «заменил», а набор в поле — нет.
    // Пустую не пишем — она и так стоит в поле по умолчанию.
    function rememberReplace(replacement) {
        if (!root.controller || replacement.length === 0)
            return
        root.controller.rememberReplace(replacement)
        root.loadFindHistory()
        root.findReplaceHistoryIndex = -1
    }

    // Тот же лист по истории замен. false — листать нечего, и клавиша идёт
    // дальше, в TextField.
    function cycleReplaceHistory(delta) {
        if (findReplaceHistory.length === 0)
            return false
        let next = findReplaceHistoryIndex < 0 ? (delta > 0 ? 0 : -1) : findReplaceHistoryIndex + delta
        if (next < 0 || next >= findReplaceHistory.length)
            return false
        findReplaceHistoryIndex = next
        if (replaceField)
            replaceField.text = findReplaceHistory[next]
        return true
    }

    // Up/Down в поле листают историю: Up — старее, Down — свежее. false —
    // листать нечего, тогда клавиша идёт дальше, в TextField.
    function cycleFindHistory(delta) {
        if (findHistory.length === 0)
            return false
        let next = findHistoryIndex < 0 ? (delta > 0 ? 0 : -1) : findHistoryIndex + delta
        if (next < 0 || next >= findHistory.length)
            return false
        findHistoryIndex = next
        findNeedle = findHistory[next]
        findCurrent = -1
        searchChanged()
        return true
    }

    function closeFind() {
        // Закрыл панель — значит искал: строку запоминаем до того, как её
        // обнулить.
        rememberFind()
        findHistoryIndex = -1
        findPanelOpened = false
        // Придержанный пересчёт не должен ожить уже после закрытия панели.
        searchTimer.stop()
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
        if (findNeedle.length > 0) {
            flushSearch()
            // Enter — это «искал»: строка в историю попадает и тогда, когда
            // вхождений не нашлось (искать снова тоже захочется).
            rememberFind()
        }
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
        if (findNeedle.length > 0) {
            flushSearch()
            rememberFind()
        }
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
    // ставит каретку. Начало строки считает документ (positionAtLine):
    // прежний вариант копировал весь текст редактора через view.text и искал
    // переводы строк в JS.
    function gotoLine(line, column) {
        if (line <= 0)
            return
        pendingLine = line
        // Столбец нужен «вернуть закрытую вкладку»: место каретки — это не только
        // строка. Ноль — только строка (панель поиска и проблемы).
        pendingColumn = column > 0 ? column : 0
        applyPendingLine()
    }

    // ── Переход к строке по номеру (Ctrl+G) ─────────────────
    // Сам переход делает gotoLine; здесь — только поле ввода и зажим номера
    // в файл, чтобы «99999» не оставляло каретку в пустоте за концом текста.
    function openGoto() {
        gotoPanelOpened = true
        // Старое число не тянем: печатать с нуля привычнее, чем стирать чужое.
        if (gotoField)
            gotoField.text = ""
        Qt.callLater(() => { if (gotoField) gotoField.forceActiveFocus() })
    }

    function closeGoto() {
        gotoPanelOpened = false
        view.forceActiveFocus()
    }

    function applyGoto(text) {
        const line = parseInt(text, 10)
        closeGoto()
        if (isNaN(line) || line <= 0)
            return
        // lineAt() считает строки с единицы, как и gotoLine().
        gotoLine(Math.min(line, Math.max(1, lineAt(view.length))))
    }

    function applyPendingLine() {
        if (pendingLine <= 0 || view.length === 0)
            return
        const line = pendingLine
        const column = pendingColumn
        pendingLine = -1
        pendingColumn = 0
        let pos = positionAtLine(line)
        if (column > 1) {
            // Столбец — с единицы, как и строка. За конец строки каретка не
            // уходит: файл мог укоротиться, пока вкладка была закрыта.
            const nextStart = positionAtLine(line + 1)
            const lineEnd = nextStart > 0 && lineAt(nextStart) === line + 1
                  ? nextStart - 1 : view.length
            pos = Math.min(pos + column - 1, lineEnd)
        }
        setSelection(pos, pos)
        view.cursorPosition = pos
        view.forceActiveFocus()
        view.followCursor()
    }

    // Место каретки уходит в документ вкладки: по нему «вернуть закрытую
    // вкладку» (Ctrl+Shift+U) ставит каретку туда, где она была, а не в начало.
    // Пишется на каждое движение — это два целых в C++, без копии текста.
    function rememberCaret() {
        if (root.document)
            root.document.noteCaret(cursorLine, cursorColumn)
    }

    // ── Редактирование ──────────────────────────────────────────────────
    // Шаг отступа идёт из настроек редактора: он же ширина таба (см. ниже).
    indentWidth: Theme.editorIndentWidth
    // Автозакрытие пар — оттуда же (editor.autoClosingBrackets): off,
    // beforeWhitespace или languageDefined (по умолчанию — как в VS Code).
    autoClosingBrackets: Theme.editorAutoClosingBrackets
    autoClosingDelete: Theme.editorAutoClosingDelete
    autoSurround: Theme.editorAutoSurround

    // ── Ghost-text: предсказание продолжения строки моделью ──────────────
    // Подсказка приходит от контроллера (GhostTextClient: свой поток сети,
    // своя пауза и отмена), а показывается здесь серым текстом у каретки.
    // Tab вставляет её одной записью undo, Esc снимает; набор и уход каретки
    // снимают тоже, а запрос обрывается.
    property string ghostSuggestion: ""
    property int ghostAnchor: -1
    // Не readonly: в приложении это настройка из Theme, а тест включает её
    // свойством — поднимать ради одной проверки окно настроек незачем.
    property bool ghostEnabled: Theme.editorGhostText
    readonly property var ghostClient: root.controller
                                       && root.controller.ghostText !== undefined
                                       ? root.controller.ghostText : null

    // Снять показ и оборвать запрос: подсказка относится к прежнему месту.
    function clearGhostText() {
        if (root.ghostSuggestion.length > 0)
            root.ghostSuggestion = ""
        root.ghostAnchor = -1
        if (root.controller && typeof root.controller.cancelGhostText === "function")
            root.controller.cancelGhostText()
    }

    // Просьба подсказать продолжение. Паузу набора держит клиент: сюда он
    // приходит на каждое движение, а запрос уходит один — когда набор стих.
    function requestGhostText() {
        if (!root.ghostEnabled || !view.activeFocus || view.length === 0
                || view.selectionStart !== view.selectionEnd) {
            root.clearGhostText()
            return
        }
        if (!root.controller || typeof root.controller.requestGhostText !== "function")
            return
        const position = view.cursorPosition
        root.ghostAnchor = position
        root.controller.requestGhostText(position)
    }

    // Tab по подсказке: вставка через документ, одной записью undo — как у
    // обычного ввода. false — подсказки нет, клавиша идёт дальше.
    function acceptGhostText() {
        if (root.ghostSuggestion.length === 0)
            return false
        const text = root.ghostSuggestion
        root.clearGhostText()
        root.syncSelection()
        root.insertPlainText(text)
        return true
    }

    // Настройку выключили в окне — подсказка и запрос гаснут сразу.
    onGhostEnabledChanged: if (!root.ghostEnabled) root.clearGhostText()

    // Табуляция: при выделении — по строкам, без выделения — шаг отступа.
    // Шаг отступа — строкой из свойства indentWidth (C++): одна ширина на
    // Enter, на сдвиг выделения и на рисование таба (tabStopDistance).
    // Раньше «4» стояло здесь четырьмя копиями, а таб в файле рисовался
    // шириной Qt по умолчанию, то есть не по отступу проекта.
    readonly property string indentStep: " ".repeat(indentWidth)

    function indentSelection(outdent) {
        syncSelection()
        const from = Math.min(view.selectionStart, view.selectionEnd)
        const to = Math.max(view.selectionStart, view.selectionEnd)
        if (!outdent && from === to) {
            insertPlainText(indentStep)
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
            insertAt(starts[i], indentStep)
    }

    function outdentLines(from, to) {
        const starts = lineStartsIn(from, to)
        for (let i = starts.length - 1; i >= 0; --i) {
            const start = starts[i]
            let strip = 0
            while (strip < indentWidth && view.text.charAt(start + strip) === " ")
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
        // символами: это "надевание" пустого блока {\n \n}.
        const lineStart = view.text.lastIndexOf("\n", pos - 1) + 1
        const base = view.text.substring(lineStart, pos).match(/^[ \t]*/)[0]
        const nl = view.text.charAt(pos)
        if (nl !== "\n")
            return false
        const closing = view.text.substring(pos + 1).match(/^[ \t]*/)[0]
        const inner = base + indentStep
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

    // Каретки изменились в C++ (добавили, убрали, подвинули правкой).
    onCaretsChanged: root.takeCarets()

    // TextEdit создаётся раньше, чем приходит document из панели: в
    // onCompleted привязка ещё null. Перепривязываемся на изменение document.
    onDocumentChanged: {
        // Место каретки этой вкладки — до сброса ниже: сброс пишет (1,1)
        // обратно в документ через rememberCaret, и вспомнить стало бы нечего.
        // Ноль — место неизвестно (файл только что открыли).
        const rememberedLine = root.document ? root.document.caretLine : 0
        const rememberedColumn = root.document ? root.document.caretColumn : 0
        // Каретки прежнего файла к новому отношения не имеют (C++ их тоже
        // выбросил, но списка для отрисовки это не касается).
        multiCarets = []
        // Каретку ставим в начало до подмены документа: TextEdit один на все
        // вкладки, и позиция от прошлого файла к новому отношения не имеет.
        // Настоящую позицию задаёт applyPendingLine ниже, когда текст на месте.
        view.cursorPosition = 0
        attachTextDocument(view.textDocument)
        setEditorFont(view.font)
        root.clearGhostText()
        findHits = []
        findCurrent = -1
        // Вхождения прежнего файла к новому отношения не имеют (C++ свои
        // диапазоны тоже выбросил — см. setDocument).
        occurrenceWord = ""
        occurrenceHits = 0
        // Файл из панели поиска уже ждёт строку: текст появился только сейчас.
        applyPendingLine()
        // Своего «жду номер строки» нет — возвращаем каретку туда, где она была в
        // этой вкладке (документ помнит её на каждое движение). Так вкладка
        // возвращается на место и при переключении вкладок, и после
        // восстановления сессии.
        if (pendingLine <= 0 && rememberedLine > 0)
            gotoLine(rememberedLine, rememberedColumn)
        // Подсветка правки агента — на тот документ, который открыт сейчас:
        // у обзора своя вкладка, и на чужой она не ложится.
        root.syncReviewMarks()
    }

    // Текущая позиция каретки — строкой и столбцом (1-based), как в статусбаре IDE.
    // Считает документ в C++, а не QML: прежняя версия брала view.text (копия
    // всего файла на каждое чтение) и бежала по нему циклом в JS — на файле
    // в несколько тысяч строк это была заметная работа на каждое движение каретки.
    readonly property int cursorLine: lineAt(view.cursorPosition)
    readonly property int cursorColumn: columnAt(view.cursorPosition)

    // ── Карта файла: закреплённая строка ────────────────────────────
    // Первая видимая строка (с единицы) — по прокрутке, а не по каретке: по ней
    // карта и решает, шапка какого объявления уехала вверх.
    readonly property int topLine: fl.contentY <= 0
                                   ? 1
                                   : root.lineAt(view.positionAt(0, fl.contentY + 1))

    // Карта из контроллера. Есть она не у всех: в тестах редактор собирается
    // с заглушкой контроллера, у которой своих свойств может и не быть.
    function symbolMap() {
        if (!root.controller || root.controller.fileSymbols === undefined)
            return null
        return root.controller.fileSymbols
    }

    // Цепочка объявлений над первой видимой строкой. Показывается, только когда
    // шапка самого внутреннего из них уже уехала вверх: иначе строка повторяла
    // бы текст, который и так на экране. Модель — как editor.stickyScroll.
    // defaultModel в VS Code: сперва карта объявлений (outline), а если её нет
    // (файл без символов, смоук без контроллера) — откат на отступы (та же
    // вложенность, по которой у нас работает сворачивание).
    readonly property var stickyCrumbs: {
        const map = root.symbolMap()
        if (map && root.document && map.mapRevision >= 0
                && map.path === root.document.filePath) {
            const chain = map.crumbs(root.topLine)
            if (chain.length > 0 && chain[chain.length - 1].line < root.topLine)
                return chain
        }
        // Откат: отступы. Цепочка длиннее одной строки — иначе незачем:
        // одинаковый текст в строке и на верху экрана ничего не добавляет.
        const byIndent = root.indentChainAt(root.topLine)
        return byIndent.length >= 2 ? byIndent : []
    }

    // Клик по закреплённой строке — к объявлению, которое она называет.
    function gotoSticky() {
        const chain = root.stickyCrumbs
        if (chain.length === 0)
            return
        root.gotoLine(chain[chain.length - 1].line)
    }

    // Закреплённая строка занимает место сверху (как sticky scroll в VS Code):
    // текст начинается ниже неё, а не уходит под неё. Высота 0, когда
    // показывать нечего.
    Rectangle {
        id: stickyBar
        objectName: "editorStickyLine"
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: visible ? stickyLabel.implicitHeight + 6 : 0
        visible: root.stickyCrumbs.length > 0
        color: Theme.islandBg
        z: 1

        Text {
            id: stickyLabel
            anchors.left: parent.left
            anchors.leftMargin: 8
            anchors.right: parent.right
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            text: {
                const chain = root.stickyCrumbs
                const names = []
                for (let i = 0; i < chain.length; ++i)
                    names.push(chain[i].name)
                return names.join(" › ")
            }
            color: Theme.textSecondary
            font.family: Theme.monoFont
            font.pixelSize: Theme.editorFontSize - 1
            elide: Text.ElideRight
        }

        Rectangle {
            anchors.bottom: parent.bottom
            width: parent.width
            height: 1
            color: Theme.border
        }

        TapHandler {
            onTapped: root.gotoSticky()
        }
    }

    Flickable {
        id: fl
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        // Закреплённая строка отнимает место у прокрутки, а не висит над
        // текстом: иначе строка под ней пропадала бы из виду.
        anchors.top: stickyBar.bottom
        // Весь скролл — только здесь; клипает текст тоже Flickable.
        clip: true
        // +scrollMargin: запас справа и снизу, иначе каретка липнет к рамке
        // (в конце самой длинной строки прокрутка упирается в contentWidth).
        contentWidth: Math.max(view.contentWidth + root.scrollMargin, width)
        contentHeight: Math.max(view.contentHeight + root.scrollMargin, height)
        // Подсказки в коде живут только в видимой части: после прокрутки
        // диапазон у сервера другой.
        onContentYChanged: {
            inlayTimer.restart()
            indentGuides.requestPaint()
        }
        onContentXChanged: indentGuides.requestPaint()
        onWidthChanged: indentGuides.requestPaint()
        onHeightChanged: {
            inlayTimer.restart()
            indentGuides.requestPaint()
        }
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.AutoFlickDirection
        ScrollBar.vertical: AppScrollBar { }
        ScrollBar.horizontal: AppScrollBar { }

        // Слой под текстом: направляющие отступов и фон участков правки
        // агента. Строки рисует Qt внутри TextEdit, своего холста у него нет, а
        // фон QTextBlockFormat QQuickTextEdit не рисует вовсе (проверено кадром),
        // поэтому и то и другое льёт этот холст. Он живёт в координатах
        // содержимого, но прибит к экрану (x/y = contentX/contentY) — значит
        // нарисованное сдвинуто на прокрутку, и рисует только видимые строки:
        // проход по всему файлу — это просадка на прокрутке большого файла.
        // Строку-голову ищет редактор (indentStepsAt), а высоту каждой строки
        // знает TextEdit, поэтому направляющая кончается там, где кончается
        // сама строка (у свёрнутой она нулевая — ни фона, ни направляющей).
        Canvas {
            id: indentGuides
            objectName: "editorIndentGuides"
            x: fl.contentX
            y: fl.contentY
            width: fl.width
            height: fl.height
            onPaint: {
                const ctx = getContext("2d")
                ctx.reset()
                if (view.length === 0 || width <= 0 || height <= 0)
                    return
                // Строка на верхнем краю экрана: у Flickable это его contentY.
                const top = Math.max(0, fl.contentY)
                const bottom = top + height
                const shiftX = fl.contentX
                const shiftY = fl.contentY
                const first = Math.max(1, root.lineAt(view.positionAt(2, top + 1)))
                const step = root.indentPixels
                // Участки правки агента: [{firstLine, lastLine, removed}].
                const marks = root.diffMarks
                ctx.strokeStyle = Theme.indentGuide
                ctx.lineWidth = 1
                for (let line = first; line <= root.lineCount; ++line) {
                    const rect = view.positionToRectangle(root.positionAtLine(line))
                    if (rect.y > bottom)
                        break
                    // Нулевая высота — спрятанная строка: ни фона, ни направляющей.
                    if (rect.height <= 0)
                        continue
                    // Фон участка — на всю видимую ширину строки, как фон блока
                    // в чужих редакторах: цвет тот же, что у полос файла в
                    // дереве, только погашенный (Theme.reviewAdded/reviewRemoved).
                    for (let m = 0; m < marks.length; ++m) {
                        if (line < marks[m].firstLine || line > marks[m].lastLine)
                            continue
                        ctx.fillStyle = marks[m].removed ? Theme.reviewRemoved
                                                         : Theme.reviewAdded
                        ctx.fillRect(0, rect.y - shiftY, width, rect.height)
                        break
                    }
                    const steps = root.indentStepsAt(line)
                    for (let level = 0; level < steps; ++level) {
                        // +0.5 — чтобы линия в один пиксель легла на пиксель, а
                        // не размазалась на два.
                        const x = Math.round(rect.x + level * step - shiftX) + 0.5
                        ctx.beginPath()
                        ctx.moveTo(x, rect.y - shiftY)
                        ctx.lineTo(x, rect.y - shiftY + rect.height)
                        ctx.stroke()
                    }
                }
            }
        }

        // Перерисовка слоя на то, что меняет раскладку или метки: правка текста
        // (lineCount и contentHeight идут от CodeDocument), сворачивание,
        // смена шага отступа и шрифта, участки правки агента.
        Connections {
            target: root
            function onLineCountChanged() { indentGuides.requestPaint() }
            function onContentHeightChanged() { indentGuides.requestPaint() }
            function onIndentChanged() { indentGuides.requestPaint() }
            function onFoldsChanged() { indentGuides.requestPaint() }
            function onDiffMarksChanged() { indentGuides.requestPaint() }
        }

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
            // Размер и перенос — из настроек редактора (editor.ini); остальное
            // окно живёт на Theme.fontSize и от этого не меняется.
            font.pixelSize: Theme.editorFontSize
            // Ширина таба — в шагах отступа (indentPixels считает C++ по шрифту
            // редактора), а не по умолчанию Qt: иначе строка, отступленная
            // табами (чужой файл), встаёт не по той колонке, что в .clang-format
            // и в счётчике колонки статусбара.
            tabStopDistance: root.indentPixels
            wrapMode: Theme.editorWrapLines ? TextEdit.Wrap : TextEdit.NoWrap
            persistentSelection: true
            focus: true

            // Ctrl+колесо — зум шрифта (как в чужих IDE). Обычное колесо остаётся
            // прокрутке: обработчик берёт событие только с Ctrl, а объявлен он
            // на самом тексте — значит достанется раньше, чем Flickable.
            WheelHandler {
                acceptedModifiers: Qt.ControlModifier
                onWheel: (event) => {
                    if (event.angleDelta.y === 0)
                        return
                    if (root.controller)
                        root.controller.zoomEditorFont(event.angleDelta.y > 0 ? 1 : -1)
                }
            }

            // Flickable не следит за кареткой: без этого курсор уезжает за край
            // и набираемый текст не виден.
            onCursorRectangleChanged: view.followCursor()
            onActiveFocusChanged: {
                if (activeFocus) {
                    view.followCursor()
                    root.requestGhostText()
                } else {
                    root.closeCompletion()
                    // Окно ушло — серая подсказка не должна висеть в файле.
                    root.clearGhostText()
                    // Фокус ушёл с редактора: при editor.autosaveMode =
                    // onFocusChange именно здесь пишутся изменённые вкладки.
                    // Решает C++ — при другом режиме вызов ничего не делает.
                    if (root.controller)
                        root.controller.autosaveEvent("focusChange")
                }
            }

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

            // Alt+клик — ещё одна каретка (VS Code). Модификатор берём у
            // наведения, как у Ctrl+клика выше: у самого нажатия в TapHandler
            // его может не быть. Каретку добавляем не туда, куда щёлкнули, —
            // туда её уже увёл сам TextEdit, — а туда, где она была.
            TapHandler {
                acceptedButtons: Qt.LeftButton
                enabled: (hover.point.modifiers & Qt.AltModifier) !== 0
                onSingleTapped: root.addCursorAtPreviousCaret()
            }

            // Правый клик — меню редактора. Штатного меню у TextEdit нет (оно
            // есть только у полей QtQuick.Controls), поэтому набор действий
            // свой, в стиле окна — как AppTextContextMenu у полей.
            TapHandler {
                acceptedButtons: Qt.RightButton
                onSingleTapped: (eventPoint) => {
                    view.forceActiveFocus();
                    // Точка щелчка — в координатах вида, а меню — ребёнок
                    // корня редактора: переводим, чтобы меню встало у мыши.
                    const at = view.mapToItem(root, eventPoint.position.x,
                                              eventPoint.position.y);
                    root.openContextMenu(at.x, at.y);
                }
            }

            // Tab по умолчанию уводит фокус на следующий элемент: редактор
            // терял клавиатуру. Enter сохраняет отступ текущей строки.
            Keys.onPressed: (event) => {
                // Меню действий сервера ловит клавиши первым: пока оно открыто,
                // стрелки и Enter принадлежат ему, а не тексту.
                if (actionsPopup.visible) {
                    if (event.key === Qt.Key_Down) {
                        root.moveCodeAction(1)
                        event.accepted = true
                        return
                    }
                    if (event.key === Qt.Key_Up) {
                        root.moveCodeAction(-1)
                        event.accepted = true
                        return
                    }
                    if (event.key === Qt.Key_Escape) {
                        root.closeCodeActions()
                        event.accepted = true
                        return
                    }
                    if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                        root.acceptCodeAction()
                        event.accepted = true
                        return
                    }
                }
                // Ctrl+. — действия сервера у каретки (VS Code, JetBrains).
                if (event.key === Qt.Key_Period && (event.modifiers & Qt.ControlModifier)) {
                    root.openCodeActions()
                    event.accepted = true
                    return
                }
                // Пока попап открыт, стрелки, Enter и Esc принадлежат ему:
                // иначе Enter вставлял бы перевод строки вместо варианта.
                if (root.completionOpen) {
                    if (event.key === Qt.Key_Down) {
                        root.moveCompletion(1)
                        event.accepted = true
                        return
                    }
                    if (event.key === Qt.Key_Up) {
                        root.moveCompletion(-1)
                        event.accepted = true
                        return
                    }
                    if (event.key === Qt.Key_PageDown) {
                        root.moveCompletion(8)
                        event.accepted = true
                        return
                    }
                    if (event.key === Qt.Key_PageUp) {
                        root.moveCompletion(-8)
                        event.accepted = true
                        return
                    }
                    if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                            || event.key === Qt.Key_Tab) {
                        root.acceptCompletion()
                        event.accepted = true
                        return
                    }
                    if (event.key === Qt.Key_Escape) {
                        root.closeCompletion()
                        event.accepted = true
                        return
                    }
                    // Остальные клавиши идут дальше: буквы сужают список
                    // фильтром, Backspace может его и закрыть.
                }
                // Ghost-text: Tab принимает подсказку, Esc снимает. Стоит
                // после попапа дополнения: пока открыт список сервера,
                // Tab принадлежит ему.
                if (root.ghostSuggestion.length > 0) {
                    if (event.key === Qt.Key_Tab
                            && (event.modifiers & (Qt.ShiftModifier | Qt.ControlModifier)) === 0) {
                        root.acceptGhostText()
                        event.accepted = true
                        return
                    }
                    if (event.key === Qt.Key_Escape) {
                        root.clearGhostText()
                        event.accepted = true
                        return
                    }
                }
                // Ctrl+D — следующее вхождение слова под кареткой: первое
                // нажатие слово выделяет, следующие добавляют каретки (VS Code,
                // Helix).
                if (event.key === Qt.Key_D && (event.modifiers & Qt.ControlModifier)
                        && (event.modifiers & Qt.AltModifier) === 0) {
                    root.selectNextOccurrence()
                    event.accepted = true
                    return
                }
                // Ctrl+Alt+↑/↓ — каретка столбиком выше/ниже.
                if ((event.key === Qt.Key_Up || event.key === Qt.Key_Down)
                        && (event.modifiers & Qt.ControlModifier)
                        && (event.modifiers & Qt.AltModifier)) {
                    root.addCursorAtLineOffset(event.key === Qt.Key_Up ? -1 : 1)
                    event.accepted = true
                    return
                }
                // Esc — свернуть лишние каретки до одной.
                if (event.key === Qt.Key_Escape && root.extraCursorCount > 0) {
                    root.dropExtraCursors()
                    event.accepted = true
                    return
                }
                // Esc — снять подсветку вхождений слова (после кареток: пока
                // их несколько, первое нажатие сворачивает именно их).
                if (event.key === Qt.Key_Escape && root.occurrenceHits > 0) {
                    root.clearOccurrences()
                    event.accepted = true
                    return
                }
                // Ctrl+Shift+F7 — подсветить вхождения слова под кареткой
                // (JetBrains); повторное нажатие снимает.
                if (event.key === Qt.Key_F7 && (event.modifiers & Qt.ControlModifier)
                        && (event.modifiers & Qt.ShiftModifier)) {
                    root.toggleOccurrences()
                    event.accepted = true
                    return
                }
                // F7 / Shift+F7 — следующий/предыдущий участок правки агента
                // (Ctrl+Shift+F7 выше занят вхождениями слова).
                if (event.key === Qt.Key_F7 && (event.modifiers & Qt.ControlModifier) === 0
                        && root.review && root.review.active) {
                    root.reviewStep((event.modifiers & Qt.ShiftModifier) ? -1 : 1)
                    event.accepted = true
                    return
                }
                // Backspace между набранной парой убирает обе скобки
                // (editor.autoClosingDelete). Стоит до мультикурсорного
                // удаления: оно же сработает и само, если каретка не в паре.
                if (event.key === Qt.Key_Backspace && root.deletePairBackwardAtCarets()) {
                    event.accepted = true
                    return
                }
                // Backspace/Delete при нескольких каретках — удаление в каждой.
                // false — каретка одна, и дальше работает нативный TextEdit.
                if (event.key === Qt.Key_Backspace && root.deleteBackwardAtCarets()) {
                    event.accepted = true
                    return
                }
                if (event.key === Qt.Key_Delete && root.deleteForwardAtCarets()) {
                    event.accepted = true
                    return
                }
                // Ctrl+Space — спросить варианты вручную.
                if (event.key === Qt.Key_Space && (event.modifiers & Qt.ControlModifier)) {
                    root.requestCompletionNow()
                    event.accepted = true
                    return
                }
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
                // Ctrl+M — к парной скобке (VS Code, JetBrains). Пара считается
                // по тексту, поэтому работает и без языкового сервера.
                if (event.key === Qt.Key_M && (event.modifiers & Qt.ControlModifier)) {
                    root.jumpToBracket()
                    event.accepted = true
                    return
                }
                // Ctrl+Alt+F12 — куда ведёт тип символа, Ctrl+F12 — его
                // реализация (VS Code). Стоят выше Shift+F12 и обычного F12:
                // те ветки забрали бы сочетание себе.
                if (event.key === Qt.Key_F12 && (event.modifiers & Qt.ControlModifier)
                        && (event.modifiers & Qt.AltModifier)) {
                    root.requestTypeDefinitionAt(view.cursorPosition)
                    event.accepted = true
                    return
                }
                if (event.key === Qt.Key_F12 && (event.modifiers & Qt.ControlModifier)) {
                    root.requestImplementationAt(view.cursorPosition)
                    event.accepted = true
                    return
                }
                // Shift+F12 — список ссылок (VS Code): панель ниже, строки —
                // те же, что у поиска по проекту.
                if (event.key === Qt.Key_F12 && (event.modifiers & Qt.ShiftModifier)) {
                    root.requestReferences()
                    event.accepted = true
                    return
                }
                // Alt+F12 — определение в просмотре: не переход, а островок с
                // текстом объявления (VS Code, JetBrains). Стоит выше обычного
                // F12: иначе та ветка забрала бы сочетание себе.
                if (event.key === Qt.Key_F12 && (event.modifiers & Qt.AltModifier)) {
                    root.peekDefinitionAt(view.cursorPosition)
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
                // Ctrl+G — переход к строке по номеру.
                if (event.key === Qt.Key_G && (event.modifiers & Qt.ControlModifier)) {
                    root.openGoto()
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
                    // наружу. Логика в C++ (insertNewline), здесь только вызов;
                    // каретка и выделение TextEdit — зеркало для C++.
                    root.syncSelection()
                    // Несколько кареток — Enter в каждой (одной записью undo).
                    if (!root.insertNewlineAtCarets())
                        root.insertNewline()
                    event.accepted = true
                }
                // Скобки и кавычки с парой: «(» ставит «()» и каретку внутрь,
                // «)» при уже стоящей «)» просто переступает её. Считает C++
                // (insertTyped): там же и мультикурсор, и одна запись undo.
                // false — пара не нужна, клавиша идёт нативным путём ниже.
                if (event.text.length > 0 && event.text.charCodeAt(0) >= 32
                        && (event.modifiers
                            & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)) === 0
                        && root.insertTyped(event.text)) {
                    event.accepted = true
                    return
                }
                // Обычный ввод при нескольких каретках: символ вставляется в
                // каждую. Нативный путь знает только каретку TextEdit, поэтому
                // такой ввод перехватываем и событие забираем.
                if (event.text.length > 0 && event.text.charCodeAt(0) >= 32
                        && (event.modifiers
                            & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)) === 0
                        && root.insertTextAtCarets(event.text)) {
                    event.accepted = true
                    return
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

            // Показ «3 из 17» и подсветка вхождений — в CodeEditorView.search*.
            // Здесь только перевод курсора к началу найденного и обновление
            // счётчика: саму подсветку кладёт C++ форматом символов.
            onTextChanged: {
                // Подсказка наведения относится к прежнему тексту — после
                // правки её место уже не то.
                root.hoverText = ""
                // Подсказки в коде тоже посчитаны по прежнему тексту.
                root.inlayHints = []
                inlayTimer.restart()
                // Вхождения пересчитываются с паузой: проход по всему файлу
                // на каждый символ — лишняя работа (см. searchTimer).
                if (root.findNeedle.length > 0 || root.highlightsActive)
                    searchTimer.restart()
                root.textChangedForCompletion()
                root.textChangedForSignature()
                // Ghost-text про прежний текст: снимаем и просим новую —
                // пауза набора у клиента, так что на букву запрос не уходит.
                root.clearGhostText()
                root.requestGhostText()
                // Скобки могли сдвинуться или появиться — пара пересчитывается.
                // Отложенно: покраска пары — это mergeCharFormat и
                // markBlocksDirty, а они дают contentsChanged сразу, здесь же,
                // внутри его обработчика. Синхронный вызов уходил в рекурсию до
                // переполнения стека (видно на вставке пары из кода).
                Qt.callLater(root.refreshBracketHighlight)
                // Вхождения слова тоже сдвинулись; пересчёт — с паузой, как у
                // поиска: проход по файлу на каждый символ набора не нужен.
                if (root.occurrenceHits > 0)
                    occurrenceTimer.restart()
            }

            // C++ не видит выделение QML-объекта — держим зеркало актуальным.
            onCursorPositionChanged: {
                // Каретка попала в свёрнутое (переход к строке, поиск по
                // файлу, отмена правки водят её сами) — область
                // разворачивается: править невидимый текст нельзя.
                root.unfoldAt(view.cursorPosition)
                root.syncSelection()
                // Пара скобок под кареткой — фоном на двух символах.
                root.refreshBracketHighlight()
                // Каретка вышла из слова, про которое спрашивали, — подсветка
                // вхождений больше не про это место.
                root.noteCaretForOccurrences()
                // Место каретки — в документ вкладки: без него «вернуть
                // закрытую вкладку» открыло бы файл с первой строки.
                root.rememberCaret()
                // Ghost-text привязан к месту: каретка ушла — подсказка снята,
                // а новая просится с той же паузой.
                if (root.ghostAnchor >= 0 && view.cursorPosition !== root.ghostAnchor)
                    root.clearGhostText()
                root.requestGhostText()
                // Каретка ушла из слова, про которое спрашивали, — попап
                // больше не про это место.
                if (root.completionOpen && !root.completionFits())
                    root.closeCompletion()
                // Вышли из вызова — подсказка параметров больше не нужна.
                if (root.signatureOpen && !root.insideCallAt(view.cursorPosition))
                    root.closeSignatureHelp()
            }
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

        // Дополнительные каретки и их выделения. Стоят в координатах текста и
        // поверх него: нативный TextEdit рисует только свою каретку.
        Repeater {
            objectName: "editorCaretRects"
            model: root.multiCaretRects

            delegate: Rectangle {
                required property var modelData

                x: modelData.x
                y: modelData.y
                width: modelData.w
                height: modelData.h
                // Каретка — цветом текста, выделение — полупрозрачным акцентом
                // (иначе оно спорило бы с подсветкой вхождений и пары скобок).
                color: modelData.caret ? Theme.text
                                       : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b,
                                                 0.35)
                z: 2
            }
        }
    }

    // Обзор правки агента (EditReviewModel у контроллера): участки сменились
    // или выбрали другой — красим строки и ведём каретку. Функции onChanged и
    // onCurrentChanged — по именам сигналов changed/currentChanged.
    Connections {
        target: root.review
        ignoreUnknownSignals: true

        function onChanged() {
            root.syncReviewMarks()
            // Обзор только что открылся (или сменил участки) — каретка к
            // первому изменённому месту, а не к началу файла.
            root.jumpToReviewHunk()
        }

        function onCurrentChanged() {
            root.jumpToReviewHunk()
        }
    }

    // Ghost-text: ответ модели приходит сигналом changed у клиента. Показываем
    // только ответ на текущее место каретки: прежний (каретка уже ушла) —
    // подсказка про другой текст.
    Connections {
        target: root.ghostClient
        ignoreUnknownSignals: true

        function onChanged() {
            if (!root.ghostClient)
                return
            const text = root.ghostClient.suggestion
            const anchor = root.ghostClient.anchor
            if (text.length === 0 || !root.ghostEnabled
                    || anchor !== view.cursorPosition
                    || view.selectionStart !== view.selectionEnd) {
                root.ghostSuggestion = ""
                if (text.length === 0)
                    root.ghostAnchor = -1
                return
            }
            root.ghostAnchor = anchor
            root.ghostSuggestion = text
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

        // Ответ про автодополнение: position — место каретки на момент запроса.
        function onCompletionReady(position, items) {
            root.takeCompletion(position, items)
        }

        // Ответ по параметрам вызова: попап открывается, только если каретка
        // всё ещё в том же вызове.
        function onSignatureHelpReady(position, help) {
            root.takeSignatureHelp(position, help)
        }

        function onInlayHintsReady(hints) {
            root.takeInlayHints(hints)
        }
    }

    Timer {
        id: hoverTimer
        interval: 450
        onTriggered: root.requestHoverNow()
    }

    // Пересчёт подсветки вхождений после правки — с паузой набора.
    Timer {
        id: occurrenceTimer
        interval: 250
        onTriggered: root.refreshOccurrences()
    }

    // Пауза перед запросом автодополнения на набор: сервер синхронизирует
    // документ с задержкой 120 мс, и запрос раньше неё пришёл бы по старому
    // тексту.
    Timer {
        id: completionTimer
        interval: 220
        onTriggered: root.requestCompletionNow()
    }

    // Пауза перед запросом подсказки параметров: та же причина, что у
    // автодополнения, — сервер получает правку с задержкой.
    Timer {
        id: signatureTimer
        interval: 220
        onTriggered: root.requestSignatureHelpNow()
    }

    // Подсказки в коде: спрашиваются после правки и прокрутки, с бо́льшей
    // паузой — они не так срочны, как попап автодополнения.
    Timer {
        id: inlayTimer
        interval: 350
        onTriggered: root.requestInlayHintsNow()
    }

    // Пауза перед пересчётом вхождений поиска: searchChanged() зовётся и на
    // каждый символ набора в поле, и на каждую правку документа, а стоит он
    // прохода по файлу и подсветки (до 2000 мест). Панель поиска по проекту
    // держит ту же паузу.
    Timer {
        id: searchTimer
        interval: 160
        onTriggered: root.searchChanged()
    }

    // Начальный запрос: файл мог быть открыт уже после того, как сервер
    // поднялся, и без этого подсказки появились бы только после правки.
    Component.onCompleted: {
        inlayTimer.restart()
        root.loadFindHistory()
    }

    // ── Плашка обзора правки агента (F7) ─────────────────────────────────
    // Изменённые строки подсвечены фоном в самом документе; здесь — кто это,
    // «было/стало», переход по участкам и приёмка по кускам. Старый текст
    // показывает плашка, а не сам документ: подмена текста сбила бы каретку,
    // undo и языковой сервер.
    Rectangle {
        id: reviewBar
        objectName: "editReviewBar"
        readonly property var model: root.review
        readonly property var hunk: model !== null && model.current !== undefined
                                    ? model.current : ({})
        readonly property bool open: model !== null && model.active
                                     && root.document !== null
                                     && model.document === root.document
        readonly property string shownText: {
            if (!open || hunk.oldText === undefined)
                return ""
            const text = model.showBefore ? hunk.oldText : hunk.newText
            if (text.length > 0)
                return text
            return model.showBefore ? qsTr("(до правки этих строк не было)")
                                    : qsTr("(правка убрала эти строки)")
        }
        visible: open
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: 8
        anchors.rightMargin: 8
        anchors.bottomMargin: 10
        height: open ? barColumn.implicitHeight + 16 : 0
        color: Theme.surfacePopup
        border.color: Theme.border
        border.width: 1
        radius: Theme.radius
        z: 12

        Column {
            id: barColumn
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.leftMargin: 10
            anchors.rightMargin: 10
            anchors.topMargin: 8
            spacing: 6

            Row {
                width: parent.width
                spacing: 14

                Text {
                    objectName: "editReviewTitle"
                    text: reviewBar.hunk.label !== undefined ? reviewBar.hunk.label : ""
                    color: Theme.text
                    font.family: Theme.uiFont
                    font.pixelSize: 11
                }

                Text {
                    objectName: "editReviewToggle"
                    text: reviewBar.model && reviewBar.model.showBefore
                          ? qsTr("стало") : qsTr("было")
                    color: toggleMouse.containsMouse ? Theme.accent : Theme.textTertiary
                    font.family: Theme.uiFont
                    font.pixelSize: 10

                    MouseArea {
                        id: toggleMouse
                        anchors.fill: parent
                        anchors.margins: -4
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (reviewBar.model)
                                reviewBar.model.toggleBefore()
                        }
                    }
                }

                Text {
                    objectName: "editReviewAccept"
                    text: qsTr("оставить")
                    color: acceptMouse.containsMouse ? Theme.accent : Theme.textTertiary
                    font.family: Theme.uiFont
                    font.pixelSize: 10

                    MouseArea {
                        id: acceptMouse
                        anchors.fill: parent
                        anchors.margins: -4
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.reviewAccept()
                    }
                }

                Text {
                    objectName: "editReviewRevert"
                    text: qsTr("вернуть как было")
                    color: revertMouse.containsMouse ? Theme.accent : Theme.textTertiary
                    font.family: Theme.uiFont
                    font.pixelSize: 10

                    // Сказано вслух: снимки делает агент (write_file/edit_file)
                    // и сохранение из редактора. Правки из run_command и из
                    // терминала (форматтеры, генераторы, git checkout) в них не
                    // попадают — вернуть их этой кнопкой нельзя.
                    ToolTip.visible: revertMouse.containsMouse
                    ToolTip.delay: 600
                    ToolTip.text: qsTr("Вернуть файл к снимку до правки агента. "
                                       + "Правки из run_command и из терминала в снимки не попадают.")

                    MouseArea {
                        id: revertMouse
                        anchors.fill: parent
                        anchors.margins: -4
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.reviewRevert()
                    }
                }

                Text {
                    objectName: "editReviewStep"
                    text: qsTr("F7 / Shift+F7")
                    color: Theme.textTertiary
                    font.family: Theme.uiFont
                    font.pixelSize: 10
                }

                Text {
                    objectName: "editReviewClose"
                    text: qsTr("закрыть")
                    color: closeMouse.containsMouse ? Theme.accent : Theme.textTertiary
                    font.family: Theme.uiFont
                    font.pixelSize: 10

                    MouseArea {
                        id: closeMouse
                        anchors.fill: parent
                        anchors.margins: -4
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (reviewBar.model)
                                reviewBar.model.close()
                            root.syncReviewMarks()
                        }
                    }
                }
            }

            Rectangle {
                width: parent.width
                height: Math.min(reviewText.implicitHeight + 12, 140)
                color: Theme.codeBlockBackground
                radius: Theme.radiusSmall
                clip: true

                Text {
                    id: reviewText
                    objectName: "editReviewText"
                    x: 6
                    y: 6
                    width: parent.width - 12
                    text: reviewBar.shownText
                    color: Theme.text
                    font.family: Theme.monoFont
                    font.pixelSize: Theme.fontSize - 1
                    wrapMode: Text.Wrap
                }
            }
        }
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

    // Попап автодополнения — у каретки, поверх текста. Фокус остаётся в view:
    // клик по варианту не забирает клавиатуру у редактора.
    Rectangle {
        id: completionPopup
        readonly property int rowHeight: 22
        readonly property int maxRows: 9
        visible: false
        x: Math.max(4, Math.min(view.cursorRectangle.x - fl.contentX,
                                root.width - width - 4))
        // Под кареткой, а если места нет — над ней.
        y: {
            const below = view.cursorRectangle.y + view.cursorRectangle.height
                  - fl.contentY + 2
            if (below + height + 4 <= root.height)
                return below
            return Math.max(4, view.cursorRectangle.y - fl.contentY - height - 2)
        }
        width: 360
        height: Math.min(root.completionShown.length, maxRows) * rowHeight + 6
        color: Theme.surfacePopup
        border.color: Theme.border
        border.width: 1
        radius: Theme.radius
        z: 15

        ListView {
            id: completionList
            anchors.fill: parent
            anchors.margins: 3
            model: root.completionShown
            currentIndex: root.completionIndex
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: AppScrollBar { }

            delegate: Rectangle {
                id: completionRow
                required property var modelData
                required property int index
                width: ListView.view ? ListView.view.width : 0
                height: completionPopup.rowHeight
                color: completionRow.index === root.completionIndex ? Theme.selection
                                                                    : "transparent"

                Text {
                    id: kindMark
                    anchors.left: parent.left
                    anchors.leftMargin: 4
                    anchors.verticalCenter: parent.verticalCenter
                    text: "●"
                    color: root.completionColor(completionRow.modelData.kindName)
                    font.pixelSize: 9
                }

                Text {
                    anchors.left: kindMark.right
                    anchors.leftMargin: 6
                    anchors.right: kindDetail.left
                    anchors.rightMargin: 6
                    anchors.verticalCenter: parent.verticalCenter
                    text: completionRow.modelData.label
                    color: Theme.text
                    font.family: view.font.family
                    font.pixelSize: view.font.pixelSize - 1
                    elide: Text.ElideRight
                }

                Text {
                    id: kindDetail
                    anchors.right: parent.right
                    anchors.rightMargin: 4
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth, parent.width * 0.45)
                    text: completionRow.modelData.detail || ""
                    color: Theme.textDim
                    font.family: view.font.family
                    font.pixelSize: view.font.pixelSize - 2
                    elide: Text.ElideRight
                    horizontalAlignment: Text.AlignRight
                }

                // Клик — выбор варианта. MouseArea без focus: клавиатура
                // остаётся у редактора.
                MouseArea {
                    anchors.fill: parent
                    onClicked: {
                        root.completionIndex = completionRow.index
                        root.acceptCompletion()
                    }
                }
            }
        }
    }

    // Ghost-text — серая подсказка продолжения сразу после каретки. Текст не
    // в документе: он не попадает ни в undo, ни в поиск, ни к серверу, пока
    // Tab его не вставит. Координаты — как у подсказок в коде: rectangle
    // каретки минус прокрутка Flickable.
    Text {
        id: ghostLabel
        objectName: "editorGhostText"
        visible: root.ghostSuggestion.length > 0
        x: view.cursorRectangle.x - fl.contentX
           + (view.cursorRectangle.width > 0 ? view.cursorRectangle.width : 1)
        y: view.cursorRectangle.y - fl.contentY
        text: root.ghostSuggestion
        color: Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.4)
        font.family: Theme.monoFont
        font.pixelSize: view.font.pixelSize
        textFormat: Text.PlainText
        wrapMode: Text.NoWrap
        z: 4
    }

    // Подсказки в коде (inlayHint): плашка сразу после позиции. Координаты
    // считает TextEdit::positionToRectangle — единственный честный способ
    // поставить текст внутрь чужой строки, не вставляя его в документ.
    // Клики не перехватывают: ни у Rectangle, ни у Text нет обработчиков.
    Repeater {
        model: root.inlayHints

        delegate: Rectangle {
            id: inlayHint
            required property var modelData
            // Координаты — в content-координатах TextEdit; положение в root —
            // минус прокрутка Flickable.
            readonly property var place: view.positionToRectangle(
                root.offsetAt(inlayHint.modelData.line, inlayHint.modelData.character))
            visible: place.height > 0 && place.y + place.height > fl.contentY
                     && place.y < fl.contentY + fl.height
            x: place.x - fl.contentX + (inlayHint.modelData.paddingLeft ? 3 : 0)
            y: place.y - fl.contentY
            width: inlayLabel.implicitWidth + 6
            height: inlayLabel.implicitHeight + 2
            radius: Theme.radiusSmall
            // Тип и параметр разными цветами: типы — постоянный шум, имена
            // параметров — подсказка при чтении вызова.
            color: inlayHint.modelData.kindName === "parameter" ? Theme.hover : Theme.control
            opacity: 0.9
            z: 5

            Text {
                id: inlayLabel
                anchors.centerIn: parent
                text: inlayHint.modelData.label
                color: inlayHint.modelData.kindName === "parameter" ? Theme.textSecondary
                                                                    : Theme.textDim
                font.family: Theme.monoFont
                font.pixelSize: view.font.pixelSize - 2
            }
        }
    }

    // Подсказка параметров вызова — у каретки, поверх текста. Подписи и номер
    // активного параметра считает сервер; здесь только показ.
    Rectangle {
        id: signaturePopup
        visible: false
        x: Math.max(4, Math.min(view.cursorRectangle.x - fl.contentX,
                                root.width - width - 4))
        y: {
            const below = view.cursorRectangle.y + view.cursorRectangle.height
                          - fl.contentY + 2
            if (below + height + 4 <= root.height)
                return below
            return Math.max(4, view.cursorRectangle.y - fl.contentY - height - 2)
        }
        width: Math.min(signatureColumn.implicitWidth + 16, 520)
        height: signatureColumn.implicitHeight + 10
        color: Theme.surfacePopup
        border.color: Theme.border
        border.width: 1
        radius: Theme.radius
        z: 14

        Column {
            id: signatureColumn
            x: 8
            y: 5
            width: parent.width - 16
            spacing: 1

            Text {
                width: parent.width
                text: {
                    const sig = root.activeSignature()
                    return sig ? sig.label : ""
                }
                color: Theme.text
                font.family: Theme.monoFont
                font.pixelSize: Theme.fontSize - 1
                textFormat: Text.PlainText
                elide: Text.ElideRight
            }

            Text {
                width: parent.width
                text: root.signatureParameterText()
                color: Theme.accent
                font.family: Theme.monoFont
                font.pixelSize: Theme.fontSize - 2
                textFormat: Text.PlainText
                elide: Text.ElideRight
            }

            // Документация подписи — обычным текстом: разметку Markdown не
            // разбираем (как и в подсказке наведения).
            Text {
                width: parent.width
                visible: text.length > 0
                text: {
                    const sig = root.activeSignature()
                    return sig && sig.documentation ? sig.documentation : ""
                }
                color: Theme.textDim
                font.pixelSize: Theme.fontSize - 2
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                maximumLineCount: 3
                elide: Text.ElideRight
            }
        }
    }

    // Поле «к строке» (Ctrl+G): одно число, Enter — переход, Esc — закрыть.
    // Встаёт по центру верхнего края, чтобы не спорить с полосой поиска в
    // правом углу: обе могут быть открыты одновременно.
    Rectangle {
        id: gotoPanel
        visible: root.gotoPanelOpened
        anchors.top: parent.top
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.topMargin: 8
        width: Math.min(parent.width - 16, 240)
        height: 40
        radius: Theme.radiusLarge
        color: Theme.surfacePopup
        border.color: Theme.border
        border.width: 1
        z: 12

        Text {
            id: gotoLabel
            anchors.left: parent.left
            anchors.leftMargin: 10
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("Строка:")
            color: Theme.textDim
            font.family: view.font.family
            font.pixelSize: view.font.pixelSize
        }

        AppTextField {
            id: gotoField
            anchors.left: gotoLabel.right
            anchors.leftMargin: 8
            anchors.right: parent.right
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            placeholderText: qsTr("номер")
            selectByMouse: true
            font.family: view.font.family
            font.pixelSize: view.font.pixelSize
            // Только цифры — отрицательных строк и букв в номере не бывает.
            validator: IntValidator { bottom: 1 }

            ContextMenu.menu: AppTextContextMenu { editor: gotoField }

            Keys.onPressed: (event) => {
                if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                    root.applyGoto(text)
                    event.accepted = true
                } else if (event.key === Qt.Key_Escape) {
                    root.closeGoto()
                    event.accepted = true
                }
            }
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
        radius: Theme.radiusLarge
        color: Theme.surfacePopup
        border.color: Theme.border
        border.width: 1
        z: 10

        AppTextField {
            id: findField
            objectName: "editorFindField"
            anchors.left: parent.left
            anchors.leftMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width - findCount.width - 76
            placeholderText: qsTr("Найти…")
            text: root.findNeedle
            selectByMouse: true
            font.family: view.font.family
            font.pixelSize: view.font.pixelSize

            // Контекстное меню — своё, в стиле окна.
            ContextMenu.menu: AppTextContextMenu { editor: findField }

            // Набор в поле перезапускает поиск: подсветка идёт за кареткой.
            // С паузой: пересчёт вхождений — проход по файлу плюс подсветка до
            // 2000 мест, и на каждый символ это лишняя работа (см. searchTimer).
            onTextChanged: {
                root.findNeedle = text
                root.findCurrent = -1
                // Набрали своё — листание начинается заново. Проверка по
                // значению, а не по факту изменения: строка из истории ставит
                // текст сам и своё место сохраняет.
                if (root.findHistoryIndex >= 0
                        && root.findHistory[root.findHistoryIndex] !== text)
                    root.findHistoryIndex = -1
                if (root.findPanelOpened)
                    searchTimer.restart()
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
                } else if (event.key === Qt.Key_Up || event.key === Qt.Key_Down) {
                    // Up/Down — по истории; если листать нечего, клавиша идёт
                    // дальше, в TextField (каретка, выделение).
                    if (root.cycleFindHistory(event.key === Qt.Key_Up ? 1 : -1))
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

        AppButton {
            id: closeButton
            outlined: false
            anchors.right: parent.right
            anchors.rightMargin: 4
            anchors.top: parent.top
            anchors.topMargin: 6
            width: 28
            height: 28
            // Крестик один: без боковых полей подписи он по центру кнопки.
            leftPadding: 0
            rightPadding: 0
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

            AppTextField {
                id: replaceField
                objectName: "editorReplaceField"
                // Ширина от панели, а не от Row: у Row width — сумма детей,
                // и parent.width здесь дал бы циклическую зависимость.
                width: findPanel.width - replaceOne.width - replaceAllButton.width - 30
                placeholderText: qsTr("Заменить на…")
                selectByMouse: true
                font.family: view.font.family
                font.pixelSize: view.font.pixelSize

                // Контекстное меню — своё, в стиле окна.
                ContextMenu.menu: AppTextContextMenu { editor: replaceField }

                // Набрали своё — листание начинается заново. Сравнение по
                // значению: строка из истории ставит текст сама и своё место
                // сохраняет.
                onTextChanged: {
                    if (root.findReplaceHistoryIndex >= 0
                            && root.findReplaceHistory[root.findReplaceHistoryIndex] !== text)
                        root.findReplaceHistoryIndex = -1
                }

                Keys.onPressed: (event) => {
                    // Enter из поля замены — заменить текущее и перейти дальше,
                    // это привычно из редакторов.
                    if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                        root.replaceCurrent(text)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Up || event.key === Qt.Key_Down) {
                        // Тот же лист, что у поля запроса: Up — старее,
                        // Down — свежее; нечего листать — клавиша идёт дальше.
                        if (root.cycleReplaceHistory(event.key === Qt.Key_Up ? 1 : -1))
                            event.accepted = true
                    } else if (event.key === Qt.Key_Escape) {
                        root.closeFind()
                        event.accepted = true
                    }
                }
            }

            AppButton {
                id: replaceOne
                text: qsTr("Заменить")
                enabled: root.findHits.length > 0
                onClicked: root.replaceCurrent(replaceField.text)
            }

            AppButton {
                id: replaceAllButton
                enabled: root.findHits.length > 0
                // Необратимая на вид операция — подтверждаем количеством:
                // «Все (17)» лучше, чем диалог на каждый случай.
                text: root.findHits.length > 1 ? qsTr("Все (%1)").arg(root.findHits.length) : qsTr("Все")
                onClicked: root.replaceAll(replaceField.text)
            }
        }
    }

    // Меню действий сервера у каретки (Ctrl+.). Островок, а не Popup: фокус
    // остаётся у TextEdit, иначе набранный текст после выбора ушёл бы в никуда.
    // Открывается сразу и дописывается ответом — пустое меню говорит
    // «спрашиваем», а не «правок нет»: это разные вещи.
    Rectangle {
        id: actionsPopup
        objectName: "editorCodeActions"
        readonly property int rowHeight: 24
        visible: false
        z: 16
        width: 320
        height: actionsColumn.height + 8
        radius: Theme.radius
        color: Theme.surfacePopup
        border.color: Theme.border
        border.width: 1
        x: Math.max(4, Math.min(view.cursorRectangle.x - fl.contentX,
                                root.width - width - 4))
        y: {
            const below = view.cursorRectangle.y + view.cursorRectangle.height
                  - fl.contentY + 2
            if (below + height + 4 <= root.height)
                return below
            return Math.max(4, view.cursorRectangle.y - fl.contentY - height - 2)
        }

        Column {
            id: actionsColumn
            x: 4
            y: 4
            width: parent.width - 8
            spacing: 1

            Repeater {
                model: root.codeActions

                delegate: Rectangle {
                    id: actionRow
                    required property var modelData
                    required property int index

                    readonly property bool usable: !modelData.disabled
                    readonly property bool chosen: index === root.codeActionIndex
                    width: actionsColumn.width
                    height: actionsPopup.rowHeight
                    radius: Theme.radiusSmall
                    color: actionRow.chosen ? Theme.selection
                                            : (actionHover.hovered && actionRow.usable
                                               ? Theme.control : "transparent")

                    Text {
                        anchors.left: parent.left
                        anchors.leftMargin: 6
                        anchors.right: parent.right
                        anchors.rightMargin: 6
                        anchors.verticalCenter: parent.verticalCenter
                        text: String(actionRow.modelData.title)
                        elide: Text.ElideRight
                        // Недоступное действие сервер пометил сам: причина
                        // в списке, и цвет отделяет его от рабочего.
                        color: actionRow.usable
                               ? (actionRow.chosen ? Theme.textHover : Theme.text)
                               : Theme.textDisabled
                        font.pixelSize: 11
                    }

                    HoverHandler { id: actionHover }

                    TapHandler {
                        enabled: actionRow.usable
                        onTapped: {
                            root.codeActionIndex = actionRow.index
                            root.acceptCodeAction()
                        }
                    }
                }
            }

            Text {
                visible: root.codeActions.length === 0
                width: actionsColumn.width - 12
                x: 6
                text: root.codeActionsNote.length > 0
                      ? root.codeActionsNote
                      : qsTr("спрашиваем сервер…")
                color: Theme.textDim
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }
        }
    }
}
