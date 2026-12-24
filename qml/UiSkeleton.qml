pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Каркас главного окна IDE — Уровень 3 на пустых данных: раскладка из
// атомов (AppToolButton, AppTab, AppTextField, AppSplitHandle) и
// панелей-контейнеров (Island). Ни контроллера, ни моделей: заглушки лежат
// здесь же, и настоящие панели встают на их место без правки стилей.
//
// Окно отдельное от Main.qml: его собирают и смотрят до подключения
// реального функционала. Тянется за углы, панели делятся сплиттерами.
ApplicationWindow {
    id: skeleton

    width: 1100
    height: 720
    visible: true
    title: qsTr("chui_iDE — каркас дизайн-системы")
    color: Theme.surfaceWindow
    font.family: Theme.uiFont
    font.pixelSize: Theme.fontSize

    // Заглушки вместо контроллера документов: список вкладок, активная и
    // видимость панелей (в рабочем окне её помнит layout.ini).
    property int activeTab: 0
    property var tabs: [
        { title: "main.cpp", modified: false },
        { title: "README.md", modified: true },
        { title: "Theme.qml", modified: false }
    ]
    property bool explorerVisible: true
    property bool outputVisible: true

    function closeTab(index) {
        if (index < 0 || index >= tabs.length)
            return
        const next = tabs.slice()
        next.splice(index, 1)
        tabs = next
        if (activeTab >= next.length)
            activeTab = Math.max(0, next.length - 1)
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // ── Шапка: тулбар и вкладки документа ──────────────────────────
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: Theme.headerHeight + 8
            color: Theme.panelAlt

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.spacing
                anchors.rightMargin: Theme.spacing
                spacing: 4

                AppToolButton {
                    Layout.alignment: Qt.AlignVCenter
                    iconSource: "qrc:/icons/tool-list-dir.svg"
                    iconTint: Theme.textSecondary
                    checkable: true
                    checked: skeleton.explorerVisible
                    tooltip: qsTr("Проводник")
                    onClicked: skeleton.explorerVisible = checked
                }

                AppToolButton {
                    Layout.alignment: Qt.AlignVCenter
                    iconSource: "qrc:/icons/tool-run-command.svg"
                    iconTint: Theme.textSecondary
                    tooltip: qsTr("Запустить сборку")
                }

                AppToolButton {
                    Layout.alignment: Qt.AlignVCenter
                    iconSource: "qrc:/icons/tool-test-command.svg"
                    iconTint: Theme.textSecondary
                    checkable: true
                    checked: skeleton.outputVisible
                    tooltip: qsTr("Вывод")
                    onClicked: skeleton.outputVisible = checked
                }

                // Разделитель тулбара, а не ручка SplitView: тут хватает
                // тонкой линии в border.
                Rectangle {
                    Layout.alignment: Qt.AlignVCenter
                    Layout.preferredWidth: 1
                    Layout.preferredHeight: 16
                    Layout.leftMargin: Theme.spacing / 2
                    Layout.rightMargin: Theme.spacing / 2
                    color: Theme.border
                }

                Repeater {
                    model: skeleton.tabs

                    delegate: AppTab {
                        required property var modelData
                        required property int index

                        Layout.alignment: Qt.AlignVCenter
                        title: modelData.title
                        modified: modelData.modified
                        current: skeleton.activeTab === index
                        onClicked: skeleton.activeTab = index
                        onCloseClicked: skeleton.closeTab(index)
                    }
                }

                Item { Layout.fillWidth: true }
            }

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Theme.border
            }
        }

        // ── Рабочая область: проводник | редактор, снизу вывод ─────────
        SplitView {
            id: workspace

            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.leftMargin: Theme.islandGap
            Layout.rightMargin: Theme.islandGap
            Layout.topMargin: Theme.islandGap
            Layout.bottomMargin: Theme.islandGap
            padding: 0
            spacing: 0
            orientation: Qt.Vertical
            // Ручка задаётся через handle: дочерний элемент SplitView
            // счёл бы ещё одной панелью.
            handle: AppSplitHandle { orientation: Qt.Vertical }

            SplitView {
                id: rowSplit

                SplitView.fillWidth: true
                SplitView.fillHeight: true
                SplitView.minimumHeight: 160
                padding: 0
                spacing: 0
                orientation: Qt.Horizontal
                handle: AppSplitHandle { orientation: Qt.Horizontal }

                Island {
                    id: explorer

                    SplitView.preferredWidth: 240
                    SplitView.minimumWidth: 160
                    visible: skeleton.explorerVisible
                    title: qsTr("Проводник")

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: Theme.spacing
                        spacing: Theme.spacing

                        AppTextField {
                            Layout.fillWidth: true
                            placeholderText: qsTr("Фильтр файлов")
                        }

                        Text {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            text: qsTr("Пусто: дерево проекта встанет сюда")
                            color: Theme.textTertiary
                            font.family: Theme.uiFont
                            font.pixelSize: 12
                            wrapMode: Text.WordWrap
                        }
                    }
                }

                Island {
                    id: editor

                    SplitView.fillWidth: true
                    SplitView.minimumWidth: 260
                    title: qsTr("Редактор")

                    Text {
                        anchors.centerIn: parent
                        text: qsTr("Пусто: сюда встанет CodeEditorView")
                        color: Theme.textTertiary
                        font.family: Theme.uiFont
                        font.pixelSize: 12
                    }
                }
            }

            Island {
                id: output

                SplitView.preferredHeight: 180
                SplitView.minimumHeight: 80
                visible: skeleton.outputVisible
                title: qsTr("Вывод")

                Text {
                    anchors.centerIn: parent
                    text: qsTr("Пусто: здесь будут сообщения сборки")
                    color: Theme.textTertiary
                    font.family: Theme.monoFont
                    font.pixelSize: 12
                }
            }
        }

        // ── Строка состояния ───────────────────────────────────────────
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 24
            color: Theme.panelAlt

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.spacing
                anchors.rightMargin: Theme.spacing
                spacing: Theme.spacing

                Text {
                    text: skeleton.tabs.length > 0 ? skeleton.tabs[skeleton.activeTab].title : ""
                    color: Theme.textSecondary
                    font.family: Theme.uiFont
                    font.pixelSize: 11
                }

                Item { Layout.fillWidth: true }

                Text {
                    text: qsTr("UTF-8 · LF · готово")
                    color: Theme.textTertiary
                    font.family: Theme.uiFont
                    font.pixelSize: 11
                }
            }
        }
    }
}
