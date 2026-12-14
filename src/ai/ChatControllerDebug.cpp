// Отладочные входы модели: смоук и тесты (CHUI_DEBUG_HOOKS).
// В продукт не входят — ни функций, ни их строк.
//
// Часть ChatController: см. src/ai/ChatControllerPrivate.h и ChatController.h.

#include "ai/ChatController.h"

#include "ai/ChatControllerPrivate.h"

using namespace chui::ai::chatdetail;

#if defined(CHUI_DEBUG_HOOKS)

int ChatController::debugAppend(const QString &kind, const QString &text)
{
    return appendMessage(kind, text);
}

// Ответ на ask_user без клика: тем же путём, что и кнопка в карточке, —
// отладочная ветка не должна расходиться с рабочей (см. answerPrompt).
bool ChatController::debugAnswerPrompt(const QString &answer)
{
    if (m_promptRow < 0)
        return false;
    answerPrompt(m_promptRow, answer);
    return true;
}

// Срабатывание таймаута без ожидания: часы в тесте не подкрутить, а
// запоздавшее событие прошлого вопроса проверить надо (см. timeoutPrompt).
bool ChatController::debugFirePromptTimeout(bool stale)
{
    if (m_promptRow < 0)
        return false;
    // 0 не выдавался ни одному вопросу: для stale это заведомо чужое поколение.
    timeoutPrompt(stale ? 0 : m_promptSeq);
    return true;
}

// Все виды записей ленты разом: нужны, чтобы проверить вёрстку скриншотом
// (CHUI_DEBUG_AI_FEED=1 CHUI_DEBUG_SHOT=/tmp/feed.png), не тратя токены.
void ChatController::debugSeedFeed()
{
    appendMessage(QStringLiteral("user"),
                  QStringLiteral("Лента чата прыгает при скролле — почему и как поправить "
                                 "автоскролл в ListView?"));

    // "short" — только вопрос и ответ: так на снимке видно пузырь пользователя
    // (иначе лента прокручена вниз и он уходит за верхний край).
    if (qEnvironmentVariable("CHUI_DEBUG_AI_FEED") == QLatin1String("short"))
        return;

    // "prompt" — открытая карточка вопроса: проверка вёрстки поля ответа,
    // нумерации вариантов и автофокуса без живой модели.
    if (qEnvironmentVariable("CHUI_DEBUG_AI_FEED") == QLatin1String("prompt")) {
        m_promptRow = appendPrompt(
            QStringLiteral("Переписать `appendMessage` на общий буфер или оставить как есть?"),
            {QStringLiteral("Переписать"), QStringLiteral("Оставить"),
             QStringLiteral("Сначала покажи план")});
        emit promptPendingChanged();
        // Стадия — как в живом ходу (см. startAskUser): на снимке видно
        // селектор с подсвеченным «инструмент» и подсказку про карточку.
        // Остаток времени — как в живом ходу: на снимке видно шапку
        // карточки со счётчиком.
        m_promptSecondsLeft = m_promptTimeoutMs > 0 ? (m_promptTimeoutMs + 999) / 1000 : -1;
        emit dataChanged(index(m_promptRow), index(m_promptRow), {PromptCountdownRole});
        setTurnPhase(QStringLiteral("tool"));
        setStatus(promptWaitStatus());
        return;
    }

    const QString answer = QStringLiteral(
        "## Причина\n"
        "`positionViewAtEnd()` вызывается раньше, чем **contentHeight** успевает "
        "пересчитаться после вставки строки.\n\n"
        "```qml\n"
        "ListView {\n"
        "    onContentHeightChanged: stickToBottom()\n"
        "}\n"
        "```\n\n"
        "- держите низ только пока `atYEnd`, иначе пользователь не прочтёт историю;\n"
        "- после `Qt.callLater` проверяйте позицию ещё раз.\n\n"
        // Таблица: на снимке видно шапку, выравнивание колонок и границы строк.
        "| свойство | когда читать | цена |\n"
        "| :--- | :--- | ---: |\n"
        "| `contentHeight` | после вставки строки | 1 кадр |\n"
        "| `atYEnd` | перед прокруткой | 0 |\n"
        "| `contentY` | в `onContentHeightChanged` | 1 кадр |");
    const int row = appendMessage(QStringLiteral("assistant"), answer);
    m_messages[row].thinking =
        QStringLiteral("Смотрю делегат: positionViewAtEnd() двигает позицию раньше, "
                       "чем contentHeight пересчитан по новым делегатам…");
    m_messages[row].thinkingMs = 2400;
    m_messages[row].thinkingExpanded = m_settings.density == QLatin1String("detailed");
    const QModelIndex changed = index(row);
    emit dataChanged(changed, changed, {ThinkingRole, ThinkingMsRole, ThinkingExpandedRole});

    // Строка цены шага — в том же виде, что и в живом ходе (ChatUsage):
    // на снимке проверяется её место над карточками и вёрстка.
    ChatUsage::Usage seeded;
    seeded.prompt = 4200;
    seeded.completion = 380;
    seeded.cached = 3600;
    appendMessage(QStringLiteral("usage"), ChatUsage::formatStep(2, seeded));
    appendToolResult(QStringLiteral("search_text"),
                     QStringLiteral("qml/panels/ChatPanel.qml:547: model: messageBody.visible ? "
                                    "messageRow.blocks : []\n"
                                    "qml/panels/ChatPanel.qml:799: visible: messageRow.pending"),
                     180, true);
    appendToolResult(QStringLiteral("read_file"),
                     QStringLiteral("нет такого файла: qml/ChatPane.qml"), 8, false);
    // Карточка ask_user в уже закрытом виде: кнопки на снимке не нужны,
    // а вёрстка вопроса и ответа видна.
    const int promptRow = appendPrompt(
        QStringLiteral("Переписать `appendMessage` на общий буфер или оставить как есть?"),
        {QStringLiteral("Переписать"), QStringLiteral("Оставить"),
         QStringLiteral("Сначала покажи план")});
    m_messages[promptRow].pending = false;
    m_messages[promptRow].promptAnswered = true;
    m_messages[promptRow].promptAnswer = QStringLiteral("Оставить");
    const QModelIndex promptChanged = index(promptRow);
    emit dataChanged(promptChanged, promptChanged,
                     {PendingRole, PromptAnsweredRole, PromptAnswerRole});
    appendMessage(QStringLiteral("error"),
                  QStringLiteral("HTTP 401 · Unauthorized — проверьте ключ в настройках AI."));
}

