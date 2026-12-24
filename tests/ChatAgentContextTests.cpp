// Контекст хода и его цена: ужимание старых выводов и аргументов, потолок
// вывода на пачку, окно истории по токенам, повторное чтение, блок контекста
// (активный файл, вложения, картинки) на поздних шагах, маленькое окно модели.
// Вынесено из ChatAgentTests.cpp вместе с общей обвязкой (AgentFixtures.h),
// чтобы проверки агента делились по темам.

#include "AgentFixtures.h"

class TestChatContext : public QObject
{
    Q_OBJECT

private slots:
    // Старые выводы инструментов в рабочем диалоге хода: каждый следующий шаг
    // пересылал их целиком. Теперь свежие два шага остаются как были, а старые
    // ужимаются пачкой до шапки и хвоста.
    void oldToolOutputsShrinkInLongTurn();
    // Ужимание идёт пачкой: пока старых групп меньше kStepShrinkBatch, запрос
    // дословно продолжает предыдущий — кэш префикса у сервера попадает.
    void oldToolOutputsShrinkByBatch();
    // В старой группе ужимаются и аргументы вызова: полный текст
    // write_file.content ехал до конца хода и дублировал вывод.
    void oldCallArgumentsShrinkByBatch();
    // Потолок вывода делится на пачку параллельных вызовов шага: два чтения
    // по 12 КБ давали 24 КБ в одном шаге.
    void batchOutputSharesClipLimit();
    // Окно истории — доля окна модели, а не число сообщений: старые реплики
    // выпадают по цене, а не по счёту.
    void historyWindowFitsTokenBudget();
    // Повторное чтение того же диапазона того же файла в одном ходу — шапка
    // «без изменений», а не текст заново: он уже в диалоге шага.
    void repeatedReadInTurnIsShort();
    // Контекст хода (активный файл, вложения, картинки) едет текстом только
    // в первых двух запросах хода, дальше — путь, выделение и имена.
    void contextDropsTextsOnLateSteps();
    // Блок контекста хода режется не только по 20 КБ, но и по окну модели:
    // на окне в 8К вопрос с активным файлом не влезал в окно целиком.
    void activeFileBlockFitsSmallWindow();
    // Длинный старый ответ в истории обрезается: в окно по числу сообщений
    // он попадает целиком и платится в каждом следующем вопросе.
    void longOldAnswerIsShortened();
    // Выключенный инструмент убирается из схемы и из бюджета: ключ кэша цены
    // схемы раньше его не учитывал, и счётчик врал.
    void disabledToolLeavesContextBudget();
    // Вывод инструмента на маленьком окне режется по остатку окна, а не по
    // общему потолку в 12 КБ: иначе один read_file съедает весь контекст шага.
    void smallWindowClipsToolOutput();
};

