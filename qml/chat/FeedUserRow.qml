pragma ComponentBehavior: Bound

import QtQuick
import ChuiIde

// Реплика пользователя: серый пузырь справа, вложения внутри него, а действия
// (копировать, править, ещё раз) — строкой под пузырём у правого края.
FeedRow {
    id: messageRow
    required property string text
    required property var blocks
    required property bool pending
    required property var attachments

    mine: true
    blockStart: true
    hugText: text

    // Копирование, правка своего вопроса и «ещё раз» — отдельным компонентом
    // (QuestionActions): список кнопок не знает ни модели, ни строки ленты,
    // а решения уходят сигналами. Строка идёт слотом footer, а не внутрь
    // пузыря: в пузыре кнопки съедали его поля и висели под текстом.
    footer: Loader {
        sourceComponent: Component {
            QuestionActions {
                onCopied: messageRow.host.copyToClipboard(messageRow.text)
                onEdited: messageRow.host.beginEditQuestion(messageRow.sourceRow)
                onRetried: ChatController.retryQuestion(messageRow.sourceRow)
            }
        }
    }

    FeedBody {
        text: messageRow.text
        blocks: messageRow.blocks
        pending: messageRow.pending
        // Пузырь серый, но текст в нём всё равно белый: серый тон ленты на
        // подложке пузыря терялся бы.
        own: true
        host: messageRow.host
    }

    // Что приложено к вопросу: после отправки от вложений оставался только
    // текст, и человек не видел, ушли ли файлы с запросом. Ряд под текстом,
    // как в композере.
    Flow {
        objectName: "questionAttachments"
        anchors.left: parent.left
        anchors.right: parent.right
        visible: messageRow.attachments.length > 0
        spacing: 4

        Repeater {
            model: messageRow.attachments

            delegate: FeedAttachmentChip {
                required property var modelData

                // Имя для драйвера окна: по нему сценарий проверяет чипы
                // вложения (размер 40 px у картинки, без наездов).
                objectName: "questionAttachmentChip"

                label: modelData.name || ""
                previewUrl: modelData.image ? modelData.previewUrl : ""
                onPreviewed: messageRow.host.previewImage(modelData.previewUrl)
            }
        }
    }
}
