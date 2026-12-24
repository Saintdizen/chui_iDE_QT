// Сетевые инструменты агента: web_answer и web_fetch целиком — асинхронный
// путь через QNetworkReply, разбор ответа сервера, редиректы, потолки тела и
// права доступа. Вынесено из ChatAgentTests.cpp вместе с общей обвязкой
// (AgentFixtures.h), чтобы проверки агента делились по темам.

#include "AgentFixtures.h"

class TestChatWebTools : public QObject
{
    Q_OBJECT

private slots:
    void webAnswerReachesModel();
    void webFetchReturnsPageText();
    void webFetchEncodesPathWithSpace();
    void webFetchKeepsHttpError();
    void webFetchFollowsRedirectByHand();
    void webFetchFollowsEncodedRedirect();
    void webFetchRefusesPrivateRedirect();
    void webFetchCapsBody();
    void webFetchReportsNetworkError();
    void webFetchTimesOut();
    void webFetchStopsAtTurnBudget();
    void webFetchSpendsTimeBudget();
    void webAnswerReportsBrokenJson();
    void webNeedsFullAccess();
};

// web_answer — свой асинхронный путь: не QProcess, а QNetworkReply, и шаг
// продолжается из его finished. Проверяем, что тело Instant Answer дошло до
// модели tool-сообщением с тем же id, а в ленту легла разобранная карточка.
void TestChatWebTools::webAnswerReachesModel()
{
    ChatFixture f;
    const QJsonObject instant{
        {QStringLiteral("Heading"), QStringLiteral("Qt")},
        {QStringLiteral("AbstractText"), QStringLiteral("Кроссплатформенный фреймворк.")},
        {QStringLiteral("AbstractURL"), QStringLiteral("https://ru.wikipedia.org/wiki/Qt")}};
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_web"), QStringLiteral("web_answer"),
                            QJsonObject{{QStringLiteral("query"), QStringLiteral("qt")}})}),
        QString::fromUtf8(QJsonDocument(instant).toJson(QJsonDocument::Compact)),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что такое Qt?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    int row = -1;
    for (int i = f.chat->rowCount() - 1; i >= 0; --i) {
        if (f.role(i, ChatController::KindRole).toString() == QLatin1String("tool")) {
            row = i;
            break;
        }
    }
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("web_answer"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("Кроссплатформенный фреймворк.")), qPrintable(card));

    // Следующий запрос обязан увидеть tool-сообщение с тем же id: иначе сервер
    // ответит «assistant message with tool_calls missing».
    const QJsonObject message =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_web"));
    QVERIFY(!message.isEmpty());
    QVERIFY(message.value(QStringLiteral("content"))
                .toString()
                .contains(QStringLiteral("мгновенный ответ")));

    // Схема при полном доступе объявляет сетевые инструменты — иначе модель
    // о них не знает, сколько бы кода ни было в контроллере.
    const QJsonArray tools = f.lastRequest().value(QStringLiteral("tools")).toArray();
    QVERIFY(toolNames(tools).contains(QStringLiteral("web_answer")));
    QVERIFY(toolNames(tools).contains(QStringLiteral("web_fetch")));
}

