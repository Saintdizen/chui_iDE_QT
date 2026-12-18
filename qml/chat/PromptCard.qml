pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Карточка вопроса ask_user: агент остановил шаг и ждёт решения.
// Пока ответа нет — вопрос, варианты кнопками и поле своего ответа; после —
// карточка показывает, что выбрал пользователь.
//
// Состояние приходит свойствами, а решение уходит сигналами: сама карточка
// ничего не знает ни о ChatController, ни о строке ленты (reuseItems, index).
// Поэтому её вёрстку можно поднять тестом без модели и без сети — см.
// TestPromptCard в tests/chui_tests.cpp.
Rectangle {
    id: card

    // Вопрос агента: текст и готовые варианты ответа (кнопки).
    property string question: ""
    property var options: []
    // Вопрос закрыт: ответили, пропустили или отменили ход.
    property bool answered: false
    property string answer: ""
    // Готовый остаток времени («осталось 14:59»). Пусто — таймаута нет.
    // Считает его модель: QML-таймер на строке с reuseItems переехал бы
    // на чужой вопрос.
    property string countdown: ""
    // Подпись шапки: у вопроса ask_user — «вопрос агента», у подтверждения
    // вызова — своя (см. ChatController::startApproval). Формат строки
    // один на оба случая: «… · ждёт ответа · 0:42».
    property string kindText: "вопрос агента"
    // Фокус в поле ответа при появлении карточки: ответ пишется с клавиатуры.
    // В тесте без окна выключается — фокус там ставить некуда.
    property bool autoFocus: true
    // Предел ширины варианта ответа — колонка карточки. Своё имя нужно
    // потому, что Flow из делегата Repeater не виден: прагма Bound не даёт
    // делегату чужих id, и ссылка на flow молча оставляла кнопку во всю
    // строку (длинная фраза уезжала за край карточки).
    readonly property real optionMaxWidth: promptColumn.width

    // Решение пользователя: текст (кнопка варианта или «Ответить») либо
    // «пропустить» (пустой ответ уходит модели как «пользователь не ответил»).
    signal chosen(string text)
    signal skipped()

    // Пустое поле не отправляется: для этого в карточке есть «Пропустить».
    function submit() {
        if (card.answered)
            return;
        const text = promptAnswerField.text.trim();
        if (text.length === 0)
            return;
        card.chosen(text);
        promptAnswerField.text = "";
    }

    function skip() {
        if (card.answered)
            return;
        card.skipped();
    }

    // Высота колонки плюс поля карточки сверху и снизу (2 × 8).
    implicitHeight: promptColumn.implicitHeight + 16
    // Карточка вопроса — та же плавающая форма, что композер под лентой:
    // фон окна, радиус попапа, тонкая обводка Theme.border и мягкая тень.
    // Отдельной подсветки ожидания нет: «ход стоит» видно по шапке и по
    // вариантам ответа, а форма карточки одна и до, и после ответа.
    color: Theme.background
    radius: Theme.popupRadius
    border.width: 1
    border.color: Theme.border

    // Тень: тёмный ореол на 2 px шире карточки — как у композера. Сверху
    // не добавляем: карточка стоит в ленте, а не парит над панелью.
    Rectangle {
        z: -1
        anchors.fill: parent
        anchors.margins: -2
        anchors.topMargin: 0
        radius: card.radius + 2
        color: Theme.shadow
    }
    // Карточка появилась (или делегат достался новому вопросу из reuseItems) —
    // фокус в поле.
    onVisibleChanged: if (visible && card.autoFocus && !card.answered)
                          Qt.callLater(promptAnswerField.forceActiveFocus)

    ColumnLayout {
        id: promptColumn
        anchors.fill: parent
        // Поля те же, что у композера (8): карточка вопроса стоит в ленте на
        // одной линии с остальными карточками, без лишней рамки внутри рамки.
        anchors.margins: 8
        spacing: 6

        // Шапка: вопрос — это пауза хода, и пока ответа нет, об этом стоит
        // сказать прямо. Остаток времени — из модели, рядом с признаком паузы.
        Label {
            objectName: "promptHeader"
            Layout.fillWidth: true
            text: card.answered
                  ? card.kindText
                  : (card.countdown.length > 0
                     ? card.kindText + " · ждёт ответа · " + card.countdown
                     : card.kindText + " · ждёт ответа")
            color: card.answered ? Theme.textTertiary : Theme.accent
            font.family: Theme.uiFont
            font.pixelSize: Theme.chatMetaFontSize
        }

        Label {
            objectName: "promptQuestion"
            Layout.fillWidth: true
            text: card.question
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: Theme.text
            font.family: Theme.uiFont
            font.pixelSize: Theme.chatFontSize
            lineHeight: 1.35
        }

        // Варианты: клик отвечает и продолжает шаг.
        Flow {
            objectName: "promptOptionsFlow"
            Layout.fillWidth: true
            spacing: 6
            visible: !card.answered

            Repeater {
                // Имя нужно тесту вёрстки: по нему он считает варианты и берёт
                // кнопки (см. TestPromptCard).
                objectName: "promptOptions"
                model: card.options
                delegate: AppButton {
                    // id нужен вложенному Shortcut: иначе его index/modelData
                    // остаются «неквалифицированным доступом» (qmllint).
                    id: optionButton
                    required property int index
                    required property var modelData
                    // Вариант — не форма: без обводки, а длинная фраза
                    // переносится по строкам, а не уезжает за край карточки.
                    outlined: false
                    wrapText: true
                    width: Math.min(implicitWidth, card.optionMaxWidth)
                    // Номер на кнопке — подсказка к Alt+1…6: ответ с клавиатуры,
                    // не целясь мышью в карточку.
                    text: (optionButton.index + 1) + ". " + String(optionButton.modelData)
                    onClicked: card.chosen(String(optionButton.modelData))

                    Shortcut {
                        sequence: "Alt+" + (optionButton.index + 1)
                        enabled: !card.answered
                        onActivated: card.chosen(String(optionButton.modelData))
                    }
                }
            }
        }

        // Свой ответ: многострочный — в ответе бывает список пунктов или
        // кусок кода. Enter — новая строка, Ctrl+Enter — отправить.
        ColumnLayout {
            objectName: "promptInputRow"
            Layout.fillWidth: true
            spacing: 6
            visible: !card.answered

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(
                    Math.max(promptAnswerField.contentHeight + 12,
                             promptAnswerField.font.pixelSize * 2),
                    promptAnswerField.font.pixelSize * 9)
                radius: Theme.radius
                color: Theme.surface
                border.width: 1
                border.color: promptAnswerField.activeFocus
                              ? Theme.accent : Theme.border

                ScrollView {
                    id: answerScroll
                    anchors.fill: parent
                    anchors.margins: 6
                    clip: true
                    ScrollBar.horizontal: AppScrollBar { policy: ScrollBar.AlwaysOff }
                    // Место полосы — сами: у ScrollView внутри свой Flickable,
                    // и якоря полосе он не ставит (см. AppScrollBar).
                    ScrollBar.vertical: AppScrollBar {
                        parent: answerScroll
                        x: answerScroll.mirrored ? 0 : answerScroll.width - width
                        y: answerScroll.topPadding
                        height: answerScroll.availableHeight
                    }

                    TextArea {
                        id: promptAnswerField
                        objectName: "promptAnswer"
                        width: parent.width
                        placeholderText: "свой ответ…  Ctrl+Enter — ответить"
                        placeholderTextColor: Theme.placeholderText
                        color: Theme.text
                        font.family: Theme.uiFont
                        font.pixelSize: Theme.chatFontSize
                        wrapMode: TextEdit.Wrap
                        padding: 0
                        background: null
                        selectByMouse: true
                        activeFocusOnTab: false
                        // Контекстное меню — своё, в стиле окна.
                        ContextMenu.menu: AppTextContextMenu { editor: promptAnswerField }

                        // Карточка вопроса появляется в ленте — фокус сразу
                        // в поле: ответ пишется с клавиатуры.
                        Component.onCompleted: if (card.autoFocus && !card.answered)
                                                   Qt.callLater(forceActiveFocus)

                        Keys.onPressed: function (event) {
                            if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
                                    && (event.modifiers & Qt.ControlModifier)) {
                                card.submit();
                                event.accepted = true;
                            }
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                AppButton {
                    objectName: "promptSubmit"
                    text: "Ответить"
                    primary: true
                    enabled: promptAnswerField.text.trim().length > 0
                    onClicked: card.submit()
                }

                AppButton {
                    objectName: "promptSkip"
                    text: "Пропустить"
                    onClicked: card.skip()
                }
            }
        }

        Label {
            objectName: "promptAnswerLabel"
            Layout.fillWidth: true
            visible: card.answered
            text: "→ " + (card.answer.length > 0 ? card.answer : "без ответа")
            wrapMode: Text.Wrap
            color: Theme.textSecondary
            font.family: Theme.uiFont
            font.pixelSize: Theme.chatSecondaryFontSize
        }
    }
}