// Шесть шагов с чтением одного файла разными диапазонами: к седьмому запросу
// пачка старых групп набралась и ужалась, свежие две остались с полным
// текстом. Раньше все группы ехали целиком и каждый шаг стоил бы как первый.
void TestChatContext::oldToolOutputsShrinkInLongTurn()
{
    ChatFixture f;
    QStringList lines;
    for (int i = 1; i <= 150; ++i)
        lines.append(QStringLiteral("int value%1 = %1; // строка файла").arg(i));
    QFile file(f.project.filePath(QStringLiteral("big.cpp")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(lines.join('\n').toUtf8());
    file.close();

    // Разные диапазоны одного файла: каждый отдаёт свой текст целиком (иначе
    // второй ответил бы «без изменений» — см. repeatedReadInTurnIsShort), и
    // видно, что ужимаются старые группы, а свежие — нет.
    const auto rangeArgs = [](int from, int to) {
        return QJsonObject{{QStringLiteral("path"), QStringLiteral("big.cpp")},
                           {QStringLiteral("start_line"), from},
                           {QStringLiteral("end_line"), to}};
    };
    const auto readCall = [&rangeArgs](const QString &id, int from, int to) {
        return toolCall(id, QStringLiteral("read_file"), rangeArgs(from, to));
    };
    f.network.replies = {chatReply(QString(), {readCall(QStringLiteral("call_1"), 1, 25)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_2"), 26, 50)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_3"), 51, 75)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_4"), 76, 100)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_5"), 101, 125)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_6"), 126, 150)}),
                         chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("прочитай")}});
    QTRY_COMPARE(f.network.requests.size(), 7);
    QTRY_VERIFY(!f.chat->busy());

    const QJsonArray sent = f.lastMessages();
    const auto toolOutput = [&sent](const QString &id) {
        return findMessage(sent, QStringLiteral("tool"), id)
            .value(QStringLiteral("content"))
            .toString();
    };
    const QString first = toolOutput(QStringLiteral("call_1"));
    const QString fourth = toolOutput(QStringLiteral("call_4"));
    const QString fifth = toolOutput(QStringLiteral("call_5"));
    const QString last = toolOutput(QStringLiteral("call_6"));
    // Старые группы (пачка из четырёх): шапка и пометка, а не строки файла.
    QVERIFY(first.contains(QStringLiteral("вывод шага сокращён")));
    QVERIFY(first.contains(QStringLiteral("big.cpp")));
    QVERIFY(!first.contains(QStringLiteral("15|int value15 = 15;")));
    QVERIFY(first.size() < 1200);
    QVERIFY(fourth.contains(QStringLiteral("вывод шага сокращён")));
    QVERIFY(!fourth.contains(QStringLiteral("90|int value90 = 90;")));
    // Свежие группы не тронуты: по ним модель ещё работает.
    QVERIFY(fifth.contains(QStringLiteral("110|int value110 = 110;")));
    QVERIFY(!fifth.contains(QStringLiteral("вывод шага сокращён")));
    QVERIFY(last.contains(QStringLiteral("140|int value140 = 140;")));
    QVERIFY(!last.contains(QStringLiteral("вывод шага сокращён")));
    // Сжатие ужимает старый шаг, а не ломает пару tool_calls–вывод.
    QVERIFY(!findMessage(sent, QStringLiteral("tool"), QStringLiteral("call_1")).isEmpty());
}

// Кэш префикса: проход ужимания переписывает середину префикса, и кэш
// сервера после него промахивается целиком. Пока пачка kStepShrinkBatch групп
// не набралась, запрос дословно продолжает предыдущий (растёт только хвост),
// а ужимание случается один раз, а не на каждом шаге.
void TestChatContext::oldToolOutputsShrinkByBatch()
{
    ChatFixture f;
    QStringList lines;
    for (int i = 1; i <= 150; ++i)
        lines.append(QStringLiteral("int value%1 = %1; // строка файла").arg(i));
    QFile file(f.project.filePath(QStringLiteral("big.cpp")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(lines.join('\n').toUtf8());
    file.close();

    const auto rangeArgs = [](int from, int to) {
        return QJsonObject{{QStringLiteral("path"), QStringLiteral("big.cpp")},
                           {QStringLiteral("start_line"), from},
                           {QStringLiteral("end_line"), to}};
    };
    const auto readCall = [&rangeArgs](const QString &id, int from, int to) {
        return toolCall(id, QStringLiteral("read_file"), rangeArgs(from, to));
    };
    f.network.replies = {chatReply(QString(), {readCall(QStringLiteral("call_1"), 1, 25)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_2"), 26, 50)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_3"), 51, 75)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_4"), 76, 100)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_5"), 101, 125)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_6"), 126, 150)}),
                         chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("прочитай")}});
    QTRY_COMPARE(f.network.requests.size(), 7);
    QTRY_VERIFY(!f.chat->busy());

    const auto sent = [&f](int index) {
        return QJsonDocument::fromJson(f.network.requests.at(index))
            .object()
            .value(QStringLiteral("messages"))
            .toArray();
    };
    // Запросы 0..5 — шаги, где пачка ещё не набралась: каждый следующий
    // дословно продолжает предыдущий, значит префикс у сервера тот же.
    for (int i = 0; i < 5; ++i) {
        const QJsonArray prev = sent(i);
        const QJsonArray next = sent(i + 1);
        QVERIFY2(next.size() > prev.size(),
                 qPrintable(QStringLiteral("запрос %1 не вырос").arg(i + 1)));
        for (int j = 0; j < prev.size(); ++j) {
            QVERIFY2(next.at(j) == prev.at(j),
                     qPrintable(QStringLiteral("префикс запроса %1 изменился на сообщении %2")
                                    .arg(i + 1)
                                    .arg(j)));
        }
    }
    // На пятом шаге (запрос 5) старая группа ещё цела: пачка не набралась.
    // На шестом (запрос 6) групп старше kStepKeepGroups стало четыре — пачка
    // ужалась целиком, и вот тут префикс меняется один раз.
    const QString before = findMessage(sent(5), QStringLiteral("tool"), QStringLiteral("call_1"))
                               .value(QStringLiteral("content"))
                               .toString();
    const QString after = findMessage(sent(6), QStringLiteral("tool"), QStringLiteral("call_1"))
                              .value(QStringLiteral("content"))
                              .toString();
    QVERIFY(before.contains(QStringLiteral("15|int value15 = 15;")));
    QVERIFY(!before.contains(QStringLiteral("вывод шага сокращён")));
    QVERIFY(after.contains(QStringLiteral("вывод шага сокращён")));
    QVERIFY(!after.contains(QStringLiteral("15|int value15 = 15;")));
}

