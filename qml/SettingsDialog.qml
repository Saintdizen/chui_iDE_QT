import QtQuick
import QtQuick.Controls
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

    // Разделы в порядке списка слева; key — им же раздел открывают снаружи.
    readonly property var sections: [
        { key: "lsp", title: qsTr("Языковые серверы") },
        { key: "python", title: qsTr("Python") },
        { key: "ai", title: qsTr("AI") }
    ]
    property int currentSection: 0

    // Битый JSON в initializationOptions не даёт сохранить окно целиком:
    // сервер ответил бы отказом initialize, и разбираться пришлось бы по stderr.
    acceptEnabled: lspPage.canSave

    // Открыть окно на разделе key; неизвестный ключ — на первом.
    function openSection(key) {
        for (let i = 0; i < sections.length; ++i) {
            if (sections[i].key === key) {
                currentSection = i
                break
            }
        }
        open()
    }

    // Черновики перечитываются при каждом открытии: настройки могли поменять
    // руками (env, соседний экземпляр) или прошлой сессией.
    onOpened: {
        lspPage.reload()
        pythonPage.reload()
        aiPage.reload()
    }

    // «Сохранить» пишет все разделы: у каждого свой файл, а лишний раз
    // перезапускаются только те серверы, у которых изменился запуск.
    onAccepted: {
        lspPage.commit()
        pythonPage.commit()
        aiPage.commit()
    }

    contentItem: RowLayout {
        spacing: 12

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
                            font.bold: sectionRow.current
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
                            font.bold: true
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
            }

            SettingsPythonPage {
                id: pythonPage
                objectName: "settingsPythonPage"
            }

            SettingsAiPage {
                id: aiPage
                objectName: "settingsAiPage"
            }
        }
    }
}
