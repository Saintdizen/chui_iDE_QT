pragma ComponentBehavior: Bound

import QtQuick
import ChuiIde

// Ошибка сети или API — отдельная карточка с красной рамкой: иначе она
// неотличима от обычного текста ответа. Во всю ленту, ошибки не прячем
// никогда, в том числе в «Плотной» вёрстке.
FeedRow {
    id: messageRow
    required property string text
    required property var blocks
    required property bool pending

    error: true
    blockStart: true

    FeedBody {
        text: messageRow.text
        blocks: messageRow.blocks
        pending: messageRow.pending
        isError: true
        host: messageRow.host
    }
}
