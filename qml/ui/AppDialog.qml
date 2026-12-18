import QtQuick
import QtQuick.Controls
import ChuiIde

// Модальное окно в стиле приложения: карточка surfacePopup со скруглением
// островка, заголовок, контент и пара кнопок внизу справа.
Dialog {
    id: dialog

    modal: true
    anchors.centerIn: Overlay.overlay
    padding: 16
    topPadding: 4
    bottomPadding: 4
    closePolicy: Popup.CloseOnEscape

    // Затемнение фона — окно читается как модальное.
    Overlay.modal: Rectangle {
        color: Theme.scrim
    }

    // Тексты кнопок и их поведение — одинаковые во всех окнах проекта.
    property string acceptText: qsTr("OK")
    property string cancelText: qsTr("Отмена")
    property bool showCancel: true
    property bool acceptEnabled: true
    // Главное действие опасное (удаление): заливка красная, а не акцентная.
    property bool danger: false

    background: Rectangle {
        color: Theme.surfacePopup
        radius: Theme.islandRadius
        border.width: 1
        border.color: Theme.border
    }

    header: Item {
        implicitHeight: 44
        implicitWidth: 240

        Label {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            anchors.leftMargin: 16
            anchors.rightMargin: 16
            text: dialog.title
            color: Theme.text
            font.pixelSize: Theme.fontSize
            font.variableAxes: Theme.boldAxes
            elide: Text.ElideRight
        }
    }

    footer: Item {
        implicitHeight: 52
        implicitWidth: 240

        Row {
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.rightMargin: 16
            anchors.bottomMargin: 12
            spacing: 8

            // Имена для драйвера окна: у самих окон имена свои
            // (turnWritesSheet, approvalsSheet), а кнопки у всех одни и те же
            // по роли — без имён их не нажать в сценарии.
            AppButton {
                objectName: "dialogCancel"
                text: dialog.cancelText
                visible: dialog.showCancel
                onClicked: dialog.reject()
            }

            AppButton {
                objectName: "dialogAccept"
                text: dialog.acceptText
                primary: !dialog.danger
                danger: dialog.danger
                enabled: dialog.acceptEnabled
                onClicked: dialog.accept()
            }
        }
    }
}