namespace {
// Аргументы вызова инструмента с этим id в сообщениях запроса.
QString callArguments(const QJsonArray &messages, const QString &id)
{
    for (const QJsonValue &value : messages) {
        const QJsonObject message = value.toObject();
        for (const QJsonValue &call : message.value(QStringLiteral("tool_calls")).toArray()) {
            if (call.toObject().value(QStringLiteral("id")).toString() != id)
                continue;
            return call.toObject()
                .value(QStringLiteral("function"))
                .toObject()
                .value(QStringLiteral("arguments"))
                .toString();
        }
    }
    return QString();
}
} // namespace

// В старой группе ужимаются не только выводы, но и аргументы: write_file с
// полным текстом файла ехал в контексте до конца хода и дублировал вывод
// («файл записан»), хотя модель уже сделала работу.
void TestChatContext::oldCallArgumentsShrinkByBatch()
{
    ChatFixture f;
    const QString body = QString(2000, QLatin1Char('x'));
    const auto writeCall = [&body](int index) {
        return toolCall(QStringLiteral("call_%1").arg(index), QStringLiteral("write_file"),
                        QJsonObject{{QStringLiteral("path"), QStringLiteral("f%1.txt").arg(index)},
                                    {QStringLiteral("content"), body}});
    };
    f.network.replies = {chatReply(QString(), {writeCall(1)}), chatReply(QString(), {writeCall(2)}),
                         chatReply(QString(), {writeCall(3)}), chatReply(QString(), {writeCall(4)}),
                         chatReply(QString(), {writeCall(5)}), chatReply(QString(), {writeCall(6)}),
                         chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("запиши")}});
    QTRY_COMPARE(f.network.requests.size(), 7);
    QTRY_VERIFY(!f.chat->busy());

    const auto sent = [&f](int index) {
        return QJsonDocument::fromJson(f.network.requests.at(index))
            .object()
            .value(QStringLiteral("messages"))
            .toArray();
    };
    // Вывод write_file короткий, а текст в аргументах велик: до этой правки
    // такая группа не ужималась никогда (порог считался по выводу).
    QVERIFY(callArguments(sent(5), QStringLiteral("call_1")).contains(body));
    const QString shrunk = callArguments(sent(6), QStringLiteral("call_1"));
    QVERIFY2(shrunk.contains(QStringLiteral("shrunk")), qPrintable(shrunk));
    QVERIFY(shrunk.contains(QStringLiteral("f1.txt")));
    QVERIFY(shrunk.contains(QStringLiteral("sha1")));
    QVERIFY(!shrunk.contains(body));
    QVERIFY(callArguments(sent(6), QStringLiteral("call_4")).contains(QStringLiteral("shrunk")));
    // Свежие группы не тронуты: по ним модель ещё работает.
    QVERIFY(callArguments(sent(6), QStringLiteral("call_5")).contains(body));
    QVERIFY(callArguments(sent(6), QStringLiteral("call_6")).contains(body));
}

