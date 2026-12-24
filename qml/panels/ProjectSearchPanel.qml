pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// ProjectSearchPanel — поиск по проекту (Ctrl+Shift+F).
//
// Индекс и сам поиск живут в C++ (ProjectIndex через ProjectSearchModel):
// список путей, триграммы, сегмент на диске, наблюдение за деревом. Панель
// только задаёт запрос, показывает строки и отдаёт выбранное совпадение наружу:
// открыть файл и поставить каретку на строку — работа Main.qml.
//
// Запрос уходит в модель не на каждую букву: пауза-дребезг склеивает набор,
// иначе холодный проход по дереву запускался бы на каждый символ.
Rectangle {
    id: panel
    // Фон даёт островок; панель лишь лежит поверх него.
    color: "transparent"

    property var controller: null
    property var searchModel: controller ? controller.projectSearch : null

    // ── Замена по найденному ────────────────────────────────────────────────
    // Список файлов — текущий результат поиска, а не обход проекта заново:
    // человек видит, куда попадёт замена, ещё до подтверждения (диалог с
    // диффом). Всё опасное — кодировки, права, атомарность — в C++
    // (ProjectReplace).
    property string replaceText: ""
    // История замены — из того же find.json, что история поиска в редакторе:
    // поле открывается с прошлой заменой, а Up/Down листают прежние.
    property var replaceHistory: []
    property int replaceHistoryIndex: -1
    property bool replaceCaseSensitive: false
    property bool replaceWholeWord: false
    // «Только в этом файле»: область замены — активный документ, а не весь
    // текущий результат поиска.
    property bool replaceOnlyThisFile: false
    property var previewRows: []
    property var previewSkipped: []
    // Итог последней замены: «заменено 12 в 3 файлах» — живёт под сводкой.
    property string replaceNote: ""

    // Совпадение выбрано: абсолютный путь и номер строки с 1.
    signal activated(string path, int line)
    // Панель просят закрыть (×, Esc) — вернуть дерево проекта.
    signal closed()

    // Область поиска раскрыта: папка и две маски («файлы» и «кроме»). Держим её
    // свёрнутой, пока она не задана: в узкой панели три поля съедают высоту,
    // которая нужна результатам.
    property bool filtersOpen: false

    // Фокус в поле запроса: зовётся при открытии панели, чтобы можно было
    // сразу печатать.
    function focusQuery() {
        Qt.callLater(() => { if (queryField) queryField.forceActiveFocus() })
    }

    // Поле области меняет модель и перезапускает проход с паузой — так же, как
    // поле запроса: набор «*.cpp» не должен сканировать проект на каждую букву.
    function applyFilters() {
        if (!panel.searchModel)
            return
        panel.searchModel.scope = scopeField.text
        panel.searchModel.include = includeField.text
        panel.searchModel.exclude = excludeField.text
        debounce.restart()
    }

    function clearFilters() {
        if (!panel.searchModel)
            return
        scopeField.text = ""
        includeField.text = ""
        excludeField.text = ""
        panel.searchModel.clearFilters()
        debounce.restart()
    }

    function runSearch() {
        if (searchModel)
            searchModel.search()
    }

    // Путь активного документа — область для «только в этом файле». Пустой —
    // нет открытого файла, и тогда область остаётся шириной в результат поиска.
    function activeFilePath() {
        if (!panel.controller || !panel.controller.activeDocument)
            return ""
        return panel.controller.activeDocument.filePath || ""
    }

    function activateRow(row) {
        if (!searchModel || row < 0 || row >= searchModel.count)
            return
        // Одна выборка строки вместо двух: номера ролей — подробность C++,
        // а не число, которое надо держать в QML в актуальном виде.
        const info = searchModel.rowInfo(row)
        panel.activated(info.path, info.line)
    }

    // Панель открыли: переносим запрос из прошлого раза — поле заполнено,
    // курсор в нём, а строки остались с прошлого поиска. Отдельный запуск тут
    // не нужен: на изменение text сработает свой же дребезг (а если запрос не
    // менялся, строки и так на месте — лишний проход по индексу не нужен).
    // План замены: что и в каких строках поменяется. Возвращает количество
    // замен — диалог по нему решает, есть ли что подтверждать.
    function openReplacePreview() {
        if (!panel.controller || !panel.searchModel
                || panel.searchModel.query.trim().length === 0)
            return 0
        const preview = panel.controller.replacePreview(panel.searchModel.query,
                                                        panel.replaceText,
                                                        panel.replaceCaseSensitive,
                                                        panel.replaceWholeWord,
                                                        panel.searchModel.regex,
                                                        panel.replaceOnlyThisFile
                                                        ? panel.activeFilePath() : "")
        panel.previewRows = preview.rows || []
        panel.previewSkipped = preview.skipped || []
        panel.replaceNote = ""
        const total = preview.total || 0
        if (total > 0)
            replaceDialog.open()
        else
            panel.replaceNote = panel.previewSkipped.length > 0
                    ? qsTr("Заменять нечего: %1").arg(panel.previewSkipped[0])
                    : qsTr("В найденном нет этого текста")
        return total
    }

    // Подтвердили — пишем. План на сервере строится заново (между показом и
    // подтверждением файл мог измениться), поэтому счёт замен может отличаться.
    // Запомнить замену — в момент подтверждения, а не набора: набранное и
    // брошенное — это не «заменял».
    function rememberReplaceHistory() {
        if (!panel.controller || panel.replaceText.length === 0)
            return
        panel.controller.rememberReplace(panel.replaceText)
        panel.loadReplaceHistory()
        panel.replaceHistoryIndex = -1
    }

    function loadReplaceHistory() {
        panel.replaceHistory = panel.controller ? panel.controller.findReplaceHistory() : []
    }

    // Up/Down в поле замены: Up — старее, Down — свежее. false — листать
    // нечего, тогда клавиша идёт дальше, в TextField.
    function cycleReplaceHistory(delta) {
        if (replaceHistory.length === 0)
            return false
        let next = replaceHistoryIndex < 0
            ? (delta > 0 ? 0 : -1) : replaceHistoryIndex + delta
        if (next < 0 || next >= replaceHistory.length)
            return false
        replaceHistoryIndex = next
        replaceText = replaceHistory[next]
        return true
    }

    function applyReplace() {
        if (!panel.controller || !panel.searchModel)
            return
        rememberReplaceHistory()
        const result = panel.controller.replaceInFound(panel.searchModel.query,
                                                       panel.replaceText,
                                                       panel.replaceCaseSensitive,
                                                       panel.replaceWholeWord,
                                                       panel.searchModel.regex,
                                                       panel.replaceOnlyThisFile
                                                       ? panel.activeFilePath() : "")
        panel.replaceNote = result.summary || ""
        panel.previewRows = []
        panel.previewSkipped = []
    }

    function previewTotal() {
        let total = 0
        for (let i = 0; i < panel.previewRows.length; ++i)
            total += panel.previewRows[i].count
        return total
    }

    function openPanel() {
        if (!searchModel)
            return
        // Прошлая замена — как и прошлый запрос: обычно повторяют то же, а
        // пустое поле заставляет набирать заново.
        loadReplaceHistory()
        if (replaceText.length === 0 && replaceHistory.length > 0)
            replaceText = replaceHistory[0]
        queryField.text = searchModel.query
        // Поля области показывают то, что в модели: папку мог задать проводник
        // («Искать в этой папке»), а маски — прошлый поиск.
        scopeField.text = searchModel.scope
        includeField.text = searchModel.include
        excludeField.text = searchModel.exclude
        filtersOpen = searchModel.filtered
        focusQuery()
    }

    // «Искать в этой папке» из проводника: папка задаётся абсолютным путём,
    // а модель хранит её от корня проекта.
    function setScopePath(absolutePath) {
        if (!searchModel)
            return
        searchModel.setScopePath(absolutePath)
        scopeField.text = searchModel.scope
        filtersOpen = true
        focusQuery()
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 6
            Layout.bottomMargin: 4
            Layout.leftMargin: 6
            Layout.rightMargin: 6
            spacing: 4

            AppTextField {
                id: queryField
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignVCenter
                Layout.preferredHeight: 24
                placeholderText: qsTr("Искать в проекте…")
                placeholderTextColor: Theme.placeholderText
                color: Theme.text
                font.pixelSize: 12
                selectByMouse: true
                leftPadding: 22
                rightPadding: 22
                topPadding: 0
                bottomPadding: 0
                verticalAlignment: TextInput.AlignVCenter

                // Свой текст — модель и отложенный запуск: свойство query
                // меняется сразу, а проход стартует после паузы.
                onTextChanged: {
                    if (panel.searchModel)
                        panel.searchModel.query = text
                    debounce.restart()
                }

                // Контекстное меню — своё, в стиле окна.
                ContextMenu.menu: AppTextContextMenu { editor: queryField }

                // Фон даём сами: базовый стиль рисует чёрный прямоугольник,
                // как у фильтра проводника.
                background: Rectangle {
                    radius: Theme.radius
                    color: Theme.surface
                    border.width: 1
                    border.color: queryField.activeFocus ? Theme.accent : Theme.border
                }

                Label {
                    anchors.left: parent.left
                    anchors.leftMargin: 6
                    anchors.verticalCenter: parent.verticalCenter
                    text: "\u2315"
                    color: Theme.textDim
                    font.pixelSize: 12
                }

                ToolButton {
                    id: clearButton
                    anchors.right: parent.right
                    anchors.rightMargin: 2
                    anchors.verticalCenter: parent.verticalCenter
                    implicitWidth: 18
                    implicitHeight: 18
                    visible: queryField.text.length > 0
                    onClicked: {
                        queryField.text = ""
                        queryField.forceActiveFocus()
                    }
                    contentItem: Text {
                        text: "\u00d7"
                        font.pixelSize: 13
                        color: clearButton.hovered ? Theme.textHover : Theme.textDim
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: Theme.radiusSmall
                        color: clearButton.hovered ? Theme.control : "transparent"
                    }
                }

                // Клавиши списка из поля запроса: стрелки водят по результатам,
                // Enter открывает выбранное, Esc закрывает панель.
                Keys.onPressed: (event) => {
                    if (event.key === Qt.Key_Escape) {
                        panel.closed()
                        event.accepted = true
                    } else if (event.key === Qt.Key_Down) {
                        if (results.count > 0)
                            results.currentIndex = Math.min(results.currentIndex + 1, results.count - 1)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Up) {
                        if (results.count > 0)
                            results.currentIndex = Math.max(results.currentIndex - 1, 0)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                        if (results.currentIndex < 0 && results.count > 0)
                            results.currentIndex = 0
                        panel.activateRow(results.currentIndex)
                        event.accepted = true
                    }
                }
            }

            // Область поиска: папка, «файлы», «кроме». Заданная область видна
            // сразу (подсвечена кнопка) — иначе «ничего не найдено» выглядело бы
            // поломкой поиска, а не сужением.
            ToolButton {
                id: filtersButton
                implicitWidth: 24
                implicitHeight: 24
                Layout.alignment: Qt.AlignVCenter
                checkable: true
                checked: panel.filtersOpen
                onToggled: {
                    panel.filtersOpen = checked
                    if (!checked)
                        panel.clearFilters()
                }
                ToolTip.text: qsTr("Область поиска: папка, файлы, кроме")
                ToolTip.visible: hovered
                contentItem: Text {
                    text: "\u2261"
                    font.pixelSize: 12
                    font.variableAxes: filtersButton.checked ? Theme.boldAxes : Theme.textAxes
                    color: filtersButton.checked ? Theme.textHover : Theme.textDim
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: Theme.radius
                    color: filtersButton.checked ? Theme.control
                                                 : (filtersButton.hovered ? Theme.hover : "transparent")
                    border.width: 1
                    border.color: filtersButton.checked ? Theme.accent : Theme.border
                }
            }

            // Регулярка: запрос — это шаблон, а не подстрока. Тот же тумблер
            // работает и для замены (захваты \1…\9 в поле «Заменить на…»).
            ToolButton {
                id: regexButton
                implicitWidth: 24
                implicitHeight: 24
                Layout.alignment: Qt.AlignVCenter
                checkable: true
                checked: panel.searchModel ? panel.searchModel.regex : false
                onToggled: {
                    if (!panel.searchModel)
                        return
                    panel.searchModel.regex = checked
                    panel.runSearch()
                }
                ToolTip.text: qsTr("Регулярное выражение")
                ToolTip.visible: hovered
                contentItem: Text {
                    text: ".*"
                    font.pixelSize: 11
                    font.variableAxes: regexButton.checked ? Theme.boldAxes : Theme.textAxes
                    color: regexButton.checked ? Theme.textHover : Theme.textDim
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: Theme.radius
                    color: regexButton.checked ? Theme.control
                                               : (regexButton.hovered ? Theme.hover : "transparent")
                    border.width: 1
                    border.color: regexButton.checked ? Theme.accent : Theme.border
                }
            }

            // Закрыть панель и вернуться к дереву проекта.
            ToolButton {
                id: closeButton
                text: "\u00d7"
                implicitWidth: 22
                implicitHeight: 22
                Layout.alignment: Qt.AlignVCenter
                ToolTip.text: qsTr("Вернуться к файлам (Esc)")
                ToolTip.visible: hovered
                onClicked: panel.closed()
                contentItem: Text {
                    text: closeButton.text
                    font.pixelSize: 14
                    color: closeButton.hovered ? Theme.textHover : Theme.textDim
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: Theme.radius
                    color: closeButton.hovered ? Theme.control : "transparent"
                }
            }
        }

        // Строка области поиска: папка, «файлы», «кроме». Появляется по кнопке
        // «≡» и сама, если область уже задана (например из проводника).
        ColumnLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 6
            Layout.rightMargin: 6
            Layout.bottomMargin: 4
            spacing: 4
            visible: panel.filtersOpen

            // Поле области: маски — в духе gitignore («src/**», «*.cpp»).
            component FilterField: TextField {
                id: filterField
                property string hint: ""

                Layout.fillWidth: true
                Layout.preferredHeight: 22
                placeholderText: filterField.hint
                placeholderTextColor: Theme.placeholderText
                color: Theme.text
                font.pixelSize: 11
                leftPadding: 6
                rightPadding: 6
                topPadding: 0
                bottomPadding: 0
                verticalAlignment: TextInput.AlignVCenter
                selectByMouse: true
                onTextChanged: panel.applyFilters()
                // Enter в области — сразу искать, не ждать паузы.
                Keys.onPressed: (event) => {
                    if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                        panel.runSearch()
                        event.accepted = true
                    }
                }
                ContextMenu.menu: AppTextContextMenu { editor: filterField }
                background: Rectangle {
                    radius: Theme.radius
                    color: Theme.surface
                    border.width: 1
                    border.color: filterField.activeFocus ? Theme.accent : Theme.border
                }
            }

            FilterField {
                id: scopeField
                hint: qsTr("Папка: весь проект или src/app")
            }
            FilterField {
                id: includeField
                hint: qsTr("Файлы: *.cpp, src/**")
            }
            FilterField {
                id: excludeField
                hint: qsTr("Кроме: build/**, *.min.js")
            }
        }

        // Строка замены: нужна только когда есть что искать — пустое поле
        // на каждом поиске только отвлекало бы.
        //
        // В две строки: панель поиска по проекту узкая (258 px в проводнике), и
        // в одну строку поле «Заменить на…» сжималось до нуля — набрать замену
        // было негде, а кнопки уезжали за правый край.
        ColumnLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 6
            Layout.rightMargin: 6
            Layout.bottomMargin: 2
            spacing: 4
            visible: panel.searchModel && panel.searchModel.query.trim().length > 0

            RowLayout {
                Layout.fillWidth: true
                spacing: 4

                AppTextField {
                    id: replaceField
                    objectName: "projectReplaceField"
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignVCenter
                    Layout.preferredHeight: 24
                    placeholderText: qsTr("Заменить на…")
                    placeholderTextColor: Theme.placeholderText
                    color: Theme.text
                    font.pixelSize: 12
                    selectByMouse: true
                    leftPadding: 8
                    rightPadding: 8
                    topPadding: 0
                    bottomPadding: 0
                    verticalAlignment: TextInput.AlignVCenter
                    text: panel.replaceText
                    onTextChanged: {
                        panel.replaceText = text
                        // Набрали своё — листание начинается заново.
                        if (panel.replaceHistoryIndex >= 0
                                && panel.replaceHistory[panel.replaceHistoryIndex] !== text)
                            panel.replaceHistoryIndex = -1
                    }

                    // Контекстное меню — своё, в стиле окна.
                    ContextMenu.menu: AppTextContextMenu { editor: replaceField }

                    // Up/Down — тот же лист истории, что в поле поиска файла.
                    Keys.onPressed: (event) => {
                        if (event.key !== Qt.Key_Up && event.key !== Qt.Key_Down)
                            return
                        if (panel.cycleReplaceHistory(event.key === Qt.Key_Up ? 1 : -1))
                            event.accepted = true
                    }

                    background: Rectangle {
                        radius: Theme.radius
                        color: Theme.surface
                        border.width: 1
                        border.color: replaceField.activeFocus ? Theme.accent : Theme.border
                    }
                }

                // Два тумблера в стиле пилюль: регистр и целое слово. Значение
                // применяется к плану, а не к уже показанному результату поиска:
                // искать по проекту регистр не учитывает всегда.
                ToolButton {
                    id: caseButton
                    implicitWidth: 24
                    implicitHeight: 24
                    Layout.alignment: Qt.AlignVCenter
                    checkable: true
                    checked: panel.replaceCaseSensitive
                    onToggled: panel.replaceCaseSensitive = checked
                    ToolTip.text: qsTr("Учитывать регистр")
                    ToolTip.visible: hovered
                    contentItem: Text {
                        text: "Aa"
                        font.pixelSize: 11
                        font.variableAxes: caseButton.checked ? Theme.boldAxes : Theme.textAxes
                        color: caseButton.checked ? Theme.textHover : Theme.textDim
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: Theme.radius
                        color: caseButton.checked ? Theme.control
                                                  : (caseButton.hovered ? Theme.hover : "transparent")
                        border.width: 1
                        border.color: caseButton.checked ? Theme.accent : Theme.border
                    }
                }

                ToolButton {
                    id: wordButton
                    implicitWidth: 24
                    implicitHeight: 24
                    Layout.alignment: Qt.AlignVCenter
                    checkable: true
                    checked: panel.replaceWholeWord
                    onToggled: panel.replaceWholeWord = checked
                    ToolTip.text: qsTr("Только целые слова")
                    ToolTip.visible: hovered
                    contentItem: Text {
                        text: "W"
                        font.pixelSize: 11
                        font.variableAxes: wordButton.checked ? Theme.boldAxes : Theme.textAxes
                        color: wordButton.checked ? Theme.textHover : Theme.textDim
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: Theme.radius
                        color: wordButton.checked ? Theme.control
                                                  : (wordButton.hovered ? Theme.hover : "transparent")
                        border.width: 1
                        border.color: wordButton.checked ? Theme.accent : Theme.border
                    }
                }
            }

            // Действия — вторым рядом и с переносом (Flow): в узкой панели
            // («В буфер…», «Заменить…», «Отменить» вместе) они не влезают в одну
            // строку и раньше выдавливались за правый край.
            Flow {
                Layout.fillWidth: true
                spacing: 4

                // «Только в этом файле»: пачка правок в один файл — самый частый
                // случай после «поправить здесь». Без открытого файла тумблер
                // неактивен: сужать не до чего.
                AppCheckBox {
                    id: onlyFileBox
                    implicitHeight: 24
                    padding: 0
                    spacing: 4
                    text: qsTr("в файле")
                    font.pixelSize: 10
                    checked: panel.replaceOnlyThisFile
                    enabled: panel.activeFilePath().length > 0
                    onToggled: panel.replaceOnlyThisFile = checked
                    ToolTip.text: qsTr("Заменить только в открытом файле")
                    ToolTip.visible: hovered
                }

                // Буфер правок: все совпадения кусками файлов в одной вкладке,
                // правка на месте, Ctrl+S раскладывает по файлам. Не замена
                // «Заменить…» разом, а правка по месту — каждая строка перед
                // глазами и с контекстом.
                AppButton {
                    objectName: "searchToBuffer"
                    text: qsTr("В буфер…")
                    implicitHeight: 24
                    enabled: !!panel.controller && panel.searchModel
                             && panel.searchModel.count > 0
                    ToolTip.text: qsTr("Открыть совпадения правимым буфером (Ctrl+S запишет в файлы)")
                    ToolTip.visible: hovered
                    onClicked: {
                        if (panel.controller)
                            panel.controller.openSearchMultiBuffer()
                    }
                }

                AppButton {
                    text: qsTr("Заменить…")
                    implicitHeight: 24
                    enabled: !!panel.controller && panel.searchModel
                             && panel.searchModel.count > 0
                    onClicked: panel.openReplacePreview()
                }

                // Откат последней замены: журнал «до» живёт в памяти сеанса
                // (ApplicationController), поэтому кнопка есть только пока есть что
                // откатывать. Ctrl+Z в редакторе здесь не помог бы: пачка пишется
                // в файлы, минуя историю вкладок.
                AppButton {
                    id: undoReplaceButton
                    text: qsTr("Отменить")
                    implicitHeight: 24
                    visible: !!panel.controller && panel.controller.canUndoReplace
                    ToolTip.text: qsTr("Вернуть файлы к тексту до последней замены")
                    ToolTip.visible: hovered
                    onClicked: {
                        if (!panel.controller)
                            return
                        const result = panel.controller.undoReplace()
                        panel.replaceNote = result.summary || ""
                        panel.previewRows = []
                        panel.previewSkipped = []
                    }
                }
            }
        }

        // Итог последней замены: «заменено 12 в 3 файлах · не вышло: …».
        Label {
            Layout.fillWidth: true
            Layout.leftMargin: 10
            Layout.rightMargin: 10
            Layout.bottomMargin: 4
            visible: text.length > 0
            text: panel.replaceNote
            color: Theme.textSecondary
            font.pixelSize: 10
            wrapMode: Text.WordWrap
        }

        // Строка состояния поиска: сколько нашлось / что происходит. Без неё
        // пустой список не отличить от «ещё ищу» и «совпадений больше лимита».
        Label {
            id: summary
            Layout.fillWidth: true
            Layout.leftMargin: 10
            Layout.rightMargin: 10
            Layout.bottomMargin: 4
            font.pixelSize: 10
            color: Theme.textDim
            elide: Text.ElideRight
            visible: text.length > 0
            text: {
                if (!panel.searchModel)
                    return ""
                if (panel.searchModel.searching)
                    return qsTr("Ищу…")
                if (panel.searchModel.query.trim().length === 0)
                    return qsTr("Ctrl+Shift+F — поиск по проекту")
                if (panel.searchModel.regexError.length > 0)
                    return qsTr("Шаблон не разобрался: %1").arg(panel.searchModel.regexError)
                if (panel.searchModel.count === 0)
                    return panel.searchModel.filtered ? qsTr("Ничего не найдено в заданной области")
                                                      : qsTr("Ничего не найдено")
                let text = qsTr("Совпадений: %1").arg(panel.searchModel.count)
                if (panel.searchModel.more)
                    text += qsTr(" · есть ещё, сузьте запрос")
                if (panel.searchModel.listTruncated)
                    text += qsTr(" · индекс обрезан")
                // Область задана — говорим какая: иначе счётчик выглядит
                // полным, хотя искали в одной папке.
                if (panel.searchModel.scope.length > 0)
                    text += qsTr(" · папка: %1").arg(panel.searchModel.scope)
                return text
            }
        }

        AppListView {
            id: results
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: panel.searchModel
            currentIndex: -1
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: AppScrollBar { }

            delegate: Item {
                id: rowItem
                width: results.width
                height: 34

                required property int index
                required property string file
                required property int line
                required property string text
                required property string path

                readonly property bool current: ListView.isCurrentItem

                Rectangle {
                    anchors.fill: parent
                    anchors.topMargin: 1
                    anchors.bottomMargin: 1
                    anchors.leftMargin: 4
                    anchors.rightMargin: 4
                    radius: Theme.radius
                    color: rowItem.current ? Theme.selection
                                           : (rowHover.hovered ? Theme.hover : "transparent")
                }

                ColumnLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 8
                    anchors.rightMargin: 8
                    spacing: 0

                    // Путь от корня — так совпадение видно и без открытия файла.
                    Label {
                        Layout.fillWidth: true
                        Layout.topMargin: 3
                        text: rowItem.file + ":" + rowItem.line
                        color: rowItem.current ? Theme.textHover : Theme.textSecondary
                        font.pixelSize: 10
                        elide: Text.ElideMiddle
                    }

                    // Сама строка файла: моноширинный, обрезан по краю панели.
                    Label {
                        Layout.fillWidth: true
                        text: rowItem.text
                        color: rowItem.current ? Theme.textHover : Theme.text
                        font.family: Theme.monoFont
                        font.pixelSize: 11
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                    }
                }

                HoverHandler { id: rowHover }

                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.LeftButton
                    onClicked: {
                        results.currentIndex = rowItem.index
                        panel.activateRow(rowItem.index)
                    }
                }
            }

            // Пустой список после запроса: «ничего не найдено» уже сказано
            // в строке состояния, здесь только мягкое напоминание о клавишах.
            Text {
                anchors.centerIn: parent
                width: parent.width - 24
                visible: results.count === 0 && panel.searchModel
                         && panel.searchModel.query.trim().length > 0
                         && !panel.searchModel.searching
                text: qsTr("Попробуйте другой запрос или сузьте его до слова")
                color: Theme.textDim
                font.pixelSize: 11
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
            }
        }
    }

    // Подтверждение замены: до записи видно «до → после» и что останется
    // нетронутым. Ctrl+Z в редакторе пачку не откатит — для неё есть кнопка
    // «Отменить» в панели (журнал снимков в ApplicationController).
    AppDialog {
        id: replaceDialog
        title: qsTr("Заменить в найденном?")
        acceptText: qsTr("Заменить")
        cancelText: qsTr("Отмена")
        danger: true
        implicitWidth: 560
        implicitHeight: 460
        acceptEnabled: panel.previewRows.length > 0

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 12
            spacing: 8

            Label {
                Layout.fillWidth: true
                text: qsTr("%1 замен в %2 файлах. Файлы пишутся на диск: Ctrl+Z в редакторе "
                           + "это не откатит, но последнюю замену можно вернуть кнопкой "
                           + "«Отменить» в панели.")
                .arg(panel.previewTotal())
                .arg(panel.previewRows.length)
                color: Theme.textSecondary
                font.pixelSize: 11
                wrapMode: Text.WordWrap
            }

            AppListView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 6
                model: panel.previewRows
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: AppScrollBar { }

                delegate: Rectangle {
                    id: changeCard
                    required property var modelData
                    width: ListView.view ? ListView.view.width : 0
                    implicitHeight: cardColumn.implicitHeight + 14
                    radius: Theme.radius
                    color: Theme.panel
                    border.width: 1
                    border.color: Theme.border

                    ColumnLayout {
                        id: cardColumn
                        anchors.fill: parent
                        anchors.margins: 7
                        spacing: 2

                        Label {
                            Layout.fillWidth: true
                            text: changeCard.modelData.file + ":" + changeCard.modelData.line
                                  + " · " + qsTr("замен: %1").arg(changeCard.modelData.count)
                            color: Theme.textTertiary
                            font.pixelSize: 10
                            elide: Text.ElideMiddle
                        }

                        Label {
                            Layout.fillWidth: true
                            text: "- " + changeCard.modelData.before
                            color: Theme.deleted
                            font.family: Theme.monoFont
                            font.pixelSize: 11
                            elide: Text.ElideRight
                            textFormat: Text.PlainText
                        }

                        Label {
                            Layout.fillWidth: true
                            text: "+ " + changeCard.modelData.after
                            color: Theme.added
                            font.family: Theme.monoFont
                            font.pixelSize: 11
                            elide: Text.ElideRight
                            textFormat: Text.PlainText
                        }
                    }
                }
            }

            // Строки результата обрезаны лимитом панели: об этом честно сказано,
            // иначе «заменил во всём проекте» оказалось бы неправдой.
            Label {
                Layout.fillWidth: true
                visible: panel.searchModel && panel.searchModel.more
                text: qsTr("Показаны не все совпадения: заменятся только файлы из списка — "
                           + "сузьте запрос.")
                color: Theme.warning
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }

            Label {
                Layout.fillWidth: true
                visible: panel.previewSkipped.length > 0
                text: qsTr("Не будет тронуто: ") + panel.previewSkipped.join("; ")
                color: Theme.warning
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }
        }

        onAccepted: panel.applyReplace()
    }

    // Пауза набора: проход по дереву стоит секунды на холодном индексе.
    Timer {
        id: debounce
        interval: 250
        onTriggered: panel.runSearch()
    }

    // Перезапуск поиска по завершении прохода не нужен: модель делает это сама
    // для запроса, пришедшего во время поиска.
    Connections {
        target: panel.searchModel
        function onCountChanged() {
            if (results.currentIndex >= results.count)
                results.currentIndex = results.count > 0 ? results.count - 1 : -1
        }
    }
}