// ── Транспорт сети: страница, код ответа, редирект, потолки, права ───────────
// Транспорт — единственное место сетевых инструментов, которое до сих пор не
// было покрыто: проверки адреса и разбор HTML живут в TestWebTools, а что
// делает handleWebReply с настоящим ответом сервера — видно только здесь.
void TestChatWebTools::webFetchReturnsPageText()
{
    ChatFixture f;
    FakeReplySpec page{
        QStringLiteral("<html><head><title>Т</title></head><body><h1>Заголовок</h1>"
                       "<script>var x = 1;</script><p>Первый абзац &amp; хвост</p></body></html>")};
    page.contentType = QStringLiteral("text/html; charset=utf-8");
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/a")}})}),
        page, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("web_fetch"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    // Шапка: адрес, код, тип. Без неё модель гадает по обрывку текста.
    QVERIFY2(card.contains(QStringLiteral("url: https://example.com/a")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("http: 200")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("тип: text/html; charset=utf-8")), qPrintable(card));
    // HTML разобран в текст: ни разметки, ни скриптов в выводе нет.
    QVERIFY2(card.contains(QStringLiteral("Первый абзац & хвост")), qPrintable(card));
    QVERIFY(!card.contains(QStringLiteral("var x")));
    QVERIFY(!card.contains(QStringLiteral("<h1>")));

    // GET ушёл по адресу инструмента; в очереди адресов он второй (первый —
    // запрос шага, третий — продолжение шага после инструмента).
    QCOMPARE(f.network.urls.size(), 3);
    QCOMPARE(f.network.urls.at(1).toString(), QStringLiteral("https://example.com/a"));
}

// Ссылка с пробелом в пути («…/Qt (framework)») доходит до сервера: раньше
// строгий разбор адреса отвергал её до запроса. В сеть уходит канонический
// адрес с %20 — тот же, который проверили (checkUrl отдаёт его наружу).
void TestChatWebTools::webFetchEncodesPathWithSpace()
{
    ChatFixture f;
    FakeReplySpec page{QStringLiteral("<html><body><p>страница</p></body></html>")};
    page.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                            QJsonObject{{QStringLiteral("url"),
                                         QStringLiteral("https://example.com/Qt (framework)")}})}),
        page, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    QCOMPARE(f.network.urls.size(), 3);
    // Сравниваем кодированный вид: QUrl::toString() пробел раскодирует.
    QCOMPARE(QString::fromUtf8(f.network.urls.at(1).toEncoded()),
             QStringLiteral("https://example.com/Qt%20(framework)"));
}

// Страница с 404 — всё ещё текст для модели, но зелёной карточка быть не должна.
void TestChatWebTools::webFetchKeepsHttpError()
{
    ChatFixture f;
    FakeReplySpec missing{QStringLiteral("<html><body><p>Страница не найдена</p></body></html>")};
    missing.status = 404;
    missing.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/gone")}})}),
        missing, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("http: 404")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("Страница не найдена")), qPrintable(card));
}

// Редирект идёт вторым запросом, а не внутри QNetworkAccessManager: каждый хоп
// проверяется заново, и в карточке — конечный адрес, а не первый.
void TestChatWebTools::webFetchFollowsRedirectByHand()
{
    ChatFixture f;
    FakeReplySpec jump;
    jump.status = 302;
    jump.redirect = QStringLiteral("https://example.com/final");
    FakeReplySpec page{QStringLiteral("<p>Конец маршрута</p>")};
    page.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                            QJsonObject{{QStringLiteral("url"),
                                         QStringLiteral("https://example.com/start")}})}),
        jump, page, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("url: https://example.com/final")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("Конец маршрута")), qPrintable(card));

    // Два GET: start и final. Одного запроса с автоматическим редиректом быть не
    // должно — именно поэтому политика редиректов ручная.
    QCOMPARE(f.network.urls.size(), 4);
    QCOMPARE(f.network.urls.at(2).toString(), QStringLiteral("https://example.com/final"));
}

// Адрес редиректа QUrl отдаёт раскодированным: «%20» в query превращался в
// пробел, и собранный нами же адрес получал отказ «url не разобран». Проверка
// приватности должна видеть адрес в том виде, в каком он уйдёт в сеть.
void TestChatWebTools::webFetchFollowsEncodedRedirect()
{
    ChatFixture f;
    FakeReplySpec jump;
    jump.status = 302;
    jump.redirect = QStringLiteral("https://example.com/final?q=Qt%20Creator");
    FakeReplySpec page{QStringLiteral("<p>Поиск по Qt Creator</p>")};
    page.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                            QJsonObject{{QStringLiteral("url"),
                                         QStringLiteral("https://example.com/start")}})}),
        jump, page, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    QVERIFY2(f.role(row, ChatController::TextRole)
                 .toString()
                 .contains(QStringLiteral("Поиск по Qt Creator")),
             qPrintable(f.role(row, ChatController::TextRole).toString()));

    // Второй хоп ушёл туда же, куда вёл Location, и ничего не потерял в пути.
    QCOMPARE(f.network.urls.size(), 4);
    QCOMPARE(f.network.urls.at(2).toEncoded(),
             QByteArrayLiteral("https://example.com/final?q=Qt%20Creator"));
}

// Публичная ссылка на приватный адрес — главный обход запрета: второй хоп не
// должен уйти вообще.
void TestChatWebTools::webFetchRefusesPrivateRedirect()
{
    ChatFixture f;
    FakeReplySpec jump;
    jump.status = 302;
    jump.redirect = QStringLiteral("http://192.168.1.1/admin");
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/jump")}})}),
        jump, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("редирект на запрещённый адрес")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("192.168.1.1")), qPrintable(card));
    // Второго хопа не было: приватный адрес не запрашивался.
    QCOMPARE(f.network.urls.size(), 3);
}