// Потолок вывода делится на пачку параллельных вызовов шага: четыре чтения
// по kToolClipLimit давали до 48 КБ (≈12K токенов) в одном шаге.
void TestChatContext::batchOutputSharesClipLimit()
{
    // Окно задано явно: тогда потолок вывода — ровно kToolClipLimit, и
    // деление его на пачку видно по размеру, а не по остатку окна.
    ChatFixture f(QByteArray(), QByteArrayLiteral("131072"));
    QStringList lines;
    for (int i = 1; i <= 400; ++i)
        lines.append(QStringLiteral("line %1: %2")
                         .arg(i, 4, 10, QLatin1Char('0'))
                         .arg(QString(50, QLatin1Char('x'))));
    for (const QString &name : {QStringLiteral("a.cpp"), QStringLiteral("b.cpp")}) {
        QFile file(f.project.filePath(name));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(lines.join('\n').toUtf8());
        file.close();
    }

    const auto readCall = [](const QString &id, const QString &path) {
        return toolCall(id, QStringLiteral("read_file"),
                        QJsonObject{{QStringLiteral("path"), path},
                                    {QStringLiteral("start_line"), 1},
                                    {QStringLiteral("end_line"), 400}});
    };
    f.network.replies = {
        chatReply(QString(), {readCall(QStringLiteral("call_1"), QStringLiteral("a.cpp")),
                              readCall(QStringLiteral("call_2"), QStringLiteral("b.cpp"))}),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("прочитай оба")}});
    QTRY_COMPARE(f.network.requests.size(), 2);
    QTRY_VERIFY(!f.chat->busy());

    const QJsonArray sent = f.lastMessages();
    const int first = findMessage(sent, QStringLiteral("tool"), QStringLiteral("call_1"))
                          .value(QStringLiteral("content"))
                          .toString()
                          .size();
    const int second = findMessage(sent, QStringLiteral("tool"), QStringLiteral("call_2"))
                           .value(QStringLiteral("content"))
                           .toString()
                           .size();
    // Половина потолка на вызов: 12 КБ на двоих, а не 12 КБ каждому.
    QVERIFY2(first <= 6000, qPrintable(QString::number(first)));
    QVERIFY2(second <= 6000, qPrintable(QString::number(second)));
    // И это именно деление пачки, а не скупой потолок: вдвоём они дают
    // почти целый kToolClipLimit.
    QVERIFY(first + second > 8000);
}

// Окно истории — доля окна модели, а не число сообщений: двадцать реплик —
// это и 500 токенов, и 15 тысяч, а платятся они на каждом вопросе.
void TestChatContext::historyWindowFitsTokenBudget()
{
    // Окно 8000 токенов → бюджет истории 1200 токенов (10% в границах), а
    // порог сжатия (75% окна) ещё далеко: проверяется окно, а не сводка.
    ChatFixture f(QByteArray(), QByteArrayLiteral("8000"));
    // Ответ на 8 КБ: серия одинаковых латинских символов стоит ≈1000 токенов
    // (ChatUsage::estimateTokens), а бюджет истории — 1200: две такие реплики
    // в окно уже не влезают, и старые вопросы выпадают.
    const QString longAnswer = QString(8000, QLatin1Char('a'));
    const auto ask = [&f](const QString &question, const QString &reply) {
        f.network.replies = {chatReply(reply)};
        f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), question}});
        QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(
            !f.role(f.chat->rowCount() - 1, ChatController::TextRole).toString().isEmpty(), 20000);
    };
    ask(QStringLiteral("вопрос первый"), longAnswer);
    ask(QStringLiteral("вопрос второй"), longAnswer);
    ask(QStringLiteral("вопрос третий"), longAnswer);
    ask(QStringLiteral("вопрос четвёртый"), QStringLiteral("готово"));

    const QJsonArray sent = f.lastMessages();
    const QString history = QString::fromUtf8(QJsonDocument(sent).toJson(QJsonDocument::Compact));
    // Свежие реплики на месте: без них модели не к чему привязать ответ.
    QVERIFY(history.contains(QStringLiteral("вопрос четвёртый")));
    QVERIFY(history.contains(QStringLiteral("вопрос третий")));
    // А первый вопрос по цене не влез — раньше окно считало реплики, а не
    // токены, и он ехал бы в каждом вопросе.
    QVERIFY(!history.contains(QStringLiteral("вопрос первый")));
}

