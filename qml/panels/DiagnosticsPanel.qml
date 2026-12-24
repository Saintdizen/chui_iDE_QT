pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Нижняя панель рабочей области — «Проблемы»: диагностика языковых серверов
// (LspClient → LspManager → DiagnosticsModel), разложенная деревом
// «папка → файл → строка» (DiagnosticsGroupsModel). Enter и двойной клик
// открывают файл на этой строке, Ctrl+C и меню копируют строку.
Island {
    id: panel

    // Строки показа приходят из контроллера (controller.diagnosticGroups).
    property var model: null

    // Текст фильтра живёт здесь, а не в поле шапки: шапка — отдельный
    // Component, её id наружу не видны. Состояние не сохраняется: панель —
    // не настройка, а взгляд на текущий список.
    property string filterText: ""

    // Закрыли панель — фильтр не переживает закрытие: следующий взгляд должен
    // начинаться с полного списка, а не с забытого «фильтр».
    onVisibleChanged: if (!visible && filterText.length > 0) clearFilter()

    // Ссылка на поле фильтра из шапки: Ctrl+F должен ставить туда фокус.
    property var filterFieldRef: null

    // Быстрые правки к строке: панель только просит и показывает, а
    // спрашивает и применяет контроллер (сигналы ниже). Так панель не знает
    // про LSP: правки приходят тем же путём, что у агента.
    property var codeActions: []
    property string codeActionsNote: ""

    signal closeRequested()
    // Переход по строке: путь абсолютный, строка — из LSP (с нуля).
    signal activated(string path, int line)
    // Номер плоской строки: у контроллера и у F8 адрес проблемы один и тот же.
    signal codeActionsRequested(int row)
    signal codeActionChosen(int index)
    // «Спросить об этом»: путь, строка и готовая подпись диагностики едут
    // в чат (TASKS.md, «Чат»). Связывает их Main — панель с чатом не знакома.
    signal askRequested(string path, int line, string diagnostic)
    // «Править в буфере»: проблемы одним правимым буфером (MultiBuffer).
    // Собирает его контроллер — панель про него не знает.
    signal multiBufferRequested()

    backgroundColor: Theme.islandBg
    headerVisible: true
    headerSeparator: false

    // ── строки модели ─────────────────────────────────────────────────────
    // Вид строки: 0 — папка, 1 — файл, 2 — проблема. Заголовки нужны только
    // для чтения списка: переходить и править по ним нечего.
    readonly property int folderKind: 0
    readonly property int problemKind: 2

    function rowInfo(row) {
        if (!model || row < 0 || row >= model.count)
            return null
        return model.rowInfo(row)
    }

    function isProblem(row) {
        const info = rowInfo(row)
        return info !== null && info.kind === problemKind
    }

    function activateRow(row) {
        if (!isProblem(row))
            return
        const info = model.rowInfo(row)
        panel.activated(info.path, info.line)
    }

    // Выбор строки — один на мышь и клавиатуру: номер проблемы живёт в плоской
    // модели (по нему ходит F8 из Main.qml), а список панели его только
    // показывает. Без этого F8 после клика мышью начинал бы с прежней строки.
    function selectRow(row) {
        list.currentIndex = row
        if (isProblem(row))
            model.setCurrentProblem(model.rowInfo(row).problemRow)
    }

    // Стрелки водят по проблемам, а не по заголовкам: Enter на заголовке
    // ничего не делает, и останавливаться на нём незачем. Из «ничего не
    // выбрано» шаг встаёт на край — туда, куда идём.
    function stepSelection(step) {
        if (!model || model.count === 0)
            return
        let row = list.currentIndex
        if (row < 0)
            row = step > 0 ? -1 : model.count
        do {
            row += step
        } while (row >= 0 && row < model.count && !isProblem(row))
        if (row < 0 || row >= model.count)
            return
        selectRow(row)
        list.positionViewAtIndex(row, ListView.Contain)
    }

    // Строка показа, в которой стоит выбранная проблема: после прихода новой
    // диагностики и после фильтра она переезжает, а номер проблемы — нет.
    function currentViewRow() {
        return model ? model.viewRowForProblem(model.currentProblem) : -1
    }

    function followCurrent() {
        const row = currentViewRow()
        list.currentIndex = row
        if (row >= 0)
            list.positionViewAtIndex(row, ListView.Contain)
    }

    function applyFilter(text) {
        filterText = text
        if (model)
            model.filter = text
    }

    function clearFilter() {
        applyFilter("")
    }

    function focusFilter() {
        if (filterFieldRef)
            filterFieldRef.forceActiveFocus()
    }

    // Меню правок открывается у своей строки: у курсора мыши его не видно,
    // если позже список пришёл на строку, выбранную стрелками.
    function rowAnchorY(row) {
        const item = list.itemAtIndex(row)
        return item ? item.mapToItem(panel, 0, item.height).y : 4
    }

    function requestFixes(row) {
        const info = rowInfo(row)
        if (info === null || info.kind !== problemKind)
            return
        list.currentIndex = row
        codeActionsRequested(info.problemRow)
        // Меню открывается сразу и дописывается ответом: ждать сервер молча
        // (правки приходят сигналом) значит повесить панель без объяснения.
        fixesMenu.x = 12
        fixesMenu.y = Math.max(4, Math.min(panel.height - 60, rowAnchorY(row)))
        fixesMenu.open()
    }

    // «Копировать»: в буфер едет «путь:строка:колонка: текст (сервер)» —
    // такую строку понимают терминал и вставка в чат. Пустой текст в буфер
    // не пишем: ClipboardHelper на этом честно отказывает.
    function copyRow(row) {
        if (!model || !isProblem(row))
            return false
        return ClipboardHelper.setText(model.problemText(row))
    }

    function copyAll() {
        if (!model)
            return false
        return ClipboardHelper.setText(model.allProblemsText())
    }

    // Строка «Проблем» — в вопрос к ассистенту. Тяжесть и источник едут вместе
    // с текстом: «ошибка (clangd): …» говорит модели больше, чем голый текст,
    // а строка — с единицы (LSP считает с нуля).
    function askRow(row) {
        const info = rowInfo(row)
        if (info === null || info.kind !== problemKind)
            return
        const kind = info.severity === 1 ? "ошибка"
                                         : info.severity === 2 ? "предупреждение" : "замечание"
        const source = info.source ? " (" + info.source + ")" : ""
        askRequested(info.path, info.line + 1, kind + source + ": " + info.message)
    }

    // Подпись шапки: счётчики — по видимым строкам, а сколько всего, панель
    // говорит отдельно, когда фильтр что-то отсеял.
    function summaryText() {
        if (!model)
            return ""
        let text = qsTr("%1 ошибок · %2 предупреждений")
        .arg(model.errorCount).arg(model.warningCount)
        if (filterText.length > 0)
            text += " · " + qsTr("видно %1 из %2").arg(model.problems).arg(model.totalProblems)
        return text
    }

    component HeaderButton: Item {
        id: headerButton

        property string glyph: ""
        property string tip: ""
        signal clicked()

        implicitWidth: 22
        implicitHeight: 20

        Rectangle {
            anchors.fill: parent
            radius: Theme.radius
            color: headerHover.hovered ? Theme.control : "transparent"
        }
        Text {
            anchors.centerIn: parent
            text: headerButton.glyph
            color: headerHover.hovered ? Theme.text : Theme.textDim
            font.pixelSize: 12
        }
        HoverHandler { id: headerHover }
        TapHandler { onTapped: headerButton.clicked() }

        ToolTip.visible: headerHover.hovered && headerButton.tip.length > 0
        ToolTip.text: headerButton.tip
        ToolTip.delay: 600
    }

    titleBar: Component {
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 10
            anchors.rightMargin: 4
            spacing: 6

            Text {
                text: qsTr("Проблемы")
                color: Theme.textDim
                font.pixelSize: 11
                font.variableAxes: Theme.boldAxes
                verticalAlignment: Text.AlignVCenter
            }
            Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                // Счётчики вместо «сколько всего»: ошибки и предупреждения
                // различаются цветом и числом, как в строке состояния.
                text: panel.summaryText()
                color: Theme.textTertiary
                font.pixelSize: 11
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
            }

            // Фильтр по тексту строки — как в панели поиска по проекту, только
            // без сохранения: это взгляд на список, а не настройка.
            AppTextField {
                id: filterField
                Layout.preferredWidth: 150
                Layout.maximumWidth: 220
                Layout.preferredHeight: 20
                Layout.alignment: Qt.AlignVCenter
                font.pixelSize: 11
                leftPadding: 6
                rightPadding: 6
                placeholderText: qsTr("фильтр")
                text: panel.filterText
                onTextChanged: if (text !== panel.filterText) panel.applyFilter(text)
                // Esc в поле возвращает клавиатуру списку, а не закрывает
                // панель: закрытие — это Esc в списке, и путать их нельзя.
                Keys.onPressed: (event) => {
                    if (event.key === Qt.Key_Escape) {
                        if (panel.filterText.length > 0)
                            panel.clearFilter()
                        Qt.callLater(() => panel.focusList())
                        event.accepted = true
                    }
                }

                ToolTip.visible: hovered && text.length === 0
                ToolTip.text: qsTr("Фильтр по тексту, пути и серверу (Ctrl+F)")
                ToolTip.delay: 600

                Component.onCompleted: panel.filterFieldRef = filterField
                Component.onDestruction: {
                    if (panel.filterFieldRef === filterField)
                        panel.filterFieldRef = null
                }
            }

            HeaderButton {
                objectName: "problemsToBuffer"
                glyph: "✎"
                tip: qsTr("Править в буфере (Ctrl+S запишет в файлы)")
                onClicked: panel.multiBufferRequested()
            }

            HeaderButton {
                glyph: "✕"
                tip: qsTr("Скрыть панель (Ctrl+Shift+M)")
                onClicked: panel.closeRequested()
            }
        }
    }

    // Фокус — у списка: стрелки и Enter должны работать сразу после открытия
    // панели, без клика мышью.
    function focusList() {
        list.forceActiveFocus()
    }

    AppListView {
        id: list
        anchors.fill: parent
        anchors.margins: 4
        clip: true
        focus: true
        model: panel.model
        currentIndex: -1
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: AppScrollBar { }

        delegate: Item {
            id: rowItem
            width: list.width
            // Заголовок — одна строка, проблема — выше: в ней есть сообщение.
            height: rowItem.kind === panel.problemKind ? 30 : 22

            required property int index
            required property int kind
            required property int problemRow
            required property int depth
            required property string label
            required property string file
            required property int line
            required property int severity
            required property string message
            required property string source
            required property int problems
            required property int errors
            required property int warnings

            readonly property bool current: ListView.isCurrentItem
            readonly property bool problem: kind === panel.problemKind
            // Вложенность видно по отступу: папка → файл → строка.
            readonly property int indent: 8 + depth * 10
            // 1 — ошибка (красный), 2 — предупреждение (жёлтый), остальное — инфо.
            readonly property color severityColor: severity === 1 ? Theme.textError
                                                                  : severity === 2 ? Theme.warning
                                                                                   : Theme.info

            Rectangle {
                anchors.fill: parent
                anchors.topMargin: 1
                anchors.bottomMargin: 1
                anchors.leftMargin: 2
                anchors.rightMargin: 2
                radius: Theme.radius
                color: rowItem.current ? Theme.selection
                                       : (rowHover.hovered ? Theme.hover : "transparent")
            }

            // Заголовок папки или файла: сколько под ним проблем и каких.
            // Считает их модель, а не делегат: у неё уже есть суммы по ветке.
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: rowItem.indent
                anchors.rightMargin: 8
                spacing: 8
                visible: !rowItem.problem

                Text {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: rowItem.label
                    // Папка — путь от корня, файл — имя: путь папки виден
                    // строкой выше, а имя файла повторять незачем.
                    color: rowItem.kind === panel.folderKind ? Theme.textSecondary : Theme.text
                    font.pixelSize: 11
                    font.variableAxes: rowItem.kind === panel.folderKind ? Theme.boldAxes : Theme.textAxes
                    elide: Text.ElideMiddle
                }

                Text {
                    text: rowItem.errors > 0 ? "⛔ " + rowItem.errors : ""
                    color: Theme.textError
                    font.pixelSize: 10
                }

                Text {
                    text: rowItem.warnings > 0 ? "⚠ " + rowItem.warnings : ""
                    color: Theme.warning
                    font.pixelSize: 10
                }
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: rowItem.indent
                anchors.rightMargin: 8
                spacing: 8
                visible: rowItem.problem

                // Точка-маркер: цвет — тяжесть, читается без чтения текста.
                Rectangle {
                    Layout.preferredWidth: 6
                    Layout.preferredHeight: 6
                    radius: width / 2
                    color: rowItem.severityColor
                }

                // Под заголовком файла имя файла уже сказано — здесь только
                // номер строки (LSP считает с нуля, поэтому +1).
                Text {
                    Layout.preferredWidth: 40
                    text: rowItem.line + 1
                    color: Theme.textDim
                    font.pixelSize: 10
                    horizontalAlignment: Text.AlignRight
                }

                Text {
                    Layout.fillWidth: true
                    text: rowItem.message
                    color: Theme.text
                    font.pixelSize: 11
                    elide: Text.ElideRight
                }

                Text {
                    text: rowItem.source
                    color: Theme.textDim
                    font.pixelSize: 10
                }
            }

            HoverHandler { id: rowHover }

            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                onClicked: (mouse) => {
                    // Правая кнопка — быстрые правки к этой строке: ошибка без
                    // готовой правки видна в панели, а чинят её в редакторе.
                    if (mouse.button === Qt.RightButton) {
                        if (rowItem.problem)
                            panel.requestFixes(rowItem.index)
                        return
                    }
                    panel.selectRow(rowItem.index)
                }
                onDoubleClicked: panel.activateRow(rowItem.index)
            }
        }

        // Пусто по-разному: «серверы молчат» и «фильтр всё отсеял» — разные
        // новости, и вторая требует другого действия.
        Text {
            anchors.centerIn: parent
            width: parent.width - 24
            visible: list.count === 0 && (!panel.model || panel.model.totalProblems === 0)
            text: qsTr("Проблем нет: серверы молчат или для этих файлов их нет")
            color: Theme.textDim
            font.pixelSize: 11
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
        }

        Text {
            anchors.centerIn: parent
            width: parent.width - 24
            visible: list.count === 0 && panel.model && panel.model.totalProblems > 0
            text: qsTr("Под фильтр ничего не подошло — Esc очищает поле")
            color: Theme.textDim
            font.pixelSize: 11
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
        }

        // Клавиатура: стрелки водят по проблемам, Enter открывает строку,
        // Ctrl+. спрашивает быстрые правки, Ctrl+C копирует, Ctrl+F — в фильтр.
        Keys.onPressed: (event) => {
            if (event.key === Qt.Key_Escape) {
                // Esc с непустым фильтром сначала снимает фильтр: закрыть
                // панель всегда успеется, а вернуть список — нет.
                if (panel.filterText.length > 0) {
                    panel.clearFilter()
                } else {
                    panel.closeRequested()
                }
                event.accepted = true
            } else if (event.key === Qt.Key_Down) {
                panel.stepSelection(1)
                event.accepted = true
            } else if (event.key === Qt.Key_Up) {
                panel.stepSelection(-1)
                event.accepted = true
            } else if (event.key === Qt.Key_C && (event.modifiers & Qt.ControlModifier)) {
                panel.copyRow(list.currentIndex)
                event.accepted = true
            } else if (event.key === Qt.Key_F && (event.modifiers & Qt.ControlModifier)) {
                panel.focusFilter()
                event.accepted = true
            } else if (event.key === Qt.Key_Period && (event.modifiers & Qt.ControlModifier)) {
                // Ctrl+. — как быстрая правка в IDE: то же меню без мыши.
                panel.requestFixes(list.currentIndex)
                event.accepted = true
            } else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
                       && (event.modifiers & Qt.ControlModifier)) {
                // Ctrl+Enter — тот же вопрос к ассистенту, без мыши.
                panel.askRow(list.currentIndex)
                event.accepted = true
            } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                panel.activateRow(list.currentIndex)
                event.accepted = true
            }
        }
    }

    // F8/Shift+F8 жмут в Main.qml: шаг считает модель, а панель только встаёт
    // на ту же строку. Сброс строк (новая диагностика, фильтр) переставляет
    // её, поэтому номер показа пересчитывается заново.
    Connections {
        target: panel.model
        function onCurrentProblemChanged() {
            panel.followCurrent()
        }
        function onModelReset() {
            list.currentIndex = panel.currentViewRow()
        }
    }

    // Меню быстрых правок. Открывается сразу и дописывается ответом сервера:
    // список приходит сигналом, поэтому пустое меню говорит «спрашиваем»,
    // а не «правок нет» — это разные вещи.
    Popup {
        id: fixesMenu
        parent: panel
        width: 280
        padding: 4

        background: Rectangle {
            color: Theme.popup
            radius: Theme.radius
            border.width: 1
            border.color: Theme.border
        }

        contentItem: Column {
            spacing: 1

            // Первым пунктом — не быстрая правка, а вопрос к ассистенту: он
            // есть всегда, даже когда правок сервер не предложил.
            Rectangle {
                id: askItem
                width: fixesMenu.width - 8
                height: 24
                radius: Theme.radius
                color: askHover.hovered ? Theme.control : "transparent"

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    x: 8
                    width: parent.width - 16
                    text: qsTr("Спросить об этом")
                    elide: Text.ElideRight
                    color: Theme.textSecondary
                    font.pixelSize: 11
                }

                HoverHandler { id: askHover }

                TapHandler {
                    onTapped: {
                        panel.askRow(list.currentIndex)
                        fixesMenu.close()
                    }
                }
            }

            Repeater {
                model: panel.codeActions

                delegate: Rectangle {
                    id: fixItem
                    required property var modelData

                    width: fixesMenu.width - 8
                    height: 24
                    radius: Theme.radius
                    // Недоступное действие сервер пометил сам: причина уже
                    // в списке, и цвет отличает его от рабочего.
                    readonly property bool usable: !modelData.disabled
                    color: (fixHover.hovered && fixItem.usable) ? Theme.control : "transparent"

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        x: 8
                        width: parent.width - 16
                        text: String(fixItem.modelData.title)
                        elide: Text.ElideRight
                        color: fixItem.usable ? Theme.textSecondary : Theme.textDisabled
                        font.pixelSize: 11
                    }

                    HoverHandler { id: fixHover }

                    TapHandler {
                        enabled: fixItem.usable
                        onTapped: {
                            panel.codeActionChosen(fixItem.modelData.index)
                            fixesMenu.close()
                        }
                    }
                }
            }

            Text {
                visible: panel.codeActions.length === 0
                x: 8
                width: fixesMenu.width - 16
                text: panel.codeActionsNote.length > 0
                      ? panel.codeActionsNote
                      : qsTr("спрашиваем сервер…")
                color: Theme.textDim
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }

            // Копирование — в том же меню, что и правки: строка нужна и для
            // вставки в чат, и для «сюда посмотри» в терминале.
            Rectangle {
                width: fixesMenu.width - 8
                height: 1
                color: Theme.border
            }

            Rectangle {
                id: copyItem
                width: fixesMenu.width - 8
                height: 24
                radius: Theme.radius
                color: copyHover.hovered ? Theme.control : "transparent"

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    x: 8
                    width: parent.width - 16
                    text: qsTr("Копировать (Ctrl+C)")
                    elide: Text.ElideRight
                    color: Theme.textSecondary
                    font.pixelSize: 11
                }

                HoverHandler { id: copyHover }

                TapHandler {
                    onTapped: {
                        panel.copyRow(list.currentIndex)
                        fixesMenu.close()
                    }
                }
            }

            Rectangle {
                id: copyAllItem
                width: fixesMenu.width - 8
                height: 24
                radius: Theme.radius
                color: copyAllHover.hovered ? Theme.control : "transparent"

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    x: 8
                    width: parent.width - 16
                    text: qsTr("Копировать все видимые")
                    elide: Text.ElideRight
                    color: Theme.textSecondary
                    font.pixelSize: 11
                }

                HoverHandler { id: copyAllHover }

                TapHandler {
                    onTapped: {
                        panel.copyAll()
                        fixesMenu.close()
                    }
                }
            }
        }
    }
}
