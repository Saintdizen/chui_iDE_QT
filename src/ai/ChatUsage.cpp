#include "ai/ChatUsage.h"

#include <QJsonValue>
#include <QStringList>

namespace {

// Число из поля: часть прокси отдаёт счётчики строками, и toInt() у QJsonValue
// вернул бы ноль. Первое непустое из списка имён — имена у провайдеров разные.
int firstInt(const QJsonObject &object, const QStringList &keys)
{
    for (const QString &key : keys) {
        const QJsonValue value = object.value(key);
        int number = 0;
        if (value.isDouble())
            number = value.toInt();
        else if (value.isString())
            number = value.toString().toInt();
        if (number > 0)
            return number;
    }
    return 0;
}

// «1500 ток. (1200 → 300 · из кэша 1000 · размышления 200)» — общая часть
// строк хода и шага: формат не должен разъезжаться между ними.
QString formatCounts(const ChatUsage::Usage &usage)
{
    QString text = QStringLiteral("%1 ток. (%2 → %3")
                       .arg(usage.total())
                       .arg(usage.prompt)
                       .arg(usage.completion);
    if (usage.cached > 0)
        text += QStringLiteral(" · из кэша %1").arg(usage.cached);
    if (usage.reasoning > 0)
        text += QStringLiteral(" · размышления %1").arg(usage.reasoning);
    return text + QLatin1Char(')');
}

} // namespace

namespace ChatUsage {

Usage &Usage::operator+=(const Usage &other)
{
    prompt += other.prompt;
    completion += other.completion;
    cached += other.cached;
    reasoning += other.reasoning;
    reported += other.reported;
    return *this;
}

Usage parse(const QJsonObject &usage)
{
    Usage result;
    if (usage.isEmpty())
        return result;

    // prompt_tokens — OpenAI, input_tokens — прокси Anthropic-стиля,
    // prompt_eval_count — Ollama, tokens_evaluated — старый llama.cpp.
    result.prompt = firstInt(usage, {QStringLiteral("prompt_tokens"),
                                     QStringLiteral("input_tokens"),
                                     QStringLiteral("prompt_eval_count"),
                                     QStringLiteral("tokens_evaluated")});
    result.completion = firstInt(usage, {QStringLiteral("completion_tokens"),
                                         QStringLiteral("output_tokens"),
                                         QStringLiteral("eval_count"),
                                         QStringLiteral("tokens_predicted")});

    // Кэш: OpenAI кладёт его вложенно, DeepSeek — плоским счётчиком попаданий.
    // Живой ответ DeepSeek (deepseek-flash, deepseek-v4-pro) присылает оба
    // представления сразу и с одним числом, поэтому берём первое непустое:
    // сложи мы их — кэш удвоился бы. prompt_cache_miss_tokens не разбираем:
    // это prompt минус попадания, отдельного поля в Usage ему не нужно.
    result.cached = firstInt(usage.value(QStringLiteral("prompt_tokens_details")).toObject(),
                             {QStringLiteral("cached_tokens")});
    if (result.cached == 0)
        result.cached = firstInt(usage, {QStringLiteral("prompt_cache_hit_tokens"),
                                         QStringLiteral("cache_read_input_tokens")});
    // Кэш — часть prompt, а не добавка к нему: сервер, присылающий его сверх,
    // не должен раздувать «стоимость» хода.
    if (result.prompt > 0 && result.cached > result.prompt)
        result.cached = result.prompt;

    result.reasoning = firstInt(usage.value(QStringLiteral("completion_tokens_details")).toObject(),
                                {QStringLiteral("reasoning_tokens")});
    result.reported = firstInt(usage, {QStringLiteral("total_tokens")});
    return result;
}

Usage fromReply(const QJsonObject &root)
{
    const QJsonObject usage = root.value(QStringLiteral("usage")).toObject();
    if (!usage.isEmpty())
        return parse(usage);
    // Локальные серверы (Ollama, старый llama.cpp) кладут счётчики в корень
    // ответа — тогда объект usage пуст, а токены всё равно известны.
    return parse(root);
}

QString formatTurn(const Usage &turn, int attachmentTokens)
{
    QString text = turn.isEmpty() ? QString()
                                  : QStringLiteral("ход: ") + formatCounts(turn);
    if (attachmentTokens <= 0)
        return text;
    return text.isEmpty()
               ? QStringLiteral("вложения ≈ %1 ток.").arg(attachmentTokens)
               : text + QStringLiteral(" · вложения ≈ %1").arg(attachmentTokens);
}

QString formatStep(int step, const Usage &usage)
{
    if (usage.isEmpty())
        return QString();
    return QStringLiteral("шаг %1 · %2").arg(step).arg(formatCounts(usage));
}

int estimateTokens(const QString &text)
{
    // Считаем не байты, а символы: UTF-8 кириллица — два байта на букву, и по
    // байтам оценка раздулась бы вдвое относительно латиницы. Для кода и
    // латинского текста токенизаторы дают в среднем ≈4 символа на токен, для
    // кириллицы ≈2 — русские промпты дороже при том же числе символов.
    int ascii = 0;
    int wide = 0;
    for (const QChar character : text) {
        if (character.unicode() < 128)
            ++ascii;
        else
            ++wide;
    }
    return (ascii + 3) / 4 + (wide + 1) / 2;
}

} // namespace ChatUsage