void TestChatContext::repeatedReadInTurnIsShort()
{
    ChatFixture f;
    QStringList lines;
    for (int i = 1; i <= 60; ++i)
        lines.append(QStringLiteral("int value%1 = %1;").arg(i));
    QFile file(f.project.filePath(QStringLiteral("a.cpp")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(lines.join('\n').toUtf8());
    file.close();

    const QJsonObject readArgs{{QStringLiteral("path"), QStringLiteral("a.cpp")},
                               {QStringLiteral("start_line"), 5},
                               {QStringLiteral("end_line"), 50}};
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_1"), QStringLiteral("read_file"), readArgs)}),
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_2"), QStringLiteral("read_file"), readArgs)}),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("прочитай")}});
    QTRY_COMPARE(f.network.requests.size(), 3);
    QTRY_VERIFY(!f.chat->busy());

    const QJsonArray sent = f.lastMessages();
    const QString first = findMessage(sent, QStringLiteral("tool"), QStringLiteral("call_1"))
                              .value(QStringLiteral("content"))
                              .toString();
    const QString second = findMessage(sent, QStringLiteral("tool"), QStringLiteral("call_2"))
                               .value(QStringLiteral("content"))
                               .toString();
    // Первое чтение — текст, второе — шапка «без изменений»: тот же диапазон
    // того же файла уже в диалоге шага.
    QVERIFY(first.contains(QStringLiteral("5|int value5 = 5;")));
    QVERIFY(second.contains(QStringLiteral("без изменений")));
    QVERIFY(!second.contains(QStringLiteral("int value5 = 5;")));
    // Шапка второго чтения короче первого на порядок — в этом и экономия.
    QVERIFY2(second.size() * 4 < first.size(), qPrintable(second));
}

// Контекст хода — самая дорогая его часть, которая не меняется от шага к шагу:
// активный файл (до 20 КБ ≈ 5–7К токенов) и картинки (до 4 × ~8К). Первый
// запрос хода их несёт, дальше они уже были в диалоге — в запросе остаются
// путь, выделение и имена, а картинки не отправляются вовсе.
void TestChatContext::contextDropsTextsOnLateSteps()
{
    ChatFixture f;
    QStringList lines;
    for (int i = 1; i <= 200; ++i)
        lines.append(QStringLiteral("int active%1 = %1; // строка активного файла").arg(i));
    const QString body = lines.join('\n');
    QVERIFY(body.size() > 7000);
    const QString notePath = f.project.filePath(QStringLiteral("note.txt"));
    QVERIFY(!writeFile(f.project, QStringLiteral("note.txt"),
                       QByteArrayLiteral("секретный текст вложения"))
                 .isEmpty());
    QVERIFY(
        !writeFile(f.project, QStringLiteral("small.cpp"), QByteArrayLiteral("int small = 1;\n"))
             .isEmpty());
    const QString imagePath = f.project.filePath(QStringLiteral("shot.png"));
    QVERIFY(testImage(64, 64).save(imagePath, "PNG"));
    f.chat->setVision(true);

    const QJsonObject readArgs{{QStringLiteral("path"), QStringLiteral("small.cpp")}};
    const auto readCall = [&readArgs](const QString &id) {
        return toolCall(id, QStringLiteral("read_file"), readArgs);
    };
    f.network.replies = {chatReply(QString(), {readCall(QStringLiteral("call_1"))}),
                         chatReply(QString(), {readCall(QStringLiteral("call_2"))}),
                         chatReply(QString(), {readCall(QStringLiteral("call_3"))}),
                         chatReply(QStringLiteral("готово"))};

    const QVariantMap file{{QStringLiteral("name"), QStringLiteral("note.txt")},
                           {QStringLiteral("path"), notePath}};
    const QVariantMap image{{QStringLiteral("name"), QStringLiteral("shot.png")},
                            {QStringLiteral("path"), imagePath},
                            {QStringLiteral("type"), QStringLiteral("image")},
                            {QStringLiteral("width"), 64},
                            {QStringLiteral("height"), 64},
                            {QStringLiteral("tokens"), 1200}};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("посмотри")},
                                    {QStringLiteral("contextName"), QStringLiteral("active.cpp")},
                                    {QStringLiteral("contextText"), body},
                                    {QStringLiteral("attachments"), QVariantList{file, image}}});
    QTRY_COMPARE(f.network.requests.size(), 4);
    QTRY_VERIFY(!f.chat->busy());
    const auto userMessage = [&f](int index) {
        const QJsonArray messages = QJsonDocument::fromJson(f.network.requests.at(index))
                                        .object()
                                        .value(QStringLiteral("messages"))
                                        .toArray();
        for (const QJsonValue &value : messages) {
            const QJsonObject message = value.toObject();
            if (message.value(QStringLiteral("role")).toString() == QLatin1String("user"))
                return message;
        }
        return QJsonObject();
    };
    // Текст вопроса: строкой или частью type=text, когда к нему приложены
    // картинки (content тогда — массив частей).
    const auto userText = [&userMessage](int index) {
        const QJsonValue content = userMessage(index).value(QStringLiteral("content"));
        if (!content.isArray())
            return content.toString();
        QStringList parts;
        for (const QJsonValue &part : content.toArray()) {
            const QJsonObject object = part.toObject();
            if (object.value(QStringLiteral("type")).toString() == QLatin1String("text"))
                parts.append(object.value(QStringLiteral("text")).toString());
        }
        return parts.join('\n');
    };
    // Запросы 0 и 1 (шаги 0 и 1): контекст целиком — модель читает файл и
    // начинает править, картинка едет отдельной частью content.
    QVERIFY(userText(0).contains(QStringLiteral("int active1 = 1;")));
    QVERIFY(userText(0).contains(QStringLiteral("секретный текст вложения")));
    QVERIFY(userMessage(0).value(QStringLiteral("content")).isArray());
    QVERIFY(userText(1).contains(QStringLiteral("int active1 = 1;")));

    // С шага 2 — только путь и пометка, что текст надо читать инструментом.
    const QString late = userText(2);
    QVERIFY(late.contains(QStringLiteral("active.cpp")));
    QVERIFY(late.contains(QStringLiteral("read_file")));
    QVERIFY(late.contains(QStringLiteral("note.txt")));
    QVERIFY(late.contains(QStringLiteral("shot.png")));
    QVERIFY(!late.contains(QStringLiteral("int active1 = 1;")));
    QVERIFY(!late.contains(QStringLiteral("int active200 = 200;")));
    QVERIFY(!late.contains(QStringLiteral("секретный текст вложения")));
    // Картинки на компакте не отправляются вовсе: content — строка, не части.
    QVERIFY(!userMessage(2).value(QStringLiteral("content")).isArray());
    // Вопрос на шаге 3 тот же самый: префикс не меняется второй раз.
    QCOMPARE(userText(3), late);
    // И весь запрос шага 2 короче запроса шага 1 — в этом и экономия.
    QVERIFY(f.network.requests.at(2).size() < f.network.requests.at(1).size());
}
// Активный файл в блоке контекста хода: предел — не только 20 КБ, но и окно
// модели. На окне в 8К двадцать килобайт текста — это ≈5 тыс. токенов, и
// вопрос вместе с ними не влезал в окно целиком: сжатие получало запрос
// больше самого окна.
void TestChatContext::activeFileBlockFitsSmallWindow()
{
    ChatFixture f(QByteArray(), QByteArrayLiteral("8000"));
    QStringList lines;
    for (int i = 1; i <= 400; ++i)
        lines.append(QStringLiteral("int activeLine%1 = %1; // строка активного файла").arg(i));
    const QString body = lines.join('\n');
    QVERIFY(body.size() > 15000);

    const auto lastUser = [&f]() {
        QString text;
        for (const QJsonValue &value : f.lastMessages()) {
            const QJsonObject message = value.toObject();
            if (message.value(QStringLiteral("role")).toString() == QLatin1String("user"))
                text = message.value(QStringLiteral("content")).toString();
        }
        return text;
    };

    f.network.replies = {chatReply(QStringLiteral("вижу файл"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что тут?")},
                                    {QStringLiteral("contextName"), QStringLiteral("big.cpp")},
                                    {QStringLiteral("contextText"), body}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const QString user = lastUser();
    // Блок обрезан по окну, а не по 20 КБ, и пометка об этом на месте:
    // молча урезанный файл модель приняла бы за файл целиком.
    QVERIFY2(user.contains(QStringLiteral("контекст обрезан")), qPrintable(user.right(200)));
    QVERIFY2(user.size() < 9000, qPrintable(QString::number(user.size())));
    QVERIFY(user.contains(QStringLiteral("int activeLine1 = 1;")));
    QVERIFY(!user.contains(QStringLiteral("int activeLine400 = 400;")));
}

// Внутри окна истории длинный старый ответ не едет целиком: последние две
// пары реплик остаются как были, у более старых ответ ассистента обрезается
// с пометкой.
void TestChatContext::longOldAnswerIsShortened()
{
    ChatFixture f;
    const QString longAnswer = QStringLiteral("начало ответа ") + QString(3000, QLatin1Char('a')) +
                               QStringLiteral(" хвост-ответа");

    // Ответ ложится в строку асинхронно (блоки markdown считаются в пуле):
    // без ожидания следующий вопрос снял бы ещё пустую заглушку, и до модели
    // не доехал бы вовсе.
    const auto ask = [&f](const QString &question, const QString &reply) {
        f.network.replies = {chatReply(reply)};
        f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), question}});
        QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(
            !f.role(f.chat->rowCount() - 1, ChatController::TextRole).toString().isEmpty(), 20000);
    };

    ask(QStringLiteral("вопрос 1"), longAnswer);
    // Ещё три пары: первая уходит за пределы последних двух пар.
    for (int i = 2; i <= 4; ++i)
        ask(QStringLiteral("вопрос %1").arg(i), QStringLiteral("короткий ответ %1").arg(i));

    const QJsonArray sent = f.lastMessages();
    QString firstAnswer;
    QString lastAnswer;
    for (const QJsonValue &value : sent) {
        const QJsonObject message = value.toObject();
        if (message.value(QStringLiteral("role")).toString() != QLatin1String("assistant"))
            continue;
        const QString content = message.value(QStringLiteral("content")).toString();
        if (content.contains(QStringLiteral("начало ответа")))
            firstAnswer = content;
        if (content.contains(QStringLiteral("короткий ответ 3")))
            lastAnswer = content;
    }
    // Старый длинный ответ обрезан и помечен: хвост до модели не доехал.
    QVERIFY2(firstAnswer.contains(QStringLiteral("ответ сокращён")), qPrintable(firstAnswer));
    QVERIFY(!firstAnswer.contains(QStringLiteral("хвост-ответа")));
    QVERIFY(firstAnswer.size() < 2000);
    // Свежие пары не тронуты: по ним модель и понимает, о чём речь.
    QCOMPARE(lastAnswer, QStringLiteral("короткий ответ 3"));
}