// Отладочная карточка инструмента (CHUI_DEBUG_UI=chat-tools): шапка с длинной
// сводкой и текст под ней — то, что живой web_fetch приносит с сети. Путь тот
// же, что у шага агента (appendToolResult), поэтому и вёрстка та же.
int ChatController::debugToolResult(const QString &name, const QString &output, int elapsedMs,
                                    bool ok)
{
    return appendToolResult(name, output, elapsedMs, ok);
}

// Порядок ленты текстом: проверяется машинно, потому что глазами видно только
// то, что попало в видимую область.
QString ChatController::debugDumpFeed() const
{
    QString out;
    int lastTool = -1;
    int lastAssistant = -1;
    for (int row = 0; row < m_messages.size(); ++row) {
        const Message &message = m_messages.at(row);
        if (message.kind == QLatin1String("tool"))
            lastTool = row;
        if (message.kind == QLatin1String("assistant") && !message.text.isEmpty())
            lastAssistant = row;
        out += QStringLiteral("%1|%2|pending=%3|tool=%4|%5\n")
                   .arg(row)
                   .arg(message.kind)
                   .arg(int(message.pending))
                   .arg(message.toolName.isEmpty() ? QStringLiteral("-") : message.toolName)
                   .arg(message.text.simplified().left(60));
    }
    // Стадия хода — тоже в дампе: селектор в композере проверяется этим,
    // а не глазами по цвету чипа.
    out += QStringLiteral("PHASE %1\n").arg(m_turnPhase);
    // Ответ хода должен оказаться под его карточками: это и есть проверка.
    out += QStringLiteral("ORDER lastAssistant=%1 lastTool=%2 answerBelowTools=%3\n")
               .arg(lastAssistant)
               .arg(lastTool)
               .arg(int(lastAssistant < 0 || lastTool < 0 || lastAssistant > lastTool));
    return out;
}

#endif // CHUI_DEBUG_HOOKS
