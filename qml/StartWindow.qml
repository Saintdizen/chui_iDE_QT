pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import ChuiIde

// Стартовое окно — то, что видно до IDE: недавний проект, открыть папку,
// клонировать репозиторий или завести новую папку. Выбранный корень окно
// отдаёт main.cpp (сигнал projectChosen), и тот поднимает Main.qml.
// Данные и команды — в StartScreen (src/app/StartScreen.cpp): окно только
// показывает список и формы.
ApplicationWindow {
    id: root

    width: 960
    height: 620
    minimumWidth: 840
    minimumHeight: 560
    visible: true
    color: "transparent"
    flags: Qt.Window | Qt.FramelessWindowHint | Qt.NoDropShadowWindowHint
    title: qsTr("chui iDE — выбор проекта")

    // StartScreen из main.cpp: начальным свойством, как controller у Main.qml.
    // Имя не screen: оно уже занято свойством Window (экран монитора).
    property var starter: null

    // Что слева: список действий, форма клона или форма новой папки.
    property string mode: "actions"
    // Поле, куда положить папку из диалога выбора (open / clone / new).
    property string pickTarget: "open"
    // Последнее имя, что мы сами подставили из адреса: пока человек его не
    // менял — новое имя репозитория перебивает прежнее.
    property string autoName: ""

    readonly property bool cloning: starter ? starter.cloning : false
    readonly property string statusText: starter ? starter.message : ""
    readonly property bool statusIsError: starter ? starter.messageIsError : false

    font.family: Theme.uiFont
    font.pixelSize: Theme.fontSize

    background: Rectangle {
        radius: Theme.windowRadius
        color: Theme.background
        border.width: Theme.windowBorderWidth
        border.color: Theme.border
    }

    // Крестик и Alt+F4 закрывают окно — говорим main.cpp, что проекта не будет.
    onClosing: function(close) {
        if (root.starter)
            root.starter.quit()
    }

    // Путь из FolderDialog: url вида file:///… → обычный путь файловой системы.
    function localPath(url) {
        var s = String(url)
        if (s.indexOf("file://") === 0)
            s = decodeURIComponent(s.substring(7))
        return s
    }

    function openProject(path) {
        if (root.starter && path)
            root.starter.chooseProject(path)
    }

    function pickFolder(target) {
        root.pickTarget = target
        folderDialog.open()
    }

    function startClone() {
        if (root.cloning || !root.starter)
            return
        root.starter.cloneRepository(urlField.text, cloneFolder.text, cloneName.text)
    }

    function startNew() {
        if (!root.starter)
            return
        root.starter.createProject(newFolder.text, newName.text)
    }

    // Имя папки для клона: пока человек его не менял — берём из адреса.
    function suggestName(url) {
        if (!root.starter)
            return
        var s = String(root.starter.suggestedName(url))
        if (cloneName.text.length === 0 || cloneName.text === root.autoName)
            cloneName.text = s
        root.autoName = s
    }

    // Последний каталог пути — он и есть имя проекта в списке недавних.
    function folderName(path) {
        var s = String(path).replace(/\/+$/, "")
        var i = s.lastIndexOf("/")
        return i >= 0 ? s.substring(i + 1) : s
    }

    header: Rectangle {
        id: titleBar

        implicitHeight: 36
        color: "transparent"

        // Рамки у окна нет — тащим за шапку, как в Main.qml.
        DragHandler {
            target: null
            onActiveChanged: if (active) root.startSystemMove()
        }

        Text {
            anchors.left: parent.left
            anchors.leftMargin: 14
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("chui iDE")
            color: Theme.textSecondary
            font.pixelSize: 12
        }

        WindowControls {
            anchors.right: parent.right
            anchors.rightMargin: 6
            anchors.verticalCenter: parent.verticalCenter
            target: root
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        anchors.topMargin: 6
        anchors.bottomMargin: 22
        spacing: 16

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 4

            Text {
                text: qsTr("Проект")
                color: Theme.text
                font.pixelSize: 22
                font.variableAxes: Theme.boldAxes
            }
            Text {
                Layout.fillWidth: true
                text: qsTr("Открыть папку, клонировать репозиторий или завести новую — IDE поднимется следом.")
                color: Theme.textTertiary
                elide: Text.ElideRight
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 22

            // ── слева: действия и формы ────────────────────────────────────
            ColumnLayout {
                // Ширина и высота заданы жёстко: вложенная раскладка по
                // умолчанию тянется на всё место, а кнопкам нужна колонка 380
                // у верхнего края.
                Layout.preferredWidth: 380
                Layout.maximumWidth: 380
                Layout.fillHeight: false
                Layout.alignment: Qt.AlignTop
                spacing: 10

                // Выбор действия — пока ничего не выбрано.
                ColumnLayout {
                    visible: root.mode === "actions"
                    Layout.fillWidth: true
                    Layout.fillHeight: false
                    Layout.alignment: Qt.AlignTop
                    spacing: 10

                    AppButton {
                        objectName: "startOpenFolder"
                        Layout.fillWidth: true
                        primary: true
                        text: qsTr("Открыть папку…")
                        onClicked: root.pickFolder("open")
                    }
                    AppButton {
                        objectName: "startClone"
                        Layout.fillWidth: true
                        text: qsTr("Клонировать репозиторий…")
                        onClicked: {
                            root.mode = "clone"
                            urlField.text = ""
                            cloneFolder.text = root.starter ? root.starter.defaultFolder() : ""
                            cloneName.text = ""
                            root.autoName = ""
                            urlField.forceActiveFocus()
                        }
                    }
                    AppButton {
                        objectName: "startNew"
                        Layout.fillWidth: true
                        text: qsTr("Новый проект…")
                        onClicked: {
                            root.mode = "new"
                            newFolder.text = root.starter ? root.starter.defaultFolder() : ""
                            newName.text = ""
                            newName.forceActiveFocus()
                        }
                    }
                }

                // Клонирование репозитория: адрес, куда, имя папки.
                ColumnLayout {
                    visible: root.mode === "clone"
                    Layout.fillWidth: true
                    Layout.fillHeight: false
                    Layout.alignment: Qt.AlignTop
                    spacing: 8

                    Label {
                        text: qsTr("Адрес репозитория")
                        color: Theme.textSecondary
                    }
                    AppTextField {
                        id: urlField
                        objectName: "startCloneUrl"
                        Layout.fillWidth: true
                        placeholderText: "https://github.com/user/repo.git"
                        enabled: !root.cloning
                        onTextChanged: root.suggestName(text)
                        onAccepted: root.startClone()
                    }

                    Label {
                        text: qsTr("Папка, куда клонировать")
                        color: Theme.textSecondary
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.fillHeight: false
                        spacing: 8

                        AppTextField {
                            id: cloneFolder
                            objectName: "startCloneFolder"
                            Layout.fillWidth: true
                            enabled: !root.cloning
                        }
                        AppButton {
                            text: qsTr("Обзор…")
                            enabled: !root.cloning
                            onClicked: root.pickFolder("clone")
                        }
                    }

                    Label {
                        text: qsTr("Имя папки")
                        color: Theme.textSecondary
                    }
                    AppTextField {
                        id: cloneName
                        objectName: "startCloneName"
                        Layout.fillWidth: true
                        enabled: !root.cloning
                        onAccepted: root.startClone()
                    }

                    RowLayout {
                        Layout.topMargin: 6
                        Layout.fillHeight: false
                        spacing: 8

                        AppButton {
                            objectName: "startCloneRun"
                            primary: true
                            text: root.cloning ? qsTr("Клонирование…") : qsTr("Клонировать")
                            enabled: !root.cloning
                            onClicked: root.startClone()
                        }
                        AppButton {
                            text: root.cloning ? qsTr("Отменить") : qsTr("Назад")
                            onClicked: {
                                if (root.cloning)
                                    root.starter.cancelClone()
                                else
                                    root.mode = "actions"
                            }
                        }
                    }
                }

                // Новая папка проекта: где и как её назвать.
                ColumnLayout {
                    visible: root.mode === "new"
                    Layout.fillWidth: true
                    Layout.fillHeight: false
                    Layout.alignment: Qt.AlignTop
                    spacing: 8

                    Label {
                        text: qsTr("Где создать")
                        color: Theme.textSecondary
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.fillHeight: false
                        spacing: 8

                        AppTextField {
                            id: newFolder
                            objectName: "startNewFolder"
                            Layout.fillWidth: true
                        }
                        AppButton {
                            text: qsTr("Обзор…")
                            onClicked: root.pickFolder("new")
                        }
                    }

                    Label {
                        text: qsTr("Имя проекта")
                        color: Theme.textSecondary
                    }
                    AppTextField {
                        id: newName
                        objectName: "startNewName"
                        Layout.fillWidth: true
                        placeholderText: qsTr("моё-приложение")
                        onAccepted: root.startNew()
                    }

                    RowLayout {
                        Layout.topMargin: 6
                        Layout.fillHeight: false
                        spacing: 8

                        AppButton {
                            objectName: "startNewRun"
                            primary: true
                            text: qsTr("Создать и открыть")
                            onClicked: root.startNew()
                        }
                        AppButton {
                            text: qsTr("Назад")
                            onClicked: root.mode = "actions"
                        }
                    }
                }
            }

            // ── справа: недавние проекты ───────────────────────────────────
            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 8

                Text {
                    text: qsTr("Недавние проекты")
                    color: Theme.textSecondary
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    color: Theme.surfaceContent
                    radius: Theme.islandRadius
                    border.width: 1
                    border.color: Theme.border

                    AppListView {
                        id: recentList
                        anchors.fill: parent
                        anchors.margins: 6
                        clip: true
                        spacing: 2
                        model: root.starter ? root.starter.recentProjects : []
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: AppScrollBar { }

                        delegate: Rectangle {
                            id: recentRow
                            required property string modelData

                            width: ListView.view.width
                            height: 46
                            radius: Theme.radius
                            color: rowHover.hovered ? Theme.hover : "transparent"

                            HoverHandler { id: rowHover }

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 8
                                anchors.rightMargin: 6
                                spacing: 8

                                // Клик по строке открывает проект: зона отдельная,
                                // чтобы не пересекаться с крестиком «убрать».
                                Item {
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true

                                    RowLayout {
                                        anchors.fill: parent
                                        spacing: 8

                                        FileIcon {
                                            fileName: recentRow.modelData
                                            isDir: true
                                            Layout.preferredWidth: 16
                                            Layout.preferredHeight: 16
                                        }
                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 0

                                            Text {
                                                Layout.fillWidth: true
                                                text: root.folderName(recentRow.modelData)
                                                color: Theme.text
                                                elide: Text.ElideRight
                                            }
                                            Text {
                                                Layout.fillWidth: true
                                                text: recentRow.modelData
                                                color: Theme.textTertiary
                                                font.pixelSize: Theme.fontSize - 2
                                                elide: Text.ElideMiddle
                                            }
                                        }
                                    }
                                    TapHandler {
                                        onTapped: root.openProject(recentRow.modelData)
                                    }
                                }

                                // Убрать строку из истории: папку на диске не трогаем.
                                Rectangle {
                                    Layout.preferredWidth: 22
                                    Layout.preferredHeight: 22
                                    radius: Theme.radius
                                    visible: rowHover.hovered
                                    color: forgetHover.hovered ? Theme.hover : "transparent"

                                    Text {
                                        anchors.centerIn: parent
                                        text: "\u00d7"
                                        color: Theme.textSecondary
                                        font.pixelSize: 15
                                    }
                                    HoverHandler { id: forgetHover }
                                    TapHandler {
                                        onTapped: root.starter.forgetRecent(recentRow.modelData)
                                    }
                                }
                            }
                        }
                    }

                    Text {
                        anchors.centerIn: parent
                        visible: recentList.count === 0
                        text: qsTr("Недавних проектов нет")
                        color: Theme.textTertiary
                    }
                }
            }
        }

        // Хвост вывода git: видно, что клон идёт, а не завис.
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 88
            visible: root.cloning && tailText.text.length > 0
            color: Theme.surfaceContent
            radius: Theme.radius
            border.width: 1
            border.color: Theme.border
            clip: true

            Text {
                id: tailText
                anchors.fill: parent
                anchors.margins: 8
                text: root.starter ? root.starter.cloneTail : ""
                color: Theme.textSecondary
                font.family: Theme.monoFont
                font.pixelSize: Theme.fontSize - 1
                wrapMode: Text.WrapAnywhere
                maximumLineCount: 5
                elide: Text.ElideLeft
            }
        }

        // Строка состояния: ошибка пути, ход клона, отмена.
        Text {
            Layout.fillWidth: true
            visible: text.length > 0
            text: root.statusText
            color: root.statusIsError ? Theme.textError : Theme.textSecondary
            elide: Text.ElideRight
        }
    }

    // Папка для «Открыть», «Клонировать» и «Новый проект» — один диалог:
    // кому из полей путь, решает pickTarget.
    FolderDialog {
        id: folderDialog

        title: qsTr("Выберите папку")

        onAccepted: {
            const path = root.localPath(selectedFolder)
            if (root.pickTarget === "clone")
                cloneFolder.text = path
            else if (root.pickTarget === "new")
                newFolder.text = path
            else
                root.openProject(path)
        }
    }
}
