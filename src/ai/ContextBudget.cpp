#include "ai/ContextBudget.h"

#include "ai/ChatUsage.h"

#include <QHash>
#include <QRegularExpression>
#include <QStringList>
#include <QVector>

namespace ContextBudget {
namespace {

// ANSI-последовательности (цвет, движение курсора, заголовок окна). В контексте
// это байты без смысла, но каждый из них — токен, а цветной вывод `git` и
// сборки состоит из них наполовину.
const QRegularExpression &ansiPattern()
{
    static const QRegularExpression pattern(
        QStringLiteral("\\x1b\\[[0-9;?]*[ -/]*[@-~]|\\x1b[()][A-Z0-9]"));
    return pattern;
}

// Столько одинаковых строк сворачиваем в одну со счётчиком. Порог, а не «две
// подряд»: повтор пары строк в выводе сборки — это данные (две ошибки одного
// шаблона), а сотня одинаковых «Warning: …» — шум.
constexpr int kRepeatFold = 5;
// Строка короче не сворачивается: `}`, `--`, пустые строки в коде — данные.
constexpr int kFoldMinLength = 12;
// Столько подряд обновлений прогресса («Downloading 47%») оставляем последним:
// важен итог, а не каждый кадр.
constexpr int kProgressRun = 3;
// Потолок строк после сжатия и сколько из них — начало вывода. Хвост дороже:
// ошибка сборки и `git diff` печатаются в конце.
constexpr int kCompactMaxLines = 400;
constexpr int kCompactHeadLines = 120;

// Строка без чисел: у обновлений прогресса она одна и та же, меняются только
// цифры и проценты.
QString skeleton(const QString &line)
{
    static const QRegularExpression digits(QStringLiteral("[0-9]+"));
    QString value = line;
    value.remove(digits);
    return value.simplified();
}

QString rightTrimmed(QString value)
{
    while (!value.isEmpty() && (value.endsWith(QLatin1Char(' ')) || value.endsWith(QLatin1Char('\t'))))
        value.chop(1);
    return value;
}

} // namespace

int textTokens(const QString &text)
{
    return ChatUsage::estimateTokens(text);
}

int percentOf(int tokens, int window)
{
    if (window <= 0 || tokens <= 0)
        return 0;
    return int(qint64(tokens) * 100 / window);
}

int triggerPercent(bool promptCache)
{
    return promptCache ? kTriggerPercent : kTriggerPercentPlain;
}

int targetPercent(bool promptCache)
{
    return promptCache ? kTargetPercent : kTargetPercentPlain;
}

int fitAnswerTokens(int asked, int window, int used)
{
    // 0 — «не навязывать»: max_tokens не шлётся вовсе (см. buildBody).
    if (asked <= 0)
        return 0;
    // Окно неизвестно — спорить не с чем.
    if (window <= 0)
        return asked;
    // Остаток окна после вопроса: ответ и размышления живут в том же окне.
    // Минус — значит вопрос уже не влезает; тогда даём kMinAnswer и ждём, что
    // сжатие (порог 75%) сработает на следующем шаге, а не 400 вместо ответа.
    const int room = window - qMax(0, used);
    return qBound(kMinAnswer, asked, qMax(kMinAnswer, room));
}

int windowForModel(const QString &model)
{
    // Таблица по документации провайдеров (окно входа, токенов). Значения
    // округлены вниз до «безопасного» окна: у DeepSeek заявлено 128K, но
    // max_tokens ответа входит в тот же бюджет.
    struct Entry
    {
        const char *needle;
        int window;
    };
    static const Entry table[] = {
        {"deepseek", 128000}, {"gpt-4.1", 1000000}, {"gpt-4o", 128000},
        {"gpt-4", 128000},    {"gpt-3.5", 16385},   {"o4-", 200000},
        {"o3-", 200000},      {"claude", 200000},   {"gemini", 1000000},
        {"qwen", 131072},     {"mistral", 32768},   {"mixtral", 32768},
        {"llama-3.1", 131072}, {"llama3", 8192},    {"llama-3", 8192},
        {"llama", 4096},      {"phi", 4096},
    };
    const QString id = model.trimmed().toLower();
    if (id.isEmpty())
        return 32768;
    for (const Entry &entry : table) {
        if (id.contains(QLatin1String(entry.needle)))
            return qMax(kMinWindow, entry.window);
    }
    // Неизвестная модель: безопасная середина, а не «сколько угодно».
    // Точное окно знает человек — CHUI_AI_CONTEXT_TOKENS перекрывает таблицу.
    return 32768;
}

int messageTokens(const QJsonObject &message)
{
    // Роль и разметка сообщения: сервер считает не только сам текст.
    int tokens = 4;
    const QJsonValue content = message.value(QStringLiteral("content"));
    if (content.isString()) {
        tokens += textTokens(content.toString());
    } else if (content.isArray()) {
        // Массив частей: текст считаем текстом, картинка в low detail — 85
        // токенов у OpenAI-совместимых серверов (та же цифра у ChatImages).
        for (const QJsonValue &part : content.toArray()) {
            const QJsonObject object = part.toObject();
            if (object.value(QStringLiteral("type")).toString() == QLatin1String("text"))
                tokens += textTokens(object.value(QStringLiteral("text")).toString());
            else
                tokens += 85;
        }
    }
    const QJsonArray calls = message.value(QStringLiteral("tool_calls")).toArray();
    for (const QJsonValue &call : calls) {
        const QJsonObject object = call.toObject();
        const QJsonObject function = object.value(QStringLiteral("function")).toObject();
        // id вызова — не служебное поле транспорта: сервер пишет его в запрос
        // дважды (здесь и в tool_call_id ответа), у DeepSeek это 32 символа на
        // каждую сторону. Без него шаг с вызовом занижался на 13%.
        tokens += textTokens(object.value(QStringLiteral("id")).toString()) +
                  textTokens(function.value(QStringLiteral("name")).toString()) +
                  textTokens(function.value(QStringLiteral("arguments")).toString()) +
                  kToolCallOverhead;
    }
    // Ответ инструмента ссылается на вызов тем же id и стоит дороже обычного
    // сообщения: кроме текста сервер считает ссылку и обёртку ответа.
    const QString callId = message.value(QStringLiteral("tool_call_id")).toString();
    if (!callId.isEmpty())
        tokens += textTokens(callId) + kToolResultOverhead;
    return tokens;
}

int messagesTokens(const QJsonArray &messages)
{
    int tokens = 0;
    for (const QJsonValue &value : messages)
        tokens += messageTokens(value.toObject());
    return tokens;
}

// Схема инструментов едет модели на каждом шаге цикла: платится её текст,
// разовая обвязка за наличие tools и по kToolOverhead на инструмент. Пустая
// схема бесплатна: инструментов нет — обвязке неоткуда взяться.
int toolSchemaTokens(const QJsonArray &schema)
{
    if (schema.isEmpty())
        return 0;
    return textTokens(QString::fromUtf8(QJsonDocument(schema).toJson(QJsonDocument::Compact))) +
           kToolsBase + kToolOverhead * int(schema.size());
}

QString compactCommandOutput(const QString &text)
{
    if (text.isEmpty())
        return text;

    // 1. ANSI — прочь, прогресс-строки разворачиваем: кадр перезаписывается
    //    через \r, и без этого в тексте остались бы все кадры подряд.
    QString clean = text;
    clean.remove(ansiPattern());
    QStringList lines;
    const QStringList raw = clean.split(QLatin1Char('\n'));
    lines.reserve(raw.size());
    for (const QString &line : raw) {
        QString value = line;
        const int lastReturn = value.lastIndexOf(QLatin1Char('\r'));
        if (lastReturn >= 0)
            value = value.mid(lastReturn + 1);
        lines.append(rightTrimmed(value));
    }

    // 2. Повторы по всему выводу: первое вхождение остаётся со счётчиком,
    //    остальные — шум. Считаем заранее, иначе счётчик неоткуда взять.
    QHash<QString, int> totals;
    for (const QString &line : lines) {
        if (line.size() >= kFoldMinLength)
            ++totals[line];
    }
    QStringList unique;
    QHash<QString, int> seen;
    for (const QString &line : lines) {
        const int total = totals.value(line, 0);
        if (total >= kRepeatFold && line.size() >= kFoldMinLength) {
            if (++seen[line] == 1)
                unique.append(line + QStringLiteral("   ← та же строка ещё %1 раз").arg(total - 1));
            continue;
        }
        unique.append(line);
    }

    // 3. Обновления прогресса подряд: одна и та же строка без чисел. Оставляем
    //    последний кадр — он и есть итог (100%, «готово»).
    QStringList compacted;
    int index = 0;
    while (index < unique.size()) {
        const QString first = unique.at(index);
        const QString base = skeleton(first);
        const bool countable = first.size() >= kFoldMinLength && !base.isEmpty() && base != first;
        int end = index + 1;
        if (countable) {
            while (end < unique.size() && unique.at(end).size() >= kFoldMinLength
                   && skeleton(unique.at(end)) == base)
                ++end;
        }
        const int run = end - index;
        if (countable && run > kProgressRun) {
            compacted.append(QStringLiteral("… обновлений прогресса пропущено: %1").arg(run - 1));
            compacted.append(unique.at(end - 1));
        } else {
            for (int i = index; i < end; ++i)
                compacted.append(unique.at(i));
        }
        index = end;
    }

    // 4. Потолок строк: голова и хвост, середина — счётчиком.
    if (compacted.size() > kCompactMaxLines) {
        const int tail = kCompactMaxLines - kCompactHeadLines;
        QStringList capped = compacted.mid(0, kCompactHeadLines);
        capped.append(QStringLiteral("… пропущено строк вывода: %1 …")
                          .arg(compacted.size() - kCompactMaxLines));
        capped.append(compacted.mid(compacted.size() - tail));
        compacted = capped;
    }
    return compacted.join(QLatin1Char('\n'));
}

Cut dropOldest(const QJsonArray &messages, int keepTokens)
{
    Cut cut;
    if (messages.isEmpty())
        return cut;
    // Цена каждого сообщения считается один раз: до правки массив проходился
    // дважды (сначала сумма, потом по группам), а на длинном шаге это была
    // вторая полная оценка токенов — самая дорогая часть сжатия.
    const int count = int(messages.size());
    QVector<int> cost(count, 0);
    int total = 0;
    for (int i = 0; i < count; ++i) {
        cost[i] = messageTokens(messages.at(i).toObject());
        total += cost[i];
    }
    if (total <= keepTokens)
        return cut;

    // Границы групп: группа начинается с сообщения, которое не `tool`, и тянет
    // за собой все ответы своих инструментов. Хвост `tool` без начала группы
    // (так бывает у оборванного шага) приклеивается к предыдущей группе.
    QVector<int> starts;
    starts.reserve(messages.size());
    for (int i = 0; i < messages.size(); ++i) {
        if (messages.at(i).toObject().value(QStringLiteral("role")).toString() !=
            QLatin1String("tool"))
            starts.append(i);
    }
    if (starts.isEmpty())
        return cut; // только ответы инструментов: резать нечего — начало потеряно

    int keepFrom = messages.size();
    int kept = 0;
    for (int group = starts.size() - 1; group >= 0; --group) {
        const int from = starts.at(group);
        const int to = group + 1 < starts.size() ? starts.at(group + 1) : messages.size();
        int groupTokens = 0;
        for (int i = from; i < to; ++i)
            groupTokens += cost.at(i);
        // Последняя группа остаётся всегда: без неё шаг продолжать нечем.
        if (keepFrom < messages.size() && kept + groupTokens > keepTokens)
            break;
        keepFrom = from;
        kept += groupTokens;
    }
    if (keepFrom <= 0)
        return cut; // влезает только всё целиком

    for (int i = 0; i < messages.size(); ++i) {
        if (i < keepFrom)
            cut.dropped.append(messages.at(i));
        else
            cut.kept.append(messages.at(i));
    }
    return cut;
}

} // namespace ContextBudget
