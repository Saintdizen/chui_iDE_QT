pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import ChuiIde

// Поле ввода композера: растёт от одной строки до десяти, дальше — вертикальный
// скролл, и само разбирает клавиши — Enter/Shift+Enter, стрелки и Esc для
// подсказок «/» и «@», Ctrl+V с файлом в буфере.
//
// Вёрстка не знает ни панели, ни ChatController: набранный текст — alias,
// решения уходят сигналами (как у MessageBody и ToolCallCard), поэтому поле
// поднимает тест без панели и без сети (TestComposerInput).
ScrollView {
    id: field

    // Текст и каретка — alias: панель пишет их сама (подстановка вопроса
    // «Спросить об этом», правка вопроса, выбор подсказки) и читает из них же
    // токен «/…»/«@…». Фокус — тот же alias, чтобы панель могла его отдать.
    property alias text: input.text
    property alias cursorPosition: input.cursorPosition
    property alias inputFocus: input.focus
    readonly property alias inputActiveFocus: input.activeFocus

    // Открытые подсказки забирают стрелки, Enter и Esc.
    property bool suggestOpen: false
    property var suggestItems: []
    property int suggestIndex: 0
    // В буфере обмена файл или картинка: Ctrl+V тогда вложение, а не текст.
    property bool clipboardHasAttachment: false

    signal submitted()
    // Выбор подсказки: список вариантов живёт у владельца, поле только говорит,
    // какой номер выбран (клавиатура и мышь не должны расходиться).
    signal suggestionApplied(int index)
    // Стрелки меняют выбор: границы списка знает владелец, не поле.
    signal suggestionMoved(int delta)
    signal suggestionsDismissed()
    signal attachFromClipboardRequested()
    // Текст или каретка поменялись при фокусе — владелец пересчитает «/» и «@».
    signal suggestionsRefreshRequested()

    function focusInput() {
        input.forceActiveFocus();
    }

    // Своё контекстное меню (AppTextContextMenu) открывает панель по своей
    // команде — из редактора или из палитры.
    function openContextMenu() {
        inputMenu.popup(input, 8, input.height);
    }

    // Пустая строка в простое — лишняя высота под курсором, а больше десяти
    // строк композер не должен съедать у ленты.
    readonly property int lineHeight: Math.ceil(input.font.pixelSize * 1.45)
    implicitHeight: Math.min(Math.max(input.contentHeight, lineHeight), lineHeight * 10)
    clip: true
    // Горизонтали композер не прокручивает — строки переносятся. Полосы —
    // AppScrollBar: у ScrollView вложенный Flickable, и якоря полосе он не ставит,
    // поэтому место полосы считаем сами, как в Basic/ScrollView.qml.
    ScrollBar.horizontal: AppScrollBar { policy: ScrollBar.AlwaysOff }
    ScrollBar.vertical: AppScrollBar {
        parent: field
        x: field.mirrored ? 0 : field.width - width
        y: field.topPadding
        height: field.availableHeight
    }

    TextArea {
        id: input
        objectName: "chatInput"
        // Контекстное меню — своё, в стиле окна: штатное базового стиля
        // открывается системным попапом.
        ContextMenu.menu: AppTextContextMenu {
            id: inputMenu
            editor: input
        }
        // Tab из редактора не должен уводить клавиатуру в чат: в композер
        // попадают только кликом.
        activeFocusOnTab: false
        width: parent.width
        color: Theme.text
        font.family: Theme.uiFont
        font.pixelSize: 13
        wrapMode: TextEdit.Wrap
        padding: 0
        background: null
        selectByMouse: true

        // Подсказка набирается мельче вводимого текста: это справка, а не
        // вопрос, и так она помещается в строку целиком.
        Text {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            visible: input.text.length === 0
            text: "Спросите про код… Enter — отправить, "
                  + "Shift+Enter — новая строка"
            color: Theme.placeholderText
            font.family: Theme.uiFont
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }

        Keys.onPressed: function (event) {
            // Открытые подсказки забирают стрелки, Enter и Esc.
            if (field.suggestOpen) {
                if (event.key === Qt.Key_Down) {
                    field.suggestionMoved(1);
                    event.accepted = true;
                    return;
                }
                if (event.key === Qt.Key_Up) {
                    field.suggestionMoved(-1);
                    event.accepted = true;
                    return;
                }
                if (event.key === Qt.Key_Escape) {
                    field.suggestionsDismissed();
                    event.accepted = true;
                    return;
                }
                if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                        || event.key === Qt.Key_Tab) {
                    if (!(event.modifiers & Qt.ShiftModifier)) {
                        field.suggestionApplied(field.suggestIndex);
                        event.accepted = true;
                        return;
                    }
                }
            }

            // Ctrl+V, когда в буфере файл или картинка, — это вложение, а не
            // текст: картинку вставить в поле нечем, а путь файла — не вопрос.
            // Текстовую вставку не трогаем, она остаётся за TextArea.
            //
            // Alt — признак «нужен текст»: браузерное «копировать картинку»
            // кладёт в буфер и текст, и без обходного пути (Ctrl+Alt+V) его
            // не вставить. QML сам такую комбинацию не обрабатывает, поэтому
            // вставляем вручную, а не пропускаем событие дальше.
            if (event.key === Qt.Key_V
                    && (event.modifiers & Qt.ControlModifier)) {
                if (event.modifiers & Qt.AltModifier) {
                    input.paste();
                    event.accepted = true;
                    return;
                }
                if (!(event.modifiers & Qt.ShiftModifier)
                        && field.clipboardHasAttachment) {
                    field.attachFromClipboardRequested();
                    event.accepted = true;
                    return;
                }
            }

            if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                // Enter — отправить, Shift+Enter — новая строка.
                if (event.modifiers & Qt.ShiftModifier)
                    return;
                // Ctrl+Enter — тоже новая строка: привычка из чатов, где Enter
                // отправляет. TextArea такую комбинацию сам не обрабатывает —
                // вставляем.
                if (event.modifiers & Qt.ControlModifier) {
                    input.insert(input.cursorPosition, "\n");
                    event.accepted = true;
                    return;
                }
                field.submitted();
                event.accepted = true;
            }
        }

        onTextChanged: if (activeFocus) field.suggestionsRefreshRequested()
        onCursorPositionChanged: if (activeFocus) field.suggestionsRefreshRequested()
    }
}
