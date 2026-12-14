pragma ComponentBehavior: Bound

import QtQuick
import ChuiIde

Rectangle {
    id: pane
    // Фон даёт островок; панель лишь лежит поверх него.
    color: "transparent"

    property var controller: null

    // «Спросить об этом» из контекстного меню редактора: выделение (путь,
    // строки и текст) уходит в композер чата. Считаем здесь, а не в
    // CodeEditorView: путь файла знает контроллер, а перевод смещений
    // в строки и текст — дело редактора (selectionInfo).
    signal askAboutSelection(var selection)

    // «Переписать выделенное…» из меню редактора: то же выделение, но композер
    // открывается с командой /rewrite — правка идёт тем же путём, что у
    // инструмента агента, и человеку остаётся написать только просьбу.
    signal rewriteSelection(var selection)

    // Shift+F12: список ссылок готов к показу. Сам запрос уже ушёл в контроллер
    // (редактор знает каретку), а показать панель — забота Main: панель живёт
    // ниже, чем редактор, и подсказать ему об этом некому.
    signal referencesRequested()

    // Публичный доступ для горячих клавиш Main.qml: редактор — вложенный
    // элемент, снаружи до него через id не добраться.
    function openFind() {
        if (editor.visible)
            editor.openFind()
    }

    // «Ссылки» из меню «Вид» и из палитры команд: тот же путь, что у Shift+F12, —
    // запрос уходит из редактора, а панель откроет Main по его сигналу.
    function requestReferences() {
        if (editor.visible)
            editor.requestReferences()
    }

    // Ctrl+F12 и Ctrl+Alt+F12 из меню «Правка» и из палитры: тот же путь, что
    // у клавиши в редакторе, — вопрос уходит из места каретки.
    function requestImplementation() {
        if (editor.visible)
            editor.requestImplementationAt(editor.view.cursorPosition)
    }

    function requestTypeDefinition() {
        if (editor.visible)
            editor.requestTypeDefinitionAt(editor.view.cursorPosition)
    }

    // Shift+Alt+F с выделением — только выделенные строки. false — выделения
    // нет (или редактор скрыт): тогда Main форматирует файл целиком.
    function formatSelection() {
        return editor.visible && editor.formatSelection()
    }

    // Переход к строке из панели поиска по проекту: открытие файла — забота
    // контроллера, редактор только ставит каретку.
    function gotoLine(line) {
        if (editor.visible)
            editor.gotoLine(line)
    }

    // Переход с местом каретки: строка и столбец (с единицы). Нужен «вернуть
    // закрытую вкладку» — вкладка закрывалась не с начала строки.
    function gotoPlace(line, column) {
        if (editor.visible)
            editor.gotoLine(line, column)
    }

    // Поле «к строке» по Ctrl+G: номер спрашивает сам редактор — у него есть
    // документ, чтобы зажать номер в последнюю строку файла.
    function openGoto() {
        if (editor.visible)
            editor.openGoto()
    }

    // Ctrl+Shift+F7 из меню и палитры: тот же путь, что у клавиши в редакторе, —
    // второй раз снимает подсветку вхождений.
    function toggleOccurrences() {
        if (editor.visible)
            editor.toggleOccurrences()
    }

    // Сворачивание по отступу: один путь у клавиши, пункта меню и палитры —
    // состояние живёт в документе, а редактор только просит.
    function foldAtCaret() {
        if (editor.visible)
            editor.foldAtCaret()
    }

    function foldAll() {
        if (editor.visible)
            editor.foldAllRegions()
    }

    function unfoldAll() {
        if (editor.visible)
            editor.unfoldAllRegions()
    }

    // Выделение для шапки шага модели: путь открытого файла, диапазон строк
    // (с 1) и — если просят — сам текст. null: файла нет или редактор скрыт
    // (открыт терминал/запуск). Строки считает редактор: перевод смещения в
    // строку — его работа, а не композера.
    function selectionInfo(withText) {
        if (!editor.visible || !pane.controller || !pane.controller.activeDocument)
            return null;
        const doc = pane.controller.activeDocument;
        if (doc.filePath.length === 0)
            return null;
        const view = editor.view;
        const from = Math.min(view.selectionStart, view.selectionEnd);
        const to = Math.max(view.selectionStart, view.selectionEnd);
        // lineAt() уже считает строки с единицы (как и columnAt): прежний
        // «+ 1» сдвигал шапку шага на строку вниз — при каретке на первой
        // строке модели говорилось «строка 2».
        const info = {
            path: doc.filePath,
            from: editor.lineAt(from),
            to: editor.lineAt(to),
            empty: from === to
        };
        // Текст — только для настоящего выделения: у каретки его нет, и
        // строка «выделено: » с пустотой стоила бы токенов без смысла.
        if (withText && from !== to)
            info.text = view.text.substring(from, to);
        return info;
    }

    // Открыть меню редактора (отладочный хук CHUI_DEBUG_EDITORMENU): правый
    // клик в offscreen мышью не сделать, а вид меню проверяется глазами.
    function openEditorMenu() {
        if (editor.visible)
            editor.openContextMenu()
    }

    // ── Карта файла: крошки и островок символов ──────────────────────
    // Крошки над текстом и островок (Ctrl+Shift+O) берут одну карту у
    // контроллера (FileSymbolsModel): разбор у неё один, а показов три —
    // третий, закреплённая строка, живёт в CodeEditorView, где видна прокрутка.
    // Карта из контроллера: у заглушки в тестах своего свойства может и не быть.
    function symbolMap() {
        if (!pane.controller || pane.controller.fileSymbols === undefined)
            return null
        return pane.controller.fileSymbols
    }

    // Цепочка объявлений, накрывающих каретку: от внешнего к внутреннему.
    readonly property var crumbs: {
        const map = pane.symbolMap()
        if (!map || !editor.visible || !editor.document)
            return []
        // mapRevision прочитан ради связи: карта сменилась — крошки надо
        // пересчитать, даже если строк в ней столько же.
        if (map.mapRevision < 0 || map.path !== editor.document.filePath)
            return []
        return map.crumbs(editor.cursorLine)
    }

    // Щелчок по крошке: строка — из карты, она уже с единицы (как gotoLine).
    function gotoCrumb(index) {
        const chain = pane.crumbs
        if (index < 0 || index >= chain.length)
            return
        editor.gotoLine(chain[index].line)
    }

    // Ctrl+Shift+O: островок карты файла. Карту спрашиваем заново — правки в
    // буфере сдвигают строки, а клавиша нажимается про «где что сейчас».
    function openOutline() {
        if (!editor.visible)
            return
        if (pane.controller && typeof pane.controller.requestOutlineSymbols === "function")
            pane.controller.requestOutlineSymbols()
        outlinePanel.open()
    }

    // Закрыть островок: клавиатура возвращается редактору, а не остаётся у
    // невидимого поля (иначе набранное после Esc уходило бы в никуда).
    function closeOutline() {
        outlinePanel.close()
    }

    // ── Определение в просмотре (Alt+F12) ─────────────────────────────────
    // Модель островка из контроллера: у заглушки в тестах своего свойства
    // может и не быть.
    function peekModel() {
        if (!pane.controller || pane.controller.definitionPeek === undefined)
            return null
        return pane.controller.definitionPeek
    }

    // Alt+F12 из меню и палитры: тот же путь, что у клавиши в редакторе.
    function requestPeek() {
        if (editor.visible)
            editor.peekDefinitionAt(editor.view.cursorPosition)
    }

    function openPeek() {
        peekPanel.open()
    }

    function closePeek() {
        peekPanel.close()
    }

    function focusEditor() {
        // Фокус нужен внутреннему TextEdit: у корневого CodeEditorItem
        // клавиатуру не перехватить, текст перестал бы набираться.
        if (editor.visible)
            editor.view.forceActiveFocus()
    }

    // Undo/redo через редактор, а не через TextEdit напрямую: правки идут в
    // QTextDocument, и стек должен прокручиваться на том же объекте, что ловит
    // Ctrl+Z в Main.qml.
    function undo() {
        if (editor.visible)
            editor.undo()
    }

    function redo() {
        if (editor.visible)
            editor.redo()
    }

    // Полоса крошек — над текстом, под полосой вкладок: путь от внешнего
    // объявления к тому, в котором стоит каретка. Место под неё оставлено
    // всегда, пока открыт файл: если показывать её только при непустой
    // цепочке, текст прыгал бы вверх-вниз при движении каретки между
    // объявлениями.
    Rectangle {
        id: breadcrumbBar
        objectName: "editorBreadcrumbs"
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: visible ? 22 : 0
        visible: editor.visible
        color: "transparent"

        Flickable {
            id: crumbStrip
            anchors.fill: parent
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            contentWidth: crumbRow.width
            contentHeight: height
            // Длинная цепочка (файл → пространство имён → класс → метод) не
            // влезает в узкий редактор: прокручивается вбок, а не обрезается.
            flickableDirection: Flickable.HorizontalFlick
            boundsBehavior: Flickable.StopAtBounds
            clip: true

            Row {
                id: crumbRow
                height: crumbStrip.height
                spacing: 4

                Repeater {
                    model: pane.crumbs

                    delegate: Row {
                        id: crumbItem
                        required property int index
                        required property var modelData
                        height: crumbRow.height
                        spacing: 4

                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            // Последняя крошка — та, где каретка: она светлее.
                            text: crumbItem.modelData.name
                            color: crumbItem.index === pane.crumbs.length - 1
                                   ? Theme.text : Theme.textSecondary
                            font.family: Theme.monoFont
                            font.pixelSize: Theme.editorFontSize - 2
                        }

                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            visible: crumbItem.index < pane.crumbs.length - 1
                            text: "›"
                            color: Theme.textDim
                            font.pixelSize: Theme.editorFontSize - 2
                        }

                        TapHandler {
                            onTapped: pane.gotoCrumb(crumbItem.index)
                        }
                    }
                }
            }
        }
    }

    CodeEditorView {
        id: editor
        objectName: "codeEditor"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        // Крошки занимают место сверху: текст начинается под ними, а не уходит
        // под них (когда крошек нет, высота полосы — 0).
        anchors.top: breadcrumbBar.bottom
        // Поля вокруг текста: слева 8, остальные 4. Слева больше, потому что
        // шапка островка (полоса табов) сама отступает от края на 8, и при
        // общем поле 4 первая строка кода выглядела прижатой к рамке — слева
        // зазор был вдвое меньше, чем сверху.
        anchors.leftMargin: 8
        anchors.topMargin: 4
        anchors.rightMargin: 4
        anchors.bottomMargin: 4
        document: pane.controller ? pane.controller.activeDocument : null
        // Наведение и переход к определению спрашивают у языкового сервера
        // через контроллер (он знает пути и активную вкладку).
        controller: pane.controller
        visible: pane.controller && pane.controller.tabCount > 0

        // Меню редактора попросило «спросить об этом»: текст выделения едет
        // всегда — ради него и спрашивают, а не только ради строк.
        onAskRequested: {
            const selection = pane.selectionInfo(true);
            if (selection && selection.text && selection.text.length > 0)
                pane.askAboutSelection(selection);
        }
        // Переписать — только настоящее выделение: у каретки нет ни текста, ни
        // границ, а «перепиши это» без границ превращается в переписанный файл.
        onRewriteRequested: {
            const selection = pane.selectionInfo(true);
            if (selection && selection.text && selection.text.length > 0)
                pane.rewriteSelection(selection);
        }
        onReferencesRequested: pane.referencesRequested()
        // Alt+F12: запрос уже ушёл (редактор знает каретку), осталось показать
        // островок просмотра — он живёт здесь, рядом с текстом.
        onPeekDefinitionRequested: pane.openPeek()
    }

    // Клик мимо островка закрывает его: пока он открыт, редактор за ним не
    // принимает ни кликов, ни клавиш (фокус — у поля фильтра).
    MouseArea {
        anchors.fill: parent
        visible: outlinePanel.visible || peekPanel.visible
        onClicked: {
            pane.closeOutline()
            pane.closePeek()
        }
    }

    // Карта файла островком (Ctrl+Shift+O): список объявлений с фильтром.
    OutlinePanel {
        id: outlinePanel
        anchors.top: breadcrumbBar.bottom
        anchors.left: parent.left
        anchors.topMargin: 4
        anchors.leftMargin: 8
        width: Math.min(380, Math.max(200, pane.width - 24))
        model: pane.symbolMap()
        onChosen: (line) => {
            pane.closeOutline()
            editor.gotoLine(line)
        }
        onClosed: pane.focusEditor()
    }

    // Определение в просмотре (Alt+F12): островок над текстом — файл, строка и
    // отрывок вокруг объявления. Шире списка символов: отрывок читают глазами.
    PeekPanel {
        id: peekPanel
        anchors.top: breadcrumbBar.bottom
        anchors.left: parent.left
        anchors.topMargin: 4
        anchors.leftMargin: 8
        width: Math.min(620, Math.max(280, pane.width - 24))
        model: pane.peekModel()
        onChosen: (path, line) => {
            if (pane.controller && typeof pane.controller.openPath === "function")
                pane.controller.openPath(path)
            editor.gotoLine(line)
        }
        onClosed: pane.focusEditor()
    }

    Text {
        anchors.centerIn: parent
        visible: !(pane.controller && pane.controller.tabCount > 0)
        text: qsTr("Нет открытых файлов")
        color: Theme.textDim
        font.pixelSize: Theme.fontSize + 1
    }
}