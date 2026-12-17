pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import ChuiIde

// Единое окно настроек: слева разделы, справа — страница выбранного раздела.
// Раньше у каждого раздела была своя шторка (AI, Python, языковые серверы);
// теперь точка входа одна — «Настройки…» (Ctrl+,) в гамбургер-меню.
// openSection(key) открывает окно сразу на нужном разделе: так его зовут хуки
// отладочных снимков (openLspSettings/openPythonSettings/openAiSettings).
// Правки живут в черновиках страниц и уходят в контроллеры (ai.ini, python.ini,
// lsp.ini) только по кнопке «Сохранить»: ключ и пути набираются по буквам.
AppDialog {
    id: dialog

    objectName: "settingsDialog"
    title: qsTr("Настройки")
    acceptText: qsTr("Сохранить")
    implicitWidth: 860
    implicitHeight: 640

    // Контроллер приложения приходит от Main обычным свойством: страницы
    // разделов читают из него свои настройки и пишут их обратно.
    property var controller: null

    // Страница AI попросила окно «Правила подтверждений»: его открывает Main
    // (окно живёт рядом с остальными, а не внутри настроек).
    signal approvalsRequested()

    // Разделы в порядке списка слева; key — им же раздел открывают снаружи.
    // Порядок разделов — он же порядок страниц в StackLayout (currentIndex).
    readonly property var sections: [
        { key: "lsp", title: qsTr("Языковые серверы") },
        { key: "python", title: qsTr("Python") },
        { key: "ai", title: qsTr("AI") },
        { key: "editor", title: qsTr("Редактор") }
    ]
    property int currentSection: 0
    // Раздел задан снаружи (openSection)? Обычное открытие («Настройки…»,
    // Ctrl+,) показывает первый раздел, а не тот, на котором окно закрыли
    // в прошлый раз: Ctrl+, из гамбургера раньше приземлялся куда попало.
    property bool sectionPicked: false

    // Битый JSON в initializationOptions не даёт сохранить окно целиком:
    // сервер ответил бы отказом initialize, и разбираться пришлось бы по stderr.
    acceptEnabled: lspPage.canSave

    // Открыть окно на разделе key; неизвестный ключ — на первом.
    function openSection(key) {
        sectionPicked = true
        selectSection(0)
        for (let i = 0; i < sections.length; ++i) {
            if (sections[i].key === key) {
                selectSection(i)
                break
            }
        }
        open()
    }

    // Смена раздела по индексу с зажимом по краям: стрелками и Tab листать
    // удобнее, чем мышью, и за пределы списка они не выходят.
    function selectSection(index) {
        currentSection = Math.max(0, Math.min(sections.length - 1, index))
    }

    // Черновики перечитываются при каждом открытии: настройки могли поменять
    // руками (env, соседний экземпляр) или прошлой сессией.
    onOpened: {
        // Без openSection(key) — всегда первый раздел (см. sectionPicked).
        if (!sectionPicked)
            selectSection(0)
        sectionPicked = false
        // Клавиатура должна работать сразу: список разделов — единственное,
        // что в окне листается стрелками и Tab (см. Keys ниже).
        contentItem.forceActiveFocus()
        lspPage.reload()
        pythonPage.reload()
        aiPage.reload()
        editorPage.reload()
    }

    // «Сохранить» пишет все разделы: у каждого свой файл, а лишний раз
    // перезапускаются только те серверы, у которых изменился запуск.
    onAccepted: {
        lspPage.commit()
        pythonPage.commit()
        aiPage.commit()
        editorPage.commit()
    }

    contentItem: RowLayout {
        focus: true
        spacing: 12

        // Стрелки и Tab листают разделы: раньше по ним ходили только мышью
        // (у строки был TapHandler), а Tab уходил в никуда.
        Keys.onUpPressed: dialog.selectSection(dialog.currentSection - 1)
        Keys.onDownPressed: dialog.selectSection(dialog.currentSection + 1)
        Keys.onTabPressed: dialog.selectSection(dialog.currentSection + 1)
        Keys.onBacktabPressed: dialog.selectSection(dialog.currentSection - 1)

        // —— Список разделов ——
        Rectangle {
            Layout.preferredWidth: 176
            Layout.fillHeight: true
            Layout.preferredHeight: 0
            radius: Theme.islandRadius
            color: Theme.panel
            border.width: 1
            border.color: Theme.border

            Column {
                anchors.fill: parent
                anchors.margins: 6
                spacing: 1

                Repeater {
                    model: dialog.sections

                    delegate: Item {
                        id: sectionRow

                        required property var modelData

                        width: parent.width
                        height: 30
                        property bool hovered: false
                        readonly property bool current:
                            dialog.sections[dialog.currentSection].key === modelData.key

                        Rectangle {
                            anchors.fill: parent
                            radius: Theme.radius
                            color: sectionRow.current ? Theme.selection
                                                      : sectionRow.hovered ? Theme.control : "transparent"
                        }

                        Text {
                            anchors.left: parent.left
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.leftMargin: 10
                            text: sectionRow.modelData.title
                            color: sectionRow.current ? Theme.textHover : Theme.textSecondary
                            font.pixelSize: Theme.fontSize - 1
                            font.variableAxes: sectionRow.current ? Theme.boldAxes : Theme.textAxes
                        }

                        // Пометка у раздела, который мешает сохранению: иначе
                        // недоступная кнопка «Сохранить» выглядит поломкой.
                        Text {
                            visible: sectionRow.modelData.key === "lsp" && !lspPage.canSave
                            anchors.right: parent.right
                            anchors.rightMargin: 10
                            anchors.verticalCenter: parent.verticalCenter
                            text: "!"
                            color: Theme.warning
                            font.pixelSize: Theme.fontSize
                            font.variableAxes: Theme.boldAxes
                        }

                        HoverHandler {
                            onHoveredChanged: sectionRow.hovered = hovered
                        }

                        TapHandler {
                            acceptedButtons: Qt.LeftButton
                            onTapped: dialog.openSection(sectionRow.modelData.key)
                        }
                    }
                }
            }
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.preferredWidth: 0
            Layout.preferredHeight: 0
            currentIndex: dialog.currentSection

            SettingsLspPage {
                id: lspPage
                objectName: "settingsLspPage"
                controller: dialog.controller
            }

            SettingsPythonPage {
                id: pythonPage
                objectName: "settingsPythonPage"
                controller: dialog.controller
            }

            SettingsAiPage {
                id: aiPage
                objectName: "settingsAiPage"
                onApprovalsRequested: dialog.approvalsRequested()
            }

            SettingsEditorPage {
                id: editorPage
                objectName: "settingsEditorPage"
                controller: dialog.controller
            }
        }
    }
}
