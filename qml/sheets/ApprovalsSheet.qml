pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// «Правила подтверждений» (TASKS.md, P6): по ним вызов агента в режиме «По
// одному вызову» проходит без карточки.
//
// Список — то, что уже одобрено: сверху правила этой сессии (живут до
// закрытия окна), ниже — «всегда» (ai.ini, переживают перезапуск). Любое
// можно снять той же кнопкой — следующий такой вызов снова спросит.
//
// Форма снизу добавляет правило руками: инструмент, вид совпадения (точно,
// префикс, регулярка по всей строке, хост, файл или папка, любой вызов) и
// значение. Разбор и сверка — в ai/ApprovalRules, окно только показывает.
AppDialog {
    id: sheet

    objectName: "approvalsSheet"
    title: qsTr("Правила подтверждений")
    acceptText: qsTr("Закрыть")
    showCancel: false
    // Ширина считается от формы добавления: три списка и поле значения
    // должны оставлять полю его подсказку целиком (самая длинная — «команда,
    // путь или адрес целиком», ≈204 px при 12 px шрифта). При 780 поле
    // получало 202 px и подсказка обрезалась на две буквы — а placeholderText
    // в Qt обрезается без эллипсиса.
    implicitWidth: 820
    implicitHeight: 560

    // Контроллер чата (синглтон QML) свойством — как у остальных окон, чтобы
    // лист можно было поднять с подменённым контроллером.
    property var chat: ChatController

    // Черновик новой строки формы.
    property string scopeKey: "session"
    property string toolKey: "run_command"
    property string kindKey: "prefix"
    property string newValue: ""
    property string errorText: ""

    readonly property var rules: sheet.chat ? sheet.chat.approvalRules : []

    // Правило, у которого поле значения не нужно: «любой вызов» инструмента.
    readonly property bool valueNeeded: sheet.kindKey !== "tool"

    function syncBoxes() {
        const toolIndex = toolBox.indexOfValue(sheet.toolKey)
        if (toolIndex >= 0)
            toolBox.currentIndex = toolIndex
        const kindIndex = kindBox.indexOfValue(sheet.kindKey)
        if (kindIndex >= 0)
            kindBox.currentIndex = kindIndex
        scopeBox.currentIndex = sheet.scopeKey === "always" ? 1 : 0
    }

    function submitRule() {
        sheet.errorText = ""
        if (!sheet.chat)
            return
        const error = sheet.chat.addApprovalRule(sheet.scopeKey, sheet.toolKey,
                                                 sheet.kindKey, sheet.newValue)
        if (error.length > 0) {
            sheet.errorText = error
            return
        }
        sheet.newValue = ""
        valueField.text = ""
    }

    onOpened: {
        sheet.errorText = ""
        sheet.syncBoxes()
    }

    // Выпадающий список в стиле окна: у всех трёх один вид.
    component ChoiceBox: ComboBox {
        id: box

        property var options: []
        model: box.options
        textRole: "title"
        valueRole: "key"
        implicitHeight: 24
        font.pixelSize: 12

        background: Rectangle {
            radius: Theme.radius
            color: Theme.surface
            border.width: 1
            border.color: box.activeFocus ? Theme.accent
                                          : box.hovered ? Theme.borderHover : Theme.border
        }

        contentItem: Label {
            leftPadding: 10
            text: box.displayText
            color: Theme.text
            font.pixelSize: 12
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }

        indicator: Label {
            x: box.width - 22
            y: (box.height - height) / 2
            text: "⌄"
            color: Theme.textTertiary
            font.pixelSize: 12
        }

        popup: Popup {
            y: box.height + 2
            width: box.width
            padding: 1
            contentItem: ListView {
                clip: true
                implicitHeight: contentHeight
                model: box.popup.visible ? box.delegateModel : null
                currentIndex: box.highlightedIndex
            }
            background: Rectangle {
                radius: Theme.radius
                color: Theme.panel
                border.color: Theme.border
            }
        }

        delegate: ItemDelegate {
            id: choiceRow
            required property var modelData
            required property int index

            width: box.width
            height: 26
            contentItem: Label {
                leftPadding: 8
                text: choiceRow.modelData.title
                color: Theme.text
                font.pixelSize: 12
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                color: choiceRow.highlighted ? Theme.controlHover : "transparent"
            }
            onClicked: {
                box.currentIndex = choiceRow.index
                box.popup.close()
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 10

        Label {
            Layout.fillWidth: true
            text: qsTr("В режиме «По одному вызову» вызов проходит без вопроса, если подходит под правило. "
                       + "«В этой сессии» живут до закрытия окна, «всегда» — в ai.ini.")
            color: Theme.textTertiary
            font.pixelSize: 11
            wrapMode: Text.Wrap
        }

        // —— Список правил ——
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: Theme.radius
            color: Theme.panel
            border.width: 1
            border.color: Theme.border
            clip: true

            ListView {
                id: ruleList
                objectName: "approvalRuleList"
                anchors.fill: parent
                anchors.margins: 6
                model: sheet.rules
                clip: true
                spacing: 2
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: AppScrollBar { }

                delegate: Rectangle {
                    id: ruleRow
                    required property var modelData
                    required property int index

                    width: ruleList.width
                    height: 32
                    radius: Theme.radius
                    color: ruleHover.hovered ? Theme.hover : "transparent"

                    HoverHandler { id: ruleHover }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 8
                        anchors.rightMargin: 6
                        spacing: 8

                        // Область действия: сессия или всегда.
                        Rectangle {
                            Layout.preferredWidth: scopeLabel.implicitWidth + 12
                            Layout.preferredHeight: 18
                            radius: 9
                            color: ruleRow.modelData.scope === "always"
                                   ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.16)
                                   : Theme.control

                            Label {
                                id: scopeLabel
                                objectName: "approvalRuleScope"
                                anchors.centerIn: parent
                                text: ruleRow.modelData.scopeTitle
                                color: ruleRow.modelData.scope === "always"
                                       ? Theme.accent : Theme.textSecondary
                                font.pixelSize: 10
                            }
                        }

                        Label {
                            objectName: "approvalRuleLabel"
                            Layout.fillWidth: true
                            text: ruleRow.modelData.label
                            color: Theme.text
                            font.family: Theme.monoFont
                            font.pixelSize: 11
                            elide: Text.ElideRight
                        }

                        AppButton {
                            objectName: "approvalRuleRemove"
                            text: qsTr("снять")
                            onClicked: {
                                if (!sheet.chat)
                                    return
                                sheet.chat.removeApprovalRule(
                                            ruleRow.modelData.scope, ruleRow.modelData.tool,
                                            ruleRow.modelData.kind, ruleRow.modelData.value)
                            }
                        }
                    }
                }
            }

            Label {
                objectName: "approvalRulesEmpty"
                anchors.centerIn: parent
                visible: sheet.rules.length === 0
                text: qsTr("правил нет — каждый вызов спрашивает")
                color: Theme.textTertiary
                font.pixelSize: 12
            }
        }

        // —— Добавить правило ——
        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            ChoiceBox {
                id: toolBox
                objectName: "approvalToolBox"
                Layout.preferredWidth: 140
                options: sheet.chat ? sheet.chat.approvalToolNames.map(function (name) {
                    return { key: name, title: name }
                }) : []
                onActivated: sheet.toolKey = String(toolBox.currentValue)
            }

            ChoiceBox {
                id: kindBox
                objectName: "approvalKindBox"
                Layout.preferredWidth: 130
                options: sheet.chat ? sheet.chat.approvalKinds : []
                onActivated: sheet.kindKey = String(kindBox.currentValue)
            }

            ChoiceBox {
                id: scopeBox
                objectName: "approvalScopeBox"
                Layout.preferredWidth: 100
                options: [
                    { key: "session", title: qsTr("в этой сессии") },
                    { key: "always", title: qsTr("всегда") }
                ]
                onActivated: sheet.scopeKey = String(scopeBox.currentValue)
            }

            AppTextField {
                id: valueField
                objectName: "approvalValueField"
                Layout.fillWidth: true
                enabled: sheet.valueNeeded
                placeholderText: sheet.kindKey === "tool"
                                 ? qsTr("значение не нужно")
                                 : (sheet.kindKey === "regex"
                                    ? qsTr("^ctest$ — вся команда целиком")
                                    : (sheet.kindKey === "prefix"
                                       ? qsTr("ctest — команда или её начало")
                                       : (sheet.kindKey === "host"
                                          ? qsTr("example.com")
                                          : (sheet.kindKey === "path"
                                             ? qsTr("src или src/a.cpp")
                                             : qsTr("команда, путь или адрес целиком")))))
                onTextChanged: sheet.newValue = valueField.text
                onAccepted: sheet.submitRule()
            }

            AppButton {
                objectName: "approvalAdd"
                text: qsTr("Добавить")
                primary: true
                enabled: sheet.chat !== null
                         && (!sheet.valueNeeded || sheet.newValue.trim().length > 0)
                onClicked: sheet.submitRule()
            }
        }

        Label {
            objectName: "approvalError"
            Layout.fillWidth: true
            visible: sheet.errorText.length > 0
            text: sheet.errorText
            color: Theme.warning
            font.pixelSize: 11
            wrapMode: Text.Wrap
        }
    }
}
