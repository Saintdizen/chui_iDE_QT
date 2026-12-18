pragma ComponentBehavior: Bound

import QtQuick
import ChuiIde

// Служебная запись хода (начало шага, «бюджет урезан», заметка контекста):
// такая же строка, как ответ, но с жёлтой кромкой и своей подложкой —
// иначе её не отличить от реплики модели.
FeedRow {
    id: messageRow
    required property string text
    required property var blocks
    required property bool pending

    notice: true
    blockStart: true
    hugText: text

    FeedBody {
        text: messageRow.text
        blocks: messageRow.blocks
        pending: messageRow.pending
        notice: true
        host: messageRow.host
    }
}
