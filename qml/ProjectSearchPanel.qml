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

    // Совпадение выбрано: абсолютный путь и номер строки с 1.
    signal activated(string path, int line)
    // Панель просят закрыть (×, Esc) — вернуть дерево проекта.
    signal closed()

    // Фокус в поле запроса: зовётся при открытии панели, чтобы можно было
    // сразу печатать.
    function focusQuery() {
        Qt.callLater(() => { if (queryField) queryField.forceActiveFocus() })
    }

    function runSearch() {
        if (searchModel)
            searchModel.search()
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
    function openPanel() {
        if (!searchModel)
            return
        queryField.text = searchModel.query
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

            TextField {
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
                        radius: Theme.radius - 1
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
                if (panel.searchModel.count === 0)
                    return qsTr("Ничего не найдено")
                let text = qsTr("Совпадений: %1").arg(panel.searchModel.count)
                if (panel.searchModel.more)
                    text += qsTr(" · есть ещё, сузьте запрос")
                if (panel.searchModel.listTruncated)
                    text += qsTr(" · индекс обрезан")
                return text
            }
        }

        ListView {
            id: results
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: panel.searchModel
            currentIndex: -1
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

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
