pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Карточка вызова инструмента в ленте: шапка «[✓/✗] [имя] [сводка] [время]»
// с ссылками и (если контроллер посчитал дифф) карточка правки под ней.
//
// Вёрстка ничего не знает ни о строке ленты (reuseItems, index), ни о
// ChatController: состояние приходит свойствами, решения уходят сигналами.
// Поэтому карточку поднимает тест без модели и без сети — как PromptCard
// (TestToolCallCard в tests/ChatUiTests.cpp).
Column {
    id: card

    // Шапка вызова: имя инструмента, сводка вывода, длительность и успех.
    // Имя, время и статус живут в модели строки, поэтому пересоздание
    // делегата ленты ничего не теряет.
    property string name: ""
    property string summary: ""
    property bool ok: true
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

    // Шапка: [✓/✗] [имя] [сводка] [время] [дифф] [перейти] [вернуть] [шеврон].
    Rectangle {
        id: toolCard
        width: parent.width
        // Высота шапки — рядок со сводкой плюс поля сверху и снизу.
        height: toolCardColumn.implicitHeight + 2 * Theme.chatCardPadding
        // Подложка #232326 на полотне ленты #1e1e1e почти сливается, поэтому
        // карточку держит кромка: обычная — тихий блик, на наведении — чуть
        // светлее (карточка щёлкает, и это видно до клика).
        color: headerMouse.containsMouse ? Theme.chatCardHover : Theme.chatCard
        topLeftRadius: Theme.chatCardRadius
        topRightRadius: Theme.chatCardRadius
        bottomLeftRadius: Theme.chatCardRadius
        bottomRightRadius: Theme.chatCardRadius
        // Ошибку инструмента не прячем и не красим в «предупреждение»:
        // это сбой, а не совет.
        border.width: 1
        border.color: card.ok ? Theme.chatCardBorder : Theme.red

        Behavior on color {
            ColorAnimation { duration: 120 }
        }

        Behavior on border.color {
            ColorAnimation { duration: 120 }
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
            anchors.leftMargin: Theme.chatCardPadding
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

                Label {
                    objectName: "toolCardStatus"
                    text: card.ok ? "✓" : "✗"
                    color: card.ok ? Theme.green : Theme.red
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.chatMetaFontSize
                    font.variableAxes: Theme.boldAxes
                }

                Label {
                    objectName: "toolCardName"
                    text: card.name.length > 0 ? card.name : "инструмент"
                    color: Theme.textSecondary
                    font.family: Theme.monoFont
                    font.pixelSize: Theme.chatMetaFontSize
                }

                Label {
                    objectName: "toolCardDuration"
                    visible: card.msText.length > 0
                    text: card.msText
                    color: Theme.textTertiary
                    font.family: Theme.uiFont
                    font.pixelSize: 10
                }

                // Дифф у самой карточки: тот же текст, что в панели «Правки хода»,
                // но рядом с сообщением, которое правило файл.
                Label {
                    objectName: "toolDiffToggle"
                    visible: card.undo.length > 0
                    text: card.diff.length > 0 ? "скрыть дифф" : "дифф"
                    color: diffMouse.containsMouse ? Theme.accent : Theme.textTertiary
                    font.family: Theme.uiFont
                    font.pixelSize: 10

                    MouseArea {
                        id: diffMouse
                        anchors.fill: parent
                        anchors.margins: -4
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: card.diffToggled()
                    }
                }

                // Куда ведёт вывод: первый «путь:строка» из него (search_text,
                // diagnostics, git_diff, шапка read_file). Переход делает Main:
                // у контроллера нет ни вкладок, ни редактора.
                Label {
                    objectName: "toolGoto"
                    visible: card.targets.length > 0
                    // Список может быть пустым: видимость не спасает от
                    // разыменования — текст считается всегда.
                    text: card.targets.length > 0
                          ? "перейти · " + card.targets[0].label
                          : ""
                    Layout.maximumWidth: 160
                    // Ссылка уступает сводке: в узкой колонке чата рядок не
                    // вмещает всё сразу, и без минимума сводка отбиралась до нуля —
                    // строка «где найдено» пропадала целиком, хотя она и есть
                    // главное в карточке поиска.
                    Layout.minimumWidth: 0
                    Layout.preferredWidth: 80
                    elide: Text.ElideMiddle
                    color: gotoMouse.containsMouse ? Theme.accent : Theme.textTertiary
                    font.family: Theme.uiFont
                    font.pixelSize: 10

                    MouseArea {
                        id: gotoMouse
                        anchors.fill: parent
                        anchors.margins: -4
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: card.gotoRequested(card.targets[0].path, card.targets[0].line)
                    }
                }

                // Откат правки: снимок прежнего текста сделан до записи
                // (ai/FileHistory). Видимость и путь — из модели: состояние строки
                // переживает reuseItems.
                Label {
                    objectName: "toolUndo"
                    visible: card.undo.length > 0
                    text: "вернуть как было"
                    color: undoMouse.containsMouse ? Theme.accent : Theme.textTertiary
                    font.family: Theme.uiFont
                    font.pixelSize: 10

                    MouseArea {
                        id: undoMouse
                        // Поле вокруг текста: попасть в строку высотой 10 px мышью
                        // нереально.
                        anchors.fill: parent
                        anchors.margins: -4
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: card.reverted()
                    }
                }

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

            // Сводка — своей строкой под шапкой, во всю ширину карточки. В
            // рядке ей оставалось 39 px, когда там же живут ссылки «дифф» и
            // «вернуть как было»: подпись «s.txt · возвращено как было · есть
            // ещё шаг назад» читалась как «s.txt-…». Своя строка — потому что
            // это то, что человек и читает в карточке; длинная сводка
            // (search_text: путь и строка, 401 px) обрезается многоточием, а не
            // растягивает карточку (видно сценарием CHUI_DEBUG_UI=chat-tools).
            Label {
                id: toolSummaryLabel
                objectName: "toolCardSummary"
                Layout.fillWidth: true
                visible: card.summary.length > 0
                text: card.summary
                elide: Text.ElideRight
                color: Theme.textTertiary
                font.family: Theme.uiFont
                font.pixelSize: Theme.chatMetaFontSize
            }
        }

        // Хитбокс — по всей карточке: клик по пустому месту шапки тоже
        // разворачивает вывод.
        MouseArea {
            id: headerMouse
            anchors.fill: parent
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
        border.width: 1
        border.color: Theme.border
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