// Потолок тела — наш срез, а не ошибка сети: вызов остаётся успешным, но шапка
// говорит, что страница не вся.
void TestChatWebTools::webFetchCapsBody()
{
    ChatFixture f;
    FakeReplySpec huge{QString(WebTools::kFetchMaxBytes + 4096, QLatin1Char('x'))};
    huge.contentType = QStringLiteral("text/plain");
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/huge")}})}),
        huge, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    // Обрыв по нашему потолку — не ошибка сети (см. handleWebReply).
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("тело обрезано")), qPrintable(card));

    // Второй потолок (12 КБ) виден в том, что ушло модели: в ленте карточка режется
    // раньше (kToolFeedLimit), и пометка о срезе до неё не доходит.
    const QJsonObject message =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_fetch"));
    const QString sent = message.value(QStringLiteral("content")).toString();
    QVERIFY2(sent.contains(QStringLiteral("ответ обрезан")), qPrintable(sent.left(200)));
    QVERIFY(sent.size() < WebTools::kFetchTextLimit + 1024);
}

// Ошибка сети без ответа сервера: модели уходит причина, карточка — красная.
void TestChatWebTools::webFetchReportsNetworkError()
{
    ChatFixture f;
    FakeReplySpec broken;
    broken.status = 0; // HTTP-ответа не было вовсе
    broken.error = QNetworkReply::HostNotFoundError;
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://none.example/x")}})}),
        broken, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("ошибка сети")), qPrintable(card));
    // Кода ответа не было — значит, в выводе только причина, без «HTTP 0 ·».
    QVERIFY(!card.contains(QStringLiteral("HTTP")));
}

// Instant Answer, который не разобрался в JSON: честная ошибка, а не пустой
// «мгновенный ответ». Заодно видно, что вопрос ушёл параметром q.
void TestChatWebTools::webAnswerReportsBrokenJson()
{
    ChatFixture f;
    FakeReplySpec broken{QStringLiteral("<html><body>не json</body></html>")};
    broken.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_web"), QStringLiteral("web_answer"),
                            QJsonObject{{QStringLiteral("query"), QStringLiteral("qt creator")}})}),
        broken, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что такое Qt?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    QVERIFY2(f.role(row, ChatController::TextRole)
                 .toString()
                 .contains(QStringLiteral("Instant Answer не разобрался")),
             qPrintable(f.role(row, ChatController::TextRole).toString()));

    const QUrl asked = f.network.urls.at(1);
    QCOMPARE(asked.host(), QStringLiteral("api.duckduckgo.com"));
    QVERIFY(asked.query().contains(QStringLiteral("q=qt creator")));
    QVERIFY(asked.query().contains(QStringLiteral("no_html=1")));
}

// Сеть — исходящий трафик, и «Спрашивать» её не разрешает: отказ приходит и в
// карточку, и модели, а запрос наружу не уходит.
void TestChatWebTools::webNeedsFullAccess()
{
    ChatFixture f;
    f.chat->setAccess(QStringLiteral("ask"));
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/a")}})}),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    QVERIFY2(
        f.role(row, ChatController::TextRole).toString().contains(QStringLiteral("сеть запрещена")),
        qPrintable(f.role(row, ChatController::TextRole).toString()));
    // Наружу ушли только запросы к модели (шаг и его продолжение) — GET не было.
    QCOMPARE(f.network.urls.size(), 2);
}

// Таймаут закрывает вызов, а не шаг: ответа нет вовсе, а ход доходит до ответа
// модели. Секунда вместо двадцати — через CHUI_AI_FETCH_TIMEOUT (ChatFixture).
void TestChatWebTools::webFetchTimesOut()
{
    ChatFixture f(QByteArray(), QByteArray(), QByteArrayLiteral("1"));
    FakeReplySpec stuck;
    stuck.hang = true; // finished не придёт вовсе
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/slow")}})}),
        stuck, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("таймаут 1 с")), qPrintable(card));

    // Шаг продолжился: GET ушёл, а после таймаута модель получила вывод вызова.
    QCOMPARE(f.network.urls.size(), 3);
    QCOMPARE(f.network.urls.at(1).toString(), QStringLiteral("https://example.com/slow"));
    QVERIFY(findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_fetch"))
                .value(QStringLiteral("content"))
                .toString()
                .contains(QStringLiteral("таймаут")));
}

