pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// «Информация о сессии»: чем сейчас работает агент, сколько токенов ушло
// в этом ходе и сколько денег осталось на счёте провайдера.
// Цену за миллион токенов не считаем: ставки меняются, а у Ollama/llama.cpp
// они нулевые. DeepSeek сам отдаёт остаток (GET /user/balance) — его и
// показываем, а всё, что сервер не сообщил, остаётся «неизвестно»,
// а не нулём.
AppDialog {
    id: sheet

    title: qsTr("Информация о сессии")
    acceptText: qsTr("Закрыть")
    showCancel: false
    implicitWidth: 480
    // Ниже счётчика баланса появилась карточка контекста: окно держит и её.
    implicitHeight: 560

    // Контроллер чата (синглтон QML). Свойство, а не прямое обращение к типу:
    // так лист можно открыть и в отладочной сцене с подменённым контроллером.
    property var chat: ChatController

    // Пилюли композера приходят каноническими строками — в окне они читаются
    // по-русски, иначе «ask · full · auto» ничего не объясняет.
    function modeLabel(value) {
        if (value === "agent")
            return qsTr("агент")
        if (value === "plan")
            return qsTr("план")
        return qsTr("вопрос")
    }

    function accessLabel(value) {
        return value === "full" ? qsTr("полный") : qsTr("спрашивать")
    }

    function effortLabel(value) {
        if (value === "low")
            return qsTr("низкая")
        if (value === "medium")
            return qsTr("средняя")
        if (value === "high")
            return qsTr("высокая")
        return qsTr("авто")
    }

    // Строки окна: пара «подпись — значение». Пересобираются сами, когда
    // свойства контроллера меняются (у каждого есть NOTIFY).
    readonly property var rows: {
        const c = sheet.chat
        if (!c)
            return []
        return [
            { label: qsTr("Модель"), value: c.modelName },
            { label: qsTr("Сервер"), value: c.baseUrl },
            { label: qsTr("Режим"), value: modeLabel(c.mode) + " · доступ: "
                                             + accessLabel(c.access) + " · глубина: "
                                             + effortLabel(c.effort) },
            { label: qsTr("Ключ"), value: c.configured ? qsTr("задан") : qsTr("не задан") },
            { label: qsTr("Проект"), value: c.projectRoot.length > 0 ? c.projectRoot
                                                                     : qsTr("не открыт") },
            { label: qsTr("Токены хода"), value: c.turnUsageText.length > 0
                                               ? c.turnUsageText
                                               : qsTr("хода ещё не было") },
                    // Итог по всему разговору, а не по ходу: считается по строкам ленты,
                    // поэтому виден и после переключения треда (см. ai/ChatThreads).
                    { label: qsTr("Токены треда"), value: c.threadUsageText.length > 0
                                                          ? c.threadUsageText
                                                          : qsTr("разговор пуст") }
                ]
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 10

        Repeater {
            model: sheet.rows

            delegate: RowLayout {
                id: infoRow
                required property var modelData
                Layout.fillWidth: true
                spacing: 12

                Label {
                    Layout.preferredWidth: 96
                    text: infoRow.modelData.label
                    color: Theme.textTertiary
                    font.pixelSize: 11
                }

                Label {
                    // Путь сервера и проекта бывает длинным — переносим,
                    // а не обрезаем: именно его чаще всего и сверяют.
                    Layout.fillWidth: true
                    text: infoRow.modelData.value
                    color: Theme.text
                    font.pixelSize: 11
                    wrapMode: Text.WrapAnywhere
                }
            }
        }

        // Контекст запроса: сколько токенов уйдёт следующим запросом и сколько
        // влезает в окно модели. Сжатие освобождает окно, не трогая ленту:
        // на экране остаётся вся переписка, из запроса уходит её часть.
        // Цифра «≈» — оценка без токенизатора, а не usage сервера.
        Rectangle {
            Layout.fillWidth: true
            Layout.topMargin: 4
            implicitHeight: contextColumn.implicitHeight + 24
            radius: Theme.radius
            color: Theme.panel
            border.width: 1
            border.color: Theme.border

            ColumnLayout {
                id: contextColumn
                anchors.fill: parent
                anchors.margins: 12
                spacing: 6

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Контекст запроса")
                        color: Theme.textTertiary
                        font.pixelSize: 11
                    }

                    AppButton {
                        text: qsTr("Сжать контекст")
                        implicitHeight: 22
                        // Сжимать нечего или сеть не настроена — кнопка гаснет:
                        // клик по ней ничего не сделал бы.
                        enabled: sheet.chat && sheet.chat.canCompact
                        opacity: enabled ? 1 : 0.5
                        onClicked: if (sheet.chat) sheet.chat.compactNow()
                    }
                }

                Label {
                    Layout.fillWidth: true
                    text: sheet.chat && sheet.chat.contextText.length > 0
                          ? sheet.chat.contextText
                          : qsTr("окно модели неизвестно")
                    color: Theme.text
                    font.pixelSize: 13
                    font.variableAxes: Theme.boldAxes
                    wrapMode: Text.Wrap
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Порог автосжатия — 75% окна: дальше старые сообщения "
                               + "заменяются сводкой модели, а лента остаётся целиком.")
                    color: Theme.textTertiary
                    font.pixelSize: 10
                    wrapMode: Text.Wrap
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.topMargin: 4
            implicitHeight: balanceColumn.implicitHeight + 24
            radius: Theme.radius
            color: Theme.panel
            border.width: 1
            border.color: Theme.border

            ColumnLayout {
                id: balanceColumn
                anchors.fill: parent
                anchors.margins: 12
                spacing: 6

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Счёт у провайдера")
                        color: Theme.textTertiary
                        font.pixelSize: 11
                    }

                    AppButton {
                        text: qsTr("Обновить")
                        implicitHeight: 22
                        // Пока запрос в полёте, второй не нужен: старый ответ
                        // всё равно отбросится, а кнопка мигала бы зря.
                        enabled: sheet.chat && !sheet.chat.balanceBusy
                        onClicked: if (sheet.chat) sheet.chat.refreshBalance()
                    }
                }

                Label {
                    Layout.fillWidth: true
                    text: sheet.chat && sheet.chat.balanceText.length > 0
                          ? sheet.chat.balanceText
                          : qsTr("остаток неизвестен")
                    color: sheet.chat && sheet.chat.balanceText.length > 0 ? Theme.text
                                                                           : Theme.textTertiary
                    font.pixelSize: 13
                    font.variableAxes: (sheet.chat && sheet.chat.balanceText.length > 0) ? Theme.boldAxes : Theme.textAxes
                    wrapMode: Text.Wrap
                }

                // Пояснение: «спрашиваю…», ошибка связи или «сервер не отдаёт
                // остаток». Пусто — значит всё в порядке, строки нет.
                Label {
                    Layout.fillWidth: true
                    visible: text.length > 0
                    text: sheet.chat ? sheet.chat.balanceNote : ""
                    color: Theme.textTertiary
                    font.pixelSize: 10
                    wrapMode: Text.Wrap
                }
            }
        }

        Item { Layout.fillHeight: true }

        Label {
            Layout.fillWidth: true
            text: qsTr("Токены считает сервер (usage в ответе), остаток — он же: "
                       + "/user/balance. Ставки за миллион токенов не выводятся — "
                       + "у локальных серверов их нет, а у облачных они меняются.")
            color: Theme.textTertiary
            font.pixelSize: 10
            wrapMode: Text.Wrap
        }
    }

    // Открыли окно — сразу спросили остаток: цифра нужна свежая, а не та,
    // что осталась с прошлого раза.
    onOpened: if (sheet.chat) sheet.chat.refreshBalance()
}