// Выключенный человеком инструмент уходит из схемы — значит и цена схемы в
// бюджете меняется. Ключ кэша цены схемы раньше галочек не учитывал, и
// счётчик контекста оставался от прежнего набора.
void TestChatContext::disabledToolLeavesContextBudget()
{
    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("ок"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int before = f.chat->contextTokens();
    f.chat->setToolEnabled(QStringLiteral("run_command"), false);
    const int after = f.chat->contextTokens();
    QVERIFY2(after < before, qPrintable(QStringLiteral("%1 -> %2").arg(before).arg(after)));

    // Галочка обратно — цена схемы возвращается: кэш не залип на урезанной.
    f.chat->setToolEnabled(QStringLiteral("run_command"), true);
    QCOMPARE(f.chat->contextTokens(), before);
}

// Маленькое окно: потолок вывода считается от остатка окна, а не берётся
// константой 12 КБ — иначе один read_file съедает весь контекст шага.
void TestChatContext::smallWindowClipsToolOutput()
{
    ChatFixture f(QByteArray(), QByteArrayLiteral("8000"));
    QStringList lines;
    for (int i = 1; i <= 400; ++i)
        lines.append(QStringLiteral("int line%1 = %1; // длинная строка файла для замера").arg(i));
    QFile file(f.project.filePath(QStringLiteral("wide.cpp")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(lines.join('\n').toUtf8());
    file.close();

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_read"), QStringLiteral("read_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("wide.cpp")},
                                        {QStringLiteral("start_line"), 1},
                                        {QStringLiteral("end_line"), 400}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("посмотри файл")}});
    QTRY_COMPARE_WITH_TIMEOUT(f.network.requests.size(), 2, 20000);
    QTRY_VERIFY(!f.chat->busy());

    const QJsonArray sent = f.lastMessages();
    const QString content = findMessage(sent, QStringLiteral("tool"), QStringLiteral("call_read"))
                                .value(QStringLiteral("content"))
                                .toString();
    QVERIFY(!content.isEmpty());
    // Файл целиком — 19 КБ; в окно 8000 он не влезает даже обрезанным по
    // общему потолку, поэтому предел — доля остатка окна.
    QVERIFY2(content.size() < 6000, qPrintable(QString::number(content.size())));
    // Пометка об обрезке на месте: молча урезанного вывода модель не поймёт.
    QVERIFY2(content.contains(QStringLiteral("обрезан")), qPrintable(content.right(200)));
}

// Запуск проверок этого файла: один класс — одна функция, порядок прогонов
// задаёт main через TestRegistry.h.
namespace test_support {

int runTestChatContext(int argc, char **argv)
{
    TestChatContext tc;
    return QTest::qExec(&tc, argc, argv);
}
} // namespace test_support

#include "ChatAgentContextTests.moc"