// Бюджет сети на ход: вызов сверх него получает отказ, а шаг идёт дальше — у
// модели уже есть первая страница, и замирать шагу незачем.
void TestChatWebTools::webFetchStopsAtTurnBudget()
{
    ChatFixture f(QByteArray(), QByteArray(), QByteArray(), QByteArrayLiteral("1"));
    FakeReplySpec page{QStringLiteral("<p>Первая страница</p>")};
    page.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_one"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/one")}}),
                              toolCall(QStringLiteral("call_two"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/two")}})}),
        page, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой две")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    QVector<int> cards;
    for (int row = 0; row < f.chat->rowCount(); ++row) {
        if (f.role(row, ChatController::KindRole).toString() == QLatin1String("tool"))
            cards.append(row);
    }
    QCOMPARE(cards.size(), 2);

    // Первый вызов дошёл до страницы, второй — нет: отказ по бюджету.
    QCOMPARE(f.role(cards.at(0), ChatController::ToolOkRole).toBool(), true);
    QVERIFY2(f.role(cards.at(0), ChatController::TextRole)
                 .toString()
                 .contains(QStringLiteral("Первая страница")),
             qPrintable(f.role(cards.at(0), ChatController::TextRole).toString()));
    QCOMPARE(f.role(cards.at(1), ChatController::ToolOkRole).toBool(), false);
    const QString refused = f.role(cards.at(1), ChatController::TextRole).toString();
    QVERIFY2(refused.contains(QStringLiteral("бюджет сети на ход исчерпан")), qPrintable(refused));
    QVERIFY2(refused.contains(QStringLiteral("1 вызовов из 1")), qPrintable(refused));

    // Второго GET не было: шаг, первая страница, продолжение шага.
    QCOMPARE(f.network.urls.size(), 3);
    QCOMPARE(f.network.urls.at(1).toString(), QStringLiteral("https://example.com/one"));
}

// Второй бюджет сети — по времени, а не по числу вызовов: вызовов отпущено
// восемь, но один зависший сайт съедает единственную секунду бюджета хода, и
// второй вызов получает отказ, а шаг идёт дальше. Остаток бюджета режет и
// таймаут: вызов закрылся по «таймаут 1 с», а не по двадцати.
void TestChatWebTools::webFetchSpendsTimeBudget()
{
    ChatFixture f(QByteArray(), QByteArray(), QByteArrayLiteral("1"), QByteArrayLiteral("8"),
                  QByteArrayLiteral("1"));
    FakeReplySpec stuck;
    stuck.hang = true; // finished не придёт вовсе: время съест таймаут
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_one"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/slow")}}),
                              toolCall(QStringLiteral("call_two"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/two")}})}),
        stuck, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой две")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    QVector<int> cards;
    for (int row = 0; row < f.chat->rowCount(); ++row) {
        if (f.role(row, ChatController::KindRole).toString() == QLatin1String("tool"))
            cards.append(row);
    }
    QCOMPARE(cards.size(), 2);

    QCOMPARE(f.role(cards.at(0), ChatController::ToolOkRole).toBool(), false);
    QVERIFY2(f.role(cards.at(0), ChatController::TextRole)
                 .toString()
                 .contains(QStringLiteral("таймаут 1 с")),
             qPrintable(f.role(cards.at(0), ChatController::TextRole).toString()));
    QCOMPARE(f.role(cards.at(1), ChatController::ToolOkRole).toBool(), false);
    const QString refused = f.role(cards.at(1), ChatController::TextRole).toString();
    QVERIFY2(refused.contains(QStringLiteral("бюджет времени сети на ход исчерпан")),
             qPrintable(refused));
    QVERIFY2(refused.contains(QStringLiteral("1 с из 1")), qPrintable(refused));

    // Второго GET не было: шаг, зависший адрес, продолжение шага.
    QCOMPARE(f.network.urls.size(), 3);
    QCOMPARE(f.network.urls.at(1).toString(), QStringLiteral("https://example.com/slow"));
}

// Запуск проверок этого файла: один класс — одна функция, порядок прогонов
// задаёт main через TestRegistry.h.
namespace test_support {

int runTestChatWebTools(int argc, char **argv)
{
    TestChatWebTools test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "ChatAgentWebTests.moc"
