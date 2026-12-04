import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Нижняя панель рабочей области — интерактивный терминал.
//
// Экран и разбор escape-последовательностей живут в C++ (VtScreen),
// псевдотерминал — в TerminalProcess, а QML даёт рамку островка, шапку
// и кнопки. Ввод с клавиатуры и отрисовку сетки ведёт TerminalItem.
Island {
    id: panel

    // Каталог, в котором стартует оболочка: обычно корень проекта.
    property string workingDirectory: ""
    // Панель показана: при первом показе терминал запускается сам.
    property bool active: false
    // Просили ли уже запуск: после выхода оболочки сам не перезапускаемся.
    property bool startRequested: false

    signal closeRequested()

    backgroundColor: Theme.islandBg
    headerVisible: true
    headerSeparator: false

    function ensureStarted() {
        if (active && !terminal.running && !startRequested) {
            startRequested = true
            terminal.start()
        }
    }

    function restartSession() {
        startRequested = true
        terminal.restart()
    }

    function focusTerminal() {
        view.focusTerminal()
    }

    onActiveChanged: {
        if (active)
            Qt.callLater(ensureStarted)
    }
    Component.onCompleted: if (active) Qt.callLater(ensureStarted)

    // ── Сессия ────────────────────────────────────────────────────────
    TerminalSession {
        id: terminal
        workingDirectory: panel.workingDirectory

        // Оболочка стартовала — клавиатура сразу в терминале, как в обычном
        // терминале IDE: печатать можно, не кликая.
        onRunningChanged: if (running) view.focusTerminal()
    }

    // ── Шапка островка ────────────────────────────────────────────────
    component HeaderButton: Item {
        id: headerButton

        property string glyph: ""
        property string tip: ""
        signal clicked()

        implicitWidth: 22
        implicitHeight: 20

        Rectangle {
            anchors.fill: parent
            radius: 4
            color: headerHover.hovered ? Theme.control : "transparent"
        }
        Text {
            anchors.centerIn: parent
            text: headerButton.glyph
            color: headerHover.hovered ? Theme.text : Theme.textDim
            font.pixelSize: 12
        }
        HoverHandler { id: headerHover }
        TapHandler { onTapped: headerButton.clicked() }

        ToolTip.visible: headerHover.hovered && headerButton.tip.length > 0
        ToolTip.text: headerButton.tip
        ToolTip.delay: 600
    }

    titleBar: Component {
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 10
            anchors.rightMargin: 4
            spacing: 4

            Text {
                text: qsTr("Терминал")
                color: Theme.textDim
                font.pixelSize: 11
                font.bold: true
                verticalAlignment: Text.AlignVCenter
            }
            Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: terminal.statusText
                color: Theme.textTertiary
                font.pixelSize: 11
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
            }
            HeaderButton {
                glyph: "↻"
                tip: qsTr("Перезапустить оболочку")
                onClicked: panel.restartSession()
            }
            HeaderButton {
                glyph: "⌫"
                tip: qsTr("Очистить экран")
                onClicked: terminal.clear()
            }
            HeaderButton {
                glyph: "✕"
                tip: qsTr("Скрыть терминал (Ctrl+`)")
                onClicked: panel.closeRequested()
            }
        }
    }

    // ── Экран ─────────────────────────────────────────────────────────
    TerminalItem {
        id: view
        anchors.fill: parent
        anchors.margins: 6
        session: terminal
        fontFamily: Theme.monoFont
        pixelSize: 13
        backgroundColor: Theme.islandBg
        foregroundColor: Theme.text
        cursorColor: Theme.accent
        selectionColor: Theme.selection
    }

    // Оболочка не запущена (вышла или не стартовала) — поверх экрана
    // предложение запустить заново с причиной из statusText.
    Rectangle {
        visible: !terminal.running
        anchors.fill: parent
        color: Qt.rgba(0, 0, 0, 0.45)

        ColumnLayout {
            anchors.centerIn: parent
            width: Math.min(parent.width - 40, 420)
            spacing: 10

            Text {
                Layout.fillWidth: true
                text: terminal.statusText.length > 0 ? terminal.statusText
                                                     : qsTr("Терминал не запущен")
                color: Theme.textSecondary
                font.pixelSize: Theme.fontSize
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
            }
            AppButton {
                Layout.alignment: Qt.AlignHCenter
                text: qsTr("Запустить заново")
                primary: true
                onClicked: panel.restartSession()
            }
        }
    }
}
