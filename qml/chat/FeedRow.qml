pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import ChuiIde

// Оболочка строки ленты: ширина, появление, пузырь и колонка содержимого.
//
// Вид записи выбирает DelegateChooser ленты (см. ChatPanel) — у каждого вида
// свой файл (FeedUserRow, FeedAnswerRow, FeedStepRow, FeedPromptRow,
// FeedUsageRow, FeedNoticeRow, FeedErrorRow). Оболочка у них общая, поэтому
// геометрия, пузырь и подсветка найденного живут здесь, а вид
// сообщает только своё: свой ли пузырь (mine), служебная ли строка (notice,
// error), текст для «обнимающей» ширины (hugText) и нужна ли отбивка сверху
// (blockStart).
//
// Содержимое вида кладётся детьми: они уезжают в колонку пузыря
// (default-свойство content).
Item {
    id: messageRow

    // Строка ленты (перевёрнутой: 0 — свежая запись) и настоящий номер
    // записи у контроллера — по нему делегат и зовёт ChatController.
    required property int index
    required property int sourceRow
    // Номера строк шага: у лестницы sourceRow — самая свежая ступень, а
    // совпадение поиска может лежать в любой из них.
    required property var stepRows

    // Свой пузырь справа — только у реплики пользователя.
    property bool mine: false
    // Служебное уведомление хода: серая строка в рамке, без markdown.
    property bool notice: false
    // Ошибка сети/API — отдельная карточка с красной рамкой: иначе она
    // неотличима от обычного текста ответа.
    property bool error: false
    // Строка убрана «Плотной» темой: остаются ошибки и сам ответ.
    property bool folded: false
    // Перед строкой начинается новая «смысловая» реплика — отбить её сверху.
    property bool blockStart: false
    // Текст для «обнимающей» ширины пузыря (свой пузырь и notice).
    property string hugText: ""

    default property alias content: bubbleColumn.data
    // Действия вида под карточкой: оболочка ставит их строкой под пузырём у
    // правого края. Внутри пузыря кнопки съедали его воздух и спорили с
    // текстом реплики — за карточкой они читаются как «что можно сделать с
    // этим сообщением».
    property alias footer: footerRow.data

    // Панель чата и сама лента: свои id в чужой файл не переезжают, поэтому
    // их отдаёт вью (ChatPanel::host, свойство на самой ленте).
    // Члена host у типа ListView нет, поэтому читаем его как свойство объекта:
    // обращение к несуществующему члену типа qmllint справедливо ругает (P1.9).
    readonly property var host: viewHost(ListView.view)
    readonly property var feed: ListView.view

    function viewHost(view) {
        return view ? view.host : null
    }

    // Плоское полотно: ответ агента, карточка вопроса, цена шага — без
    // пузыря и без полей, во всю ленту. Пузырь остаётся у своего вопроса,
    // у уведомления и у ошибки.
    readonly property bool flat: !mine && !notice && !error

    width: feed ? feed.width : 0

    // Появление строки: свежая (её только что дописали в конец) въезжает на
    // 6 px снизу и проявляется. Свойство анимирует NumberAnimation ниже, а
    // раскладку двигает Translate: список считает по height и прыжков не видит.
    property real reveal: 1
    readonly property bool fresh: feed ? feed.freshRow === index && index >= 0 : false
    // Момент у делегата разный: старый ловит смену индекса (reuseItems),
    // новый — своё создание. Поэтому и обработчик, и onCompleted: какой из
    // двух сработает раньше, тот и запустит въезд.
    function playReveal() {
        if (!fresh)
            return
        reveal = 0
        revealAnim.restart()
    }
    onFreshChanged: {
        if (fresh) {
            playReveal()
        } else if (revealAnim.running) {
            // Свежая строка перестала быть нулевой, пока въезжала: доводим
            // проявление сразу. Иначе делегат с недоехавшей прозрачностью
            // уходит в пул (reuseItems) и возвращается чужой строкой — та
            // мигает полупрозрачной.
            revealAnim.stop()
            reveal = 1
        }
    }
    Component.onCompleted: playReveal()
    opacity: reveal
    transform: Translate { y: (1 - messageRow.reveal) * 6 }
    NumberAnimation {
        id: revealAnim
        target: messageRow
        property: "reveal"
        from: 0
        to: 1
        duration: 180
        easing.type: Easing.OutCubic
    }

    // Ритм ленты: 12 px даёт шаг вьюхи (rowSpacing), ещё 4 добавляем в
    // начале новой «смысловой» реплики — итого 16 между вопросом и ответом,
    // но 12 внутри одной реплики. Первая строка ленты — та, что у контроллера
    // нулевая (в перевёрнутой ленте это последняя). Шаг держит сама строка, а
    // не spacing списка: свёрнутая строка нулевой высоты иначе добавляла бы
    // свои 8–12 px поверх соседних.
    readonly property int topGap: sourceRow === 0 ? 0
                                                  : (feed ? feed.rowSpacing : 0) + (blockStart ? 4 : 0)
    height: visible ? topGap + bubble.height + footerRow.height : 0
    visible: !folded

    // Натуральная ширина реплики для «обнимающих» карточек (свой пузырь и
    // notice). implicitWidth Column для этого не годится: ширина детей
    // задаётся от родителя, поэтому колонка мерила нули (Rect → Column → Item
    // → Label сходились в 0, пузырь сжимался до 16 px, текст пользователя не
    // рисовался вовсе). Отдельный невидимый Label считает implicitWidth от
    // строки, от раскладки не зависит — цикла нет.
    readonly property real hugWidth: measurer.implicitWidth

    Label {
        id: measurer
        visible: false
        // Меряем только «обнимающие» карточки: плоскому тексту мерить нечего
        // (он и так во всю ленту), а его строка бывает огромной (вывод
        // инструмента).
        text: messageRow.mine || messageRow.notice ? messageRow.hugText : ""
        textFormat: Text.PlainText
        wrapMode: Text.NoWrap
        font.family: Theme.uiFont
        font.pixelSize: messageRow.mine ? Theme.chatFontSize
                                        : Theme.chatSecondaryFontSize
    }
    readonly property bool searchHit: {
        const hit = messageRow.host ? messageRow.host.searchHitRow : -1
        if (hit < 0)
            return false
        if (hit === messageRow.sourceRow)
            return true
        const rows = messageRow.stepRows
        return rows !== undefined && rows !== null && rows.indexOf(hit) >= 0
    }

    Rectangle {
        objectName: "searchHitFrame"
        visible: messageRow.searchHit
        anchors.fill: bubble
        radius: bubble.topLeftRadius
        color: "transparent"
        border.width: 1
        border.color: Theme.accent
        z: 3
    }

    Rectangle {
        id: bubble
        // Ширина у всех веток — ОДНА привязка (см. width ниже). Анкоры только
        // по вертикали и по стороне выравнивания.
        anchors.top: parent.top
        anchors.topMargin: messageRow.topGap
        anchors.right: messageRow.mine ? parent.right : undefined
        anchors.left: messageRow.mine ? undefined : parent.left

        // Внутренние поля пузыря: у своего — по 6 px со всех сторон (плотная
        // плашка вокруг текста), у служебных карточек — 14×12 под мелкий
        // шрифт ленты. У плоского полотна полей нет — воздух даёт отступ
        // самого ListView.
        readonly property bool flat: messageRow.flat
        readonly property int padH: flat ? 0 : (messageRow.mine ? 6 : 14)
        readonly property int padV: flat ? 0 : (messageRow.mine ? 6 : 12)

        // Плоское полотно и карточка ошибки — во всю ленту, «обнимающие» —
        // по измеренному тексту, но не шире 82% (иначе пузырь съедает воздух
        // и лента читается как простыня).
        width: messageRow.flat || messageRow.error
               ? messageRow.width
               : Math.min(Math.ceil(messageRow.hugWidth) + 2 + 2 * padH,
                          Math.round(messageRow.width * 0.82))
        height: bubbleColumn.implicitHeight + 2 * padV
        // Радиусы: у пузыря пользователя все четыре угла одинаково малые —
        // хвоста нет, сторону реплики задаёт выравнивание.
        topLeftRadius: messageRow.mine ? Theme.chatBubbleRadius : Theme.chatCardRadius
        topRightRadius: messageRow.mine ? Theme.chatBubbleRadius : Theme.chatCardRadius
        bottomLeftRadius: messageRow.mine ? Theme.chatBubbleRadius : Theme.chatCardRadius
        bottomRightRadius: messageRow.mine ? Theme.chatBubbleRadius : Theme.chatCardRadius
        // Свой пузырь — сплошная серая заливка и никакого градиента: он один
        // в ленте, и плашка сразу отделяет вопрос от ответа. Обводки нет ни у
        // него, ни у служебных подложек — форму держат заливка и радиусы.
        color: messageRow.mine ? Theme.chatBubble
                               : messageRow.notice ? Theme.surfacePopup
                                                   : messageRow.error ? Theme.chatErrorFill
                                                                      : "transparent"
        border.width: 0

        Column {
            id: bubbleColumn
            anchors.top: parent.top
            anchors.topMargin: bubble.padV
            anchors.left: parent.left
            anchors.leftMargin: bubble.padH
            // Ширина ОДИН раз и только здесь, и только от пузыря: дети
            // считают ширину от Column, Column от детей, и такой цикл уходил
            // в 0 (текст не рисовался).
            width: Math.max(0, bubble.width - 2 * bubble.padH)
            topPadding: 0
            bottomPadding: 0
            leftPadding: 0
            rightPadding: 0
            spacing: 6
        }
    }

    // Строка действий под пузырём: то, что вид положил в footer, встаёт под
    // карточкой у правого края. Высота нулевая, пока действий нет, — тогда
    // оболочка не отличается от строки без них.
    Row {
        id: footerRow
        anchors.top: bubble.bottom
        anchors.topMargin: visible ? 4 : 0
        anchors.right: parent.right
        spacing: 2
        height: visible ? implicitHeight : 0
        visible: children.length > 0
    }
}
