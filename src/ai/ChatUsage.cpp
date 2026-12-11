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

// Классы серий для estimateTokens: BPE склеивает символы в группы, и цена
// зависит от группы, а не от отдельного символа.
enum Kind { Latin, Wide, Digit, Punct, Space, Newline };

Kind kindOf(QChar character)
{
    if (character == QLatin1Char('\n'))
        return Newline;
    // Пробелы, кроме перевода строки: одиночный пробел токенизатор приклеивает
    // к следующему слову, а серия (отступ) стоит отдельных токенов.
    if (character.isSpace())
        return Space;
    if (character.isLetter())
        return character.unicode() < 128 ? Latin : Wide;
    if (character.isDigit())
        return Digit;
    return Punct;
}

// Веса — промилле токена на символ серии, подобранные по настоящим
// токенизаторам (подробности — в estimateTokens).
constexpr int kLatinRun = 848;        // слово латиницы: ≈0.85 токена
constexpr int kLatinChar = 3;         //   и по 0.003 на символ
constexpr int kLatinCharOver8 = 142;  //   и 0.14 на символ длиннее восьми
constexpr int kWideRun = 683;         // слово кириллицы
constexpr int kWideChar = 296;        //   ≈0.3 токена на символ (cl100k дороже, o200k дешевле)
constexpr int kWideCharOver8 = 5;
constexpr int kDigitRun = 1594;       // число: ≈1.6 токена на серию цифр
constexpr int kDigitChar = 152;
constexpr int kPunctRun = 695;        // группа пунктуации: ≈0.7 токена
constexpr int kPunctChar = 51;
constexpr int kSpaceRun = 1093;       // отступ: серия из двух и более пробелов
constexpr int kSpaceChar = 21;
constexpr int kNewline = 798;         // перевод строки: ≈0.8 токена

// Серия из одного и того же символа — не слово, а данные: padding, разделитель,
// «хвост» base64 или хеша. Токенизатор склеивает её своими токенами, и цена
// символа в ней другая — поэтому словарные веса выше к ней не применяются.
// Сколько символов покрывает один токен, промилле на символ — живьём на
// DeepSeek (deepseek-flash): латиница 8 (4000 'x' — 500 токенов), цифры 3
// (1000 '7' — 334), кириллица 1 (4000 'я' — 4000, у cl100k так же),
// пунктуация до 64 (1000 '=' — 17). Порог у пунктуации грубее: 100 дефисов
// стоят 3 токена (30‰ на символ), и до сотни символов слово-линейка ближе.
// Серия «одного символа» — от девяти символов: короче это `aa` и `--`, слова.
constexpr int kRepeatFrom = 9;
constexpr int kRepeatLatin = 125;
constexpr int kRepeatWide = 1000;
constexpr int kRepeatDigit = 334;
constexpr int kRepeatPunctFrom = 64;
constexpr int kRepeatPunct = 16;

// Цена символа в серии из одного и того же символа, промилле; ноль — серия
// считается как слово (короткая она или неоднородная).
int repeatRate(Kind kind, int length)
{
    switch (kind) {
    case Latin: return length >= kRepeatFrom ? kRepeatLatin : 0;
    case Wide: return length >= kRepeatFrom ? kRepeatWide : 0;
    case Digit: return length >= kRepeatFrom ? kRepeatDigit : 0;
    case Punct: return length >= kRepeatPunctFrom ? kRepeatPunct : 0;
    case Space:
    case Newline: break;
    }
    return 0;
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
    // Без токенизатора, но по его арифметике: BPE склеивает символы в серии —
    // слово латиницы, слово кириллицы, число, группу пунктуации, отступ — и
    // платит за серию, а не за символ. Поэтому идём по сериям одного класса.
    //
    // Веса (промилле токена, целые — без плавающей точки и без накопления
    // погрешности) подобраны МНК на текстах этого проекта: 105 файлов,
    // 1.58 млн символов C++, QML, Markdown и тестов, счёт по среднему из двух
    // настоящих токенизаторов — cl100k_base и o200k_base. Оценка не изображает
    // конкретный токенизатор: в cl100k кириллица вдвое дороже, чем в o200k,
    // и одна цифра на оба сразу — компромисс. Замер на кусках по ~1500
    // символов: средняя ошибка ≈5% относительно cl100k и ≈10% относительно
    // o200k; прежняя формула «4 символа латиницы, 2 кириллицы» на том же
    // материале переоценивала на 10% и 24% (ошибка 17% и 29% на кусок).
    //
    // Серия из одного и того же символа считается не по этой линейке, а по
    // измеренной цене группы (repeatRate): на 4000 'x' слово-линейка давала 591
    // против живых 501 — сжатие срабатывало раньше срока, а на 4000 'я' давала
    // 1229 против живых 4000 — это уже небезопасная сторона. Цена группы зависит
    // от самого символа, а не от класса: у редких букв она короче (4000 'q'
    // живьём 2000 против 510 по линейке), и это единственное место, где оценка
    // может занизить — словаря токенизатора у нас нет.
    //
    // Точнее любой оценки — живой prompt_tokens сервера: пары est≈/prompt=
    // в логе USAGE и строка CALIB и есть калибровка на конкретной модели.
    // Калибровка сведена 2026-12-10 на deepseek-flash: десять шагов двух живых
    // ходов агента дали cum 98% (разброс пар 94–110%), а десять файлов проекта
    // (80 тыс. символов) — +1% к живому счёту текста. Это внутри ошибки весов,
    // поэтому они оставлены как есть: подгонка на 2% была бы шумом. Держит
    // замер живой прогон TestChatController::liveEditThenDiagnosticsAndTests
    // (порог 85–120% по ChatController::calibrationPercent).
    qint64 promille = 0;
    const int size = text.size();
    int i = 0;
    while (i < size) {
        const Kind kind = kindOf(text.at(i));
        const QChar first = text.at(i);
        ++i;
        // Серия того же класса до перевода строки: он закрывает любую серию.
        int length = 1;
        bool same = true;
        while (i < size && text.at(i) != QLatin1Char('\n') && kindOf(text.at(i)) == kind) {
            if (text.at(i) != first)
                same = false;
            ++i;
            ++length;
        }
        // Один и тот же символ подряд — данные, а не слово: ровно у такой серии
        // своя цена (см. repeatRate), и веса слов к ней не подходят.
        const int rate = same ? repeatRate(kind, length) : 0;
        if (rate > 0) {
            promille += qint64(rate) * length;
            continue;
        }
        const qint64 over8 = qMax(0, length - 8);
        switch (kind) {
        case Latin:
            promille += kLatinRun + qint64(kLatinChar) * length + qint64(kLatinCharOver8) * over8;
            break;
        case Wide:
            promille += kWideRun + qint64(kWideChar) * length + qint64(kWideCharOver8) * over8;
            break;
        case Digit:
            promille += kDigitRun + qint64(kDigitChar) * length;
            break;
        case Punct:
            promille += kPunctRun + qint64(kPunctChar) * length;
            break;
        case Space:
            // Одиночный пробел бесплатен: он входит в токен следующего слова.
            if (length >= 2)
                promille += kSpaceRun + qint64(kSpaceChar) * length;
            break;
        case Newline:
            promille += kNewline;
            break;
        }
    }
    if (promille == 0)
        return 0;
    // +2% в запас: бюджету контекста безопаснее чуть переоценить вход, чем
    // упереться в лимит модели на живом счёте.
    return int((promille * 102 + 50000) / 100000);
}

} // namespace ChatUsage
