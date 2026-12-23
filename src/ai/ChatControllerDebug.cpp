// Отладочные входы модели: смоук и тесты (CHUI_DEBUG_HOOKS).
// В продукт не входят — ни функций, ни их строк.
//
// Часть ChatController: см. src/ai/ChatControllerPrivate.h и ChatController.h.

#include "ai/ChatController.h"

#include "ai/ChatControllerPrivate.h"

#include <QBuffer>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>

using namespace chui::ai::chatdetail;

#if defined(CHUI_DEBUG_HOOKS)

int ChatController::debugAppend(const QString &kind, const QString &text)
{
    const int row = appendMessage(kind, text);
    // Размышления живут не в text, а в своём поле (см. ThinkingRole): без
    // этого отладочная строка «thinking» осталась бы пустой карточкой.
    if (kind == QLatin1String("thinking") && row >= 0 && row < m_messages.size()) {
        m_messages[row].thinking = text;
        m_messages[row].thinkingMs = 1200;
        const QModelIndex changed = index(row);
        emit dataChanged(changed, changed, {ThinkingRole, ThinkingMsRole});
    }
    return row;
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
void ChatController::debugSeedFeed(const QString &modeArg)
{
    // Режим ленты — параметром (драйвер окна) или из окружения (смоук).
    const QString mode = modeArg.isEmpty() ? qEnvironmentVariable("CHUI_DEBUG_AI_FEED")
                                           : modeArg;
    appendMessage(QStringLiteral("user"),
                  QStringLiteral("Лента чата прыгает при скролле — почему и как поправить "
                                 "автоскролл в HTML-странице ленты?"));

    // "short" — только вопрос и ответ: так на снимке видно пузырь пользователя
    // (иначе лента прокручена вниз и он уходит за верхний край).
    if (mode == QLatin1String("short"))
        return;

    // "prompt" — открытая карточка вопроса: проверка вёрстки поля ответа,
    // нумерации вариантов и автофокуса без живой модели.
    if (mode == QLatin1String("prompt")) {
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

    const QString answer =
        QStringLiteral("## Причина\n"
                       "`scrollTop` двигают раньше, чем **scrollHeight** пересчитан.\n\n"
                       "```js\n"
                       "function stick() {\n"
                       "    el.scrollTop = el.scrollHeight;\n"
                       "}\n"
                       "```\n\n"
                       "- держите низ, только пока `stuck`, иначе историю не прочесть;\n"
                       "- дожимайте низ по `ResizeObserver`, а не по таймеру.\n\n"
                       // Таблица: на снимке видно шапку, выравнивание колонок и границы строк.
                       "| величина | когда читать | цена |\n"
                       "| :--- | :--- | ---: |\n"
                       "| `scrollHeight` | после вставки строки | 1 кадр |\n"
                       "| `stuck` | перед прокруткой | 0 |\n"
                       "| `scrollTop` | в `ResizeObserver` | 1 кадр |");
    // Размышления шага — своя строка ленты (kind "thinking") и своя ступень
    // лестницы: на снимке видно карточку мыслей над ответом.
    const int thinkingRow = appendMessage(QStringLiteral("thinking"), QString());
    m_messages[thinkingRow].thinking =
        QStringLiteral("Смотрю страницу ленты: stick() двигает scrollTop раньше, "
                       "чем scrollHeight пересчитан по новым строкам…");
    m_messages[thinkingRow].thinkingMs = 2400;
    const QModelIndex thinkingChanged = index(thinkingRow);
    emit dataChanged(thinkingChanged, thinkingChanged,
                     {ThinkingRole, ThinkingMsRole, ThinkingExpandedRole});
    appendMessage(QStringLiteral("assistant"), answer);

    // Строка цены шага — в том же виде, что и в живом ходе (ChatUsage):
    // на снимке проверяется её место над карточками и вёрстка.
    ChatUsage::Usage seeded;
    seeded.prompt = 4200;
    seeded.completion = 380;
    seeded.cached = 3600;
    appendMessage(QStringLiteral("usage"), ChatUsage::formatStep(2, seeded));
    appendToolResult(
        QStringLiteral("search_text"),
        QStringLiteral("src/ai/ChatFeedHtml.cpp:1021: return el.scrollHeight - "
                       "el.scrollTop - el.clientHeight;\n"
                       "src/ai/ChatFeedHtml.cpp:1048: el.scrollTop = el.scrollHeight;"),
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

// Разговор из файла: пишем готовую ленту в историю и открываем её. Тот же
// путь у смоук-сценариев CHUI_DEBUG_UI (подтверждение вызова, вложения).
bool ChatController::debugSeedThread(const QString &id, const QJsonObject &meta,
                                     const QJsonArray &feed)
{
    QString error;
    if (!ChatThreads::write(id, QJsonObject{{QStringLiteral("meta"), meta},
                                            {QStringLiteral("messages"), feed}},
                            &error)) {
        qWarning("debugSeedThread %s не записался: %s", qUtf8Printable(id), qUtf8Printable(error));
        return false;
    }
    return openThread(id);
}

namespace {

// Ответ-заготовка: то же, что отдал бы сервер, но без сети. Заранее
// собранное тело (JSON или SSE) — так же, как у подмены в тестах.
class ScriptedReply : public QNetworkReply
{
public:
    explicit ScriptedReply(const QByteArray &body, QObject *parent = nullptr)
        : QNetworkReply(parent)
    {
        m_body.setData(body);
        m_body.open(QIODevice::ReadOnly);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200);
        setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        open(QIODevice::ReadOnly);
        // finished — отложенно: контроллер успевает подключиться к сигналу.
        QMetaObject::invokeMethod(
            this,
            [this] {
                setFinished(true);
                emit finished();
            },
            Qt::QueuedConnection);
    }

    void abort() override {}
    qint64 bytesAvailable() const override
    {
        return m_body.bytesAvailable() + QNetworkReply::bytesAvailable();
    }

protected:
    qint64 readData(char *data, qint64 maxSize) override { return m_body.read(data, maxSize); }

private:
    QBuffer m_body;
};

// Сеть драйвера: ответы по очереди, шаг за шагом. Кончились заготовки —
// пустой объект: финального шага, которого не заказывали, не будет.
class ScriptedNetwork : public QNetworkAccessManager
{
public:
    QStringList replies;

protected:
    QNetworkReply *createRequest(Operation operation, const QNetworkRequest &request,
                                 QIODevice *outgoingData = nullptr) override
    {
        Q_UNUSED(operation);
        Q_UNUSED(request);
        if (outgoingData)
            outgoingData->readAll(); // запрос не нужен, но буфер вычитываем
        const QString body = replies.isEmpty() ? QStringLiteral("{}") : replies.takeFirst();
        return new ScriptedReply(body.toUtf8(), this);
    }
};

} // namespace

void ChatController::debugScriptReplies(const QStringList &bodies)
{
    // Прошлая подмена (если была) — долой: две сети одновременно не нужны.
    if (QObject *old = findChild<QObject *>(QStringLiteral("driverScriptedNetwork"),
                                            Qt::FindDirectChildrenOnly))
        old->deleteLater();
    if (bodies.isEmpty()) {
        setTransport(nullptr);
        return;
    }
    auto *network = new ScriptedNetwork; // без родителя до setParent: класс в анонимном
    network->setObjectName(QStringLiteral("driverScriptedNetwork"));
    network->setParent(this);
    network->replies = bodies;
    setTransport(network);
}

#endif // CHUI_DEBUG_HOOKS
