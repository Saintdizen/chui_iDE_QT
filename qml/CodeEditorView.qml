import QtQuick
import QtQuick.Controls
import ChuiIde

// CodeEditorView — C++-item (QQuickItem) + нативный TextEdit сверху.
//
// Отдельный QML-файл нужен потому, что QML-компонент с тем же именем, что у
// C++-типа, затеняет его: файл CodeEditorItem.qml объявлял бы сам себя.
//
// Сам item не рисует: он только держит связь с документом модели. TextEdit
// создаёт собственный QQuickTextDocument, и через attachTextDocument() item
// подсаживает в него QTextDocument активного файла. Отсюда нативные курсор,
// IME, выделение и ввод — без ручного render() в pixmap.
CodeEditorItem {
    id: root

    readonly property alias view: view

    // TextEdit создаётся раньше, чем приходит document из панели: в
    // onCompleted привязка ещё null. Перепривязываемся на изменение document.
    onDocumentChanged: {
        attachTextDocument(view.textDocument)
        setEditorFont(view.font)
    }

    Flickable {
        id: fl
        anchors.fill: parent
        // Весь скролл — только здесь. TextEdit больше не растянут на текст
        // и не скроллит себя, поэтому высоту контента берём из документа.
        contentWidth: Math.max(root.contentWidth + 32, width)
        contentHeight: Math.max(root.contentHeight + 32, height)
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.AutoFlickDirection
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }

        TextEdit {
            id: view
            // TextEdit ставим в видимую область, а не на всю высоту текста:
            // растянутый на 5000 px TextEdit при фокусе делает свой
            // ensureVisible() и съезжает внутри себя — внешний Flickable
            // об этом не знает. Отсюда «наезд» и недоскролл в конце.
            // Здесь его двигает только contentY у Flickable.
            y: -fl.contentY
            width: fl.width
            height: fl.height
            clip: true
            textFormat: TextEdit.PlainText
            color: Theme.text
            selectionColor: Theme.accent
            selectedTextColor: Theme.surface
            font.family: Theme.monoFont
            font.pixelSize: Theme.fontSize
            wrapMode: TextEdit.NoWrap
            persistentSelection: true
            focus: true

            Component.onCompleted: {
                root.attachTextDocument(textDocument)
                root.setEditorFont(view.font)
            }

        }
    }
}
