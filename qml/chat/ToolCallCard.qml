pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Карточка вызова инструмента в ленте: шапка «[значок] [имя] [время]» с
// кнопками-значками (перейти к файлу, дифф, откат) и (если контроллер посчитал
// дифф) карточка правки под ней.
//
// Вёрстка ничего не знает ни о строке ленты (reuseItems, index), ни о
// ChatController: состояние приходит свойствами, решения уходят сигналами.
// Поэтому карточку поднимает тест без модели и без сети — как PromptCard
// (TestToolCallCard в tests/ChatUiTests.cpp).
Column {
    id: card

    // Шапка вызова: имя инструмента, длительность и успех. Имя, время и статус
    // живут в модели строки, поэтому пересоздание делегата ленты ничего не
    // теряет.
    property string name: ""
    // Сводка вывода приходит из модели, но в карточке не рисуется: второй
    // строкой она повторяла имя и путь, а в шапке отбирала ширину у ссылок.
    // Свойство оставлено — по нему лента знает, что за вызов (тесты и
    // делегат FeedStepRow передают его как раньше).
    property string summary: ""
    property bool ok: true
    // Вызов ещё идёт: значок инструмента горит акцентом, как лампа
    // размышлений, — по одному признаку «работает сейчас» у обеих карточек.
    property bool pending: false
    // Левая ось карточки: шина исхода и светодиод на ней. В лестнице вызовов
    // (FeedStepRow) ось общая на весь шаг — её держит StepRail, а карточка
    // свою шину гасит, чтобы не рисовать вторую рядом.
    property bool rail: true
    // Готовая длительность («12 мс», «1,2 с»): формат один на всю ленту
    // (ChatPanel::formatMs), карточка его не пересчитывает и не дублирует.
    property string msText: ""
    // Путь файла, если вызов сохранил прежнюю версию (снимок FileHistory):
    // пока он есть, в шапке живут «вернуть как было» и «дифф».
    property string undo: ""
    // Текст открытого диффа этой правки: пусто — блока нет (считает
    // контроллер, см. toggleToolDiff: чтение файла и дифф на каждый пересчёт
    // вёрстки были бы дороги).
    property string diff: ""
    property bool expanded: false
    // Куда ведёт вывод: [{ path, line, label }]. Разбор «путь:строка» — в
    // контроллере (toolTargetsFor), не в вёрстке.
    property var targets: []

    // Решения уходят наружу: номер строки ленты знает делегат, карточка — нет.
    signal toggled()
    signal diffToggled()
    signal reverted()
    signal accepted()
    signal gotoRequested(string path, int line)

    spacing: 6

    // Шапка: [имя] [время] [дифф] [перейти] [вернуть] [шеврон]. Статус шага
    // несёт шина слева — отдельная галочка дублировала её и съедала ширину.
    Rectangle {
        id: toolCard
        width: parent.width
        // Высота шапки — рядок шапки плюс поля сверху и снизу.
        height: toolCardColumn.implicitHeight + 2 * Theme.chatCardPadding
        // Фон прозрачный: карточка живёт на полотне ленты и не отделяется от
        // него плашкой — её держат цветная шина исхода и подложка наведения.
        color: "transparent"
        // Обводки у карточек ленты нет: сбой показывает шина исхода.
        border.width: 0

        // Подложка наведения — под текстом карточки, а не под всей строкой:
        // от левого края она заезжала на шину и читалась кривой плашкой со
        // срезанным углом. Тот же отступ, что у текста шапки.
        Rectangle {
            objectName: "toolCardHover"
            anchors.fill: parent
            anchors.leftMargin: Theme.chatCardTextIndent
            radius: Theme.chatCardRadius
            color: headerMouse.containsMouse ? Theme.chatCardHover : "transparent"

            Behavior on color {
                ColorAnimation { duration: 120 }
            }
        }

        // Световая шина исхода по левому краю карточки: волосок цвета
        // светодиода. Сбой видно издалека, не читая шапку; на успехе шина
        // тихая и держит левую ось карточки в ленте.
        Rectangle {
            objectName: "toolCardRail"
            // Левая ось карточки: волосок не липнет к краю ленты.
            visible: card.rail
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.leftMargin: 1
            anchors.topMargin: 5
            anchors.bottomMargin: 5
            width: Theme.chatRailWidth
            radius: width / 2
            color: card.ok ? Theme.chatLedOk : Theme.chatLedFail
            opacity: 0.85

            // Светодиод на самой шине: точка на волоске, а не ещё один
            // столбец в шапке — шапка узкая, и лишние 6 px съедали ссылки
            // «дифф» и «вернуть как было». Шина не обрезает детей, поэтому
            // точка видна целиком.
            Rectangle {
                objectName: "toolCardLed"
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.top: parent.top
                width: 6
                height: 6
                radius: 3
                color: card.ok ? Theme.chatLedOk : Theme.chatLedFail
            }
        }

        ColumnLayout {
            id: toolCardColumn
            // Весь столбец выше хитбокса карточки (headerMouse лежит поверх
            // неё): иначе клик по «дифф» или «вернуть как было» разворачивал
            // бы карточку вместо действия — z рядка внутри столбца с
            // хитбоксом соседа уже не считается.
            z: 1
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            // Зазор до шины: текст не липнет к цветной полосе слева.
            anchors.leftMargin: Theme.chatCardTextIndent
            anchors.rightMargin: Theme.chatCardPadding
            anchors.topMargin: Theme.chatCardPadding
            spacing: 2

            RowLayout {
                id: toolHeaderRow
                // Имена для «глаз» (CHUI_DEBUG_UI=chat-tools): шапка карточки и её
                // части.
                objectName: "toolCardHeader"
                Layout.fillWidth: true
                spacing: 6

                // Значок инструмента слева от имени: свой знак у каждого
                // вызова. Цвет — как у лампы размышлений: приглушённый
                // третичный, пока вызов идёт — акцент. Имя инструмента
                // остаётся ярким, поэтому шапка читается сверху вниз.
                ToolIcon {
                    objectName: "toolCardIcon"
                    Layout.alignment: Qt.AlignVCenter
                    tool: card.name
                    tint: card.pending ? Theme.accent : Theme.textTertiary
                }

                Label {
                    objectName: "toolCardName"
                    text: card.name.length > 0 ? card.name : "инструмент"
                    color: Theme.text
                    font.family: Theme.monoFont
                    font.pixelSize: Theme.chatMetaFontSize
                    font.letterSpacing: Theme.chatMetaLetterSpacing
                }

                Label {
                    objectName: "toolCardDuration"
                    visible: card.msText.length > 0
                    text: card.msText
                    color: Theme.textTertiary
                    font.family: Theme.monoFont
                    font.pixelSize: 10
                    font.letterSpacing: Theme.chatMetaLetterSpacing
                }
                // Дифф у самой карточки: тот же текст, что в панели «Правки
                // хода», но рядом с сообщением, которое правило файл. Кнопки
                // шапки — значки с подсказкой: словами три действия не
                // влезают рядом с именем файла.
                FeedActionButton {
                    objectName: "toolDiffToggle"
                    Layout.alignment: Qt.AlignVCenter
                    visible: card.undo.length > 0
                    icon: "diff"
                    label: card.diff.length > 0 ? "скрыть дифф" : "дифф"
                    labelName: "toolDiffToggleLabel"
                    hint: card.diff.length > 0 ? "Скрыть дифф" : "Показать дифф"
                    onClicked: card.diffToggled()
                }

                // Куда ведёт вывод: первый «путь:строка» из него (search_text,
                // diagnostics, git_diff, шапка read_file). Переход делает Main:
                // у контроллера нет ни вкладок, ни редактора.
                FeedActionButton {
                    objectName: "toolGotoButton"
                    Layout.alignment: Qt.AlignVCenter
                    visible: card.targets.length > 0
                    icon: "goto"
                    label: "перейти"
                    labelName: "toolGotoAction"
                    // Имя файла:строка — хвостом самой кнопки, справа от
                    // стрелки: отдельной подписью оно висело между кнопками и
                    // съедало шапку. Только имя: полный путь в узкой ленте
                    // обрезался до «…:42», хвост режется по краю кнопки.
                    cap: card.targets.length > 0 ? card.targets[0].label : ""
                    capName: "toolGoto"
                    hint: "Перейти · " + (card.targets.length > 0 ? card.targets[0].label : "")
                    onClicked: {
                        if (card.targets.length > 0)
                            card.gotoRequested(card.targets[0].path, card.targets[0].line);
                    }
                }

                // Откат правки: снимок прежнего текста сделан до записи
                // (ai/FileHistory). Видимость и путь — из модели: состояние строки
                // переживает reuseItems.
                FeedActionButton {
                    objectName: "toolUndo"
                    Layout.alignment: Qt.AlignVCenter
                    visible: card.undo.length > 0
                    icon: "undo"
                    label: "вернуть как было"
                    labelName: "toolUndoLabel"
                    hint: "Вернуть как было"
                    onClicked: card.reverted()
                }

                // Растяжка: шеврон упирается в правый край карточки, как у
                // карточки размышлений, а не липнет к последней кнопке.
                Item { Layout.fillWidth: true }

                // Раскрытие показывает только значок: слово «подробнее»
                // дублировало то, что и так видно по повороту шеврона (тот же
                // значок, что в проводнике — Chevron).
                Chevron {
                    Layout.alignment: Qt.AlignVCenter
                    implicitWidth: 10
                    implicitHeight: 10
                    expanded: card.expanded
                    color: headerMouse.containsMouse ? Theme.accent : Theme.textTertiary
                }
            }
        }

        // Хитбокс — по карточке без левой рельсы: там шина шага, и клик по
        // ней карточку не разворачивает (так же у карточки размышлений).
        MouseArea {
            id: headerMouse
            anchors.fill: parent
            anchors.leftMargin: Theme.chatCardTextIndent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: card.toggled()
        }
    }

    // Дифф правки прямо в ленте: строки не пересказывают, а показывают —
    // здесь же рядом с карточкой шага, кнопки «оставить» и «вернуть как было»
    // относятся к этому файлу. Состояние — в модели (toolDiff): делегаты
    // переиспользуются, и локальный bool уехал бы на соседнее сообщение.
    Rectangle {
        id: toolDiffCard
        objectName: "toolDiffCard"
        width: parent.width
        visible: card.diff.length > 0
        height: visible ? diffColumn.implicitHeight + 2 * Theme.chatCardPadding : 0
        color: Theme.codeBlockBackground
        radius: Theme.chatCardRadius
        // Обводки у карточек ленты нет: форма держится заливкой.
        border.width: 0
        clip: true

        Column {
            id: diffColumn
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: Theme.chatCardPadding
            spacing: 2

            // Строки диффа разбираются по первому знаку, как в файле: «+» —
            // добавлено, «-» — убрано, «@@» — заголовок блока. Потолок строк —
            // у changedDiff, а высота карточки растёт вместе с ними.
            Repeater {
                // Имя для «глаз» и теста: по строке на Text диффа.
                objectName: "toolDiffLines"
                model: card.diff.split("\n")

                delegate: Text {
                    required property string modelData

                    width: diffColumn.width
                    text: modelData
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAnywhere
                    font.family: Theme.monoFont
                    font.pixelSize: Theme.chatMetaFontSize
                    color: modelData.charAt(0) === "+" ? Theme.green
                                                       : modelData.charAt(0) === "-" ? Theme.red
                                                                                     : modelData.charAt(0) === "@" ? Theme.textTertiary
                                                                                                                   : Theme.textDim
                }
            }

            Row {
                spacing: 6

                AppButton {
                    objectName: "toolDiffAccept"
                    text: qsTr("Оставить")
                    implicitHeight: 22
                    onClicked: card.accepted()
                }

                AppButton {
                    objectName: "toolDiffRevert"
                    text: qsTr("Вернуть как было")
                    implicitHeight: 22
                    danger: true
                    onClicked: card.reverted()
                }
            }
        }
    }
}
