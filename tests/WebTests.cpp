// Браузер агента: кадры WebSocket, флаги запуска Chrome, формат снимка и
// правка адреса — без браузера; сам браузер — в живом тесте.

#include "TestCommon.h"
#include "TestSupport.h"

#include <QTcpServer>
#include <QTcpSocket>

using namespace test_support;

class TestWebSocket : public QObject
{
    Q_OBJECT

private slots:
    void handshakeAcceptMatchesRfc();
    void handshakeChecksStatusAndKey();
    void encodeFrameMasksAndSizes();
    void decodeFramesAssemblesAndSkipsIncomplete();
    void decodeFramesRejectsControlAndReserved();
    void binaryMessageStaysOutOfText();
};

void TestWebSocket::handshakeAcceptMatchesRfc()
{
    // Пример из RFC 6455, §1.3: ключ -> Accept. Если это не сходится, ни один
    // сервер нас не пустит, и живой тест падал бы на пустом месте.
    QCOMPARE(WebSocketClient::acceptFor(QByteArrayLiteral("dGhlIHNhbXBsZSBub25jZQ==")),
             QByteArrayLiteral("s3pPLMBiTxaQ9kYGzzhZRbK+xOo="));
    // Ключ рукопожатия — 16 случайных байт в base64: 24 знака с «==».
    const QByteArray key = WebSocketClient::handshakeKey();
    QCOMPARE(key.size(), 24);
    QVERIFY(key.endsWith("=="));
    QCOMPARE(QByteArray::fromBase64(key).size(), 16);
    // Ключи не повторяются: иначе Accept у двух сессий совпал бы.
    QVERIFY(key != WebSocketClient::handshakeKey());
}

void TestWebSocket::handshakeChecksStatusAndKey()
{
    const QByteArray key = QByteArrayLiteral("dGhlIHNhbXBsZSBub25jZQ==");
    const QByteArray good =
        QByteArrayLiteral("HTTP/1.1 101 Switching Protocols\r\n"
                          "Upgrade: websocket\r\n"
                          "Connection: Upgrade\r\n"
                          "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n");
    QVERIFY2(WebSocketClient::checkHandshake(good, key).isEmpty(),
             qPrintable(WebSocketClient::checkHandshake(good, key)));
    // Чужой ключ, другой статус и ответ без заголовков — отказ с причиной.
    QVERIFY(!WebSocketClient::checkHandshake(good, QByteArrayLiteral("другой ключ")).isEmpty());
    QByteArray denied = good;
    denied.replace("101 Switching Protocols", "403 Forbidden");
    QVERIFY(!WebSocketClient::checkHandshake(denied, key).isEmpty());
    QVERIFY(!WebSocketClient::checkHandshake("HTTP/1.1 101", key).isEmpty());

    // Запрос: путь CDP важен, порт по умолчанию в Host не пишется.
    const QByteArray request = WebSocketClient::handshakeRequest(
        QUrl(QStringLiteral("ws://127.0.0.1:9222/devtools/browser/abc")), key);
    QVERIFY2(request.startsWith("GET /devtools/browser/abc HTTP/1.1\r\n"), request.constData());
    QVERIFY(request.contains("Host: 127.0.0.1:9222\r\n"));
    QVERIFY(request.contains("Sec-WebSocket-Key: " + key + "\r\n"));
    QVERIFY(request.endsWith("\r\n\r\n"));
    const QByteArray plain =
        WebSocketClient::handshakeRequest(QUrl(QStringLiteral("ws://localhost")), key);
    QVERIFY2(plain.contains("Host: localhost\r\n"), plain.constData());
    QVERIFY(plain.startsWith("GET / HTTP/1.1\r\n"));
}

void TestWebSocket::encodeFrameMasksAndSizes()
{
    // Малый кадр: два байта заголовка, четыре маски, payload.
    const QByteArray small =
        WebSocketClient::encodeFrame(WebSocketClient::Opcode::Text, "hi", 0xAABBCCDD);
    QCOMPARE(small.size(), 2 + 4 + 2);
    QCOMPARE(quint8(uchar(small.at(0))), quint8(0x81)); // FIN + текст
    QCOMPARE(quint8(uchar(small.at(1))), quint8(0x82)); // маска + длина 2

    // Средний кадр — расширенная длина из двух байт, большой — из восьми.
    const QByteArray medium =
        WebSocketClient::encodeFrame(WebSocketClient::Opcode::Text, QByteArray(200, 'a'), 1);
    QCOMPARE(medium.size(), 4 + 4 + 200);
    QCOMPARE(quint8(uchar(medium.at(1))), quint8(0x80 | 126));
    QCOMPARE(quint8(uchar(medium.at(2))), quint8(0));
    QCOMPARE(quint8(uchar(medium.at(3))), quint8(200));

    const QByteArray big =
        WebSocketClient::encodeFrame(WebSocketClient::Opcode::Text, QByteArray(70000, 'b'), 7);
    QCOMPARE(big.size(), 10 + 4 + 70000);
    QCOMPARE(quint8(uchar(big.at(1))), quint8(0x80 | 127));
    // 70000 = 0x0000000000011170: старшие байты нули, младшие — 0x11 0x70.
    QCOMPARE(quint8(uchar(big.at(8))), quint8(0x11));
    QCOMPARE(quint8(uchar(big.at(9))), quint8(0x70));

    // Маска снимается тем же разбором: раскладка у клиента и сервера одна,
    // поэтому проверяем круговоротом, а не побайтным XOR в тесте.
    QByteArray buffer =
        WebSocketClient::encodeFrame(WebSocketClient::Opcode::Text, "привет", 0xDEADBEEF);
    QVector<WebSocketClient::Frame> frames;
    QString error;
    QVERIFY2(WebSocketClient::decodeFrames(&buffer, &frames, &error), qPrintable(error));
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.first().payload, QByteArray("привет"));
    QVERIFY(buffer.isEmpty());
}

void TestWebSocket::decodeFramesAssemblesAndSkipsIncomplete()
{
    QVector<WebSocketClient::Frame> frames;
    QString error;
    // Кадр сервера без маски: два байта заголовка и текст. Байты заданы
    // fromHex: в «\x03abc» компилятор читает hex-escape до конца цифр.
    QByteArray buffer = QByteArray::fromHex("8103616263");
    QVERIFY(WebSocketClient::decodeFrames(&buffer, &frames, &error));
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.first().payload, QByteArrayLiteral("abc"));
    QVERIFY(buffer.isEmpty());

    // Неполный кадр — не ошибка: ждём следующую порцию, буфер цел.
    frames.clear();
    buffer = QByteArray::fromHex("81056162");
    QVERIFY(WebSocketClient::decodeFrames(&buffer, &frames, &error));
    QVERIFY(frames.isEmpty());
    QCOMPARE(buffer.size(), 4);

    // Фрагменты: начало без FIN, потом продолжение с FIN — склейка на стороне
    // клиента (снимок большой страницы приходит кусками).
    frames.clear();
    buffer = QByteArray::fromHex("010261628003636465");
    QVERIFY(WebSocketClient::decodeFrames(&buffer, &frames, &error));
    QCOMPARE(frames.size(), 2);
    QVERIFY(!frames.at(0).fin);
    QCOMPARE(frames.at(0).opcode, WebSocketClient::Opcode::Text);
    QVERIFY(frames.at(1).fin);
    QCOMPARE(frames.at(1).opcode, WebSocketClient::Opcode::Continuation);
}

void TestWebSocket::decodeFramesRejectsControlAndReserved()
{
    QVector<WebSocketClient::Frame> frames;
    QString error;
    // RSV-биты: расширения мы не просили, разобрать такой кадр нечем.
    QByteArray buffer = QByteArray::fromHex("C10161");
    QVERIFY(!WebSocketClient::decodeFrames(&buffer, &frames, &error));
    QVERIFY(!error.isEmpty());

    // Управляющий кадр длиннее 125 байт.
    error.clear();
    frames.clear();
    buffer = QByteArray::fromHex("897E0100");
    QVERIFY(!WebSocketClient::decodeFrames(&buffer, &frames, &error));
    QVERIFY(!error.isEmpty());

    // Фрагментированный ping: управляющий кадр обязан быть целым.
    error.clear();
    frames.clear();
    buffer = QByteArray::fromHex("0900");
    QVERIFY(!WebSocketClient::decodeFrames(&buffer, &frames, &error));

    // Неизвестный код кадра.
    error.clear();
    frames.clear();
    buffer = QByteArray::fromHex("8300");
    QVERIFY(!WebSocketClient::decodeFrames(&buffer, &frames, &error));
}

// Бинарный кадр не должен приходить в textMessage: вызывающий читает текст
// как JSON и на двоичных байтах молча получил бы пустой объект.
void TestWebSocket::binaryMessageStaysOutOfText()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));

    WebSocketClient client;
    QByteArray text;
    QByteArray binary;
    bool opened = false;
    QObject::connect(&client, &WebSocketClient::opened, &client, [&opened] { opened = true; });
    QObject::connect(&client, &WebSocketClient::textMessage, &client,
                     [&text](const QByteArray &payload) { text += payload; });
    QObject::connect(&client, &WebSocketClient::binaryMessage, &client,
                     [&binary](const QByteArray &payload) { binary += payload; });

    client.open(QUrl(QStringLiteral("ws://127.0.0.1:%1/devtools/page/1").arg(server.serverPort())));
    QTRY_VERIFY_WITH_TIMEOUT(server.hasPendingConnections(), 2000);
    QTcpSocket *peer = server.nextPendingConnection();
    QVERIFY(peer);
    QTRY_VERIFY_WITH_TIMEOUT(peer->bytesAvailable() > 0, 2000);

    // Ключ из запроса клиента: без верного Accept рукопожатие не сойдётся.
    const QByteArray request = peer->readAll();
    const QByteArray marker("Sec-WebSocket-Key: ");
    const int at = request.indexOf(marker);
    QVERIFY2(at >= 0, request.constData());
    QByteArray key = request.mid(at + marker.size());
    key = key.left(key.indexOf('\n')).trimmed();

    // Кадры сервера немаскированные: binary 0x82, текст 0x81, длина < 126.
    QByteArray reply = "HTTP/1.1 101 Switching Protocols\r\n"
                       "Upgrade: websocket\r\n"
                       "Connection: Upgrade\r\n"
                       "Sec-WebSocket-Accept: " +
                       WebSocketClient::acceptFor(key) + "\r\n\r\n";
    reply += QByteArray::fromHex("8202") + QByteArray("\x01\x02", 2);
    reply += QByteArray::fromHex("8102") + QByteArray("{}");
    QCOMPARE(peer->write(reply), qint64(reply.size()));
    QTRY_VERIFY_WITH_TIMEOUT(peer->bytesToWrite() == 0, 2000);

    QTRY_VERIFY_WITH_TIMEOUT(text == "{}", 2000);
    QVERIFY(opened);
    QCOMPARE(binary, QByteArray("\x01\x02", 2));
    QCOMPARE(text, QByteArray("{}"));
    peer->close();
}

class TestBrowserTools : public QObject
{
    Q_OBJECT

private slots:
    void actionListIsClosed();
    void pageUrlReusesWebPolicy();
    void launchArgumentsAreHeadlessAndOwnProfile();
    void devToolsUrlParsesChromeLine();
    void snapshotFormatNumbersAndClips();
    void elementFormatReadsFieldValue();
    void approvalCoversBrowser();
    void schemaHasBrowserOnlyWithFullAccess();
    void startupTimeoutFromEnv();
};

void TestBrowserTools::actionListIsClosed()
{
    QCOMPARE(BrowserTools::actions().size(), 6);
    for (const QString &action : BrowserTools::actions())
        QVERIFY2(BrowserTools::checkAction(action).isEmpty(), qPrintable(action));
    QVERIFY(!BrowserTools::checkAction(QString()).isEmpty());
    // Действия вне списка — отказ с перечислением допустимых: модель поправит
    // вызов, а не будет угадывать, что поняли.
    const QString refusal = BrowserTools::checkAction(QStringLiteral("navigate"));
    QVERIFY(refusal.contains(QStringLiteral("open")));
    QVERIFY(refusal.contains(QStringLiteral("navigate")));
    // Регистр и пробелы — не аргумент: модель вправе написать « OPEN ».
    QVERIFY(BrowserTools::checkAction(QStringLiteral(" OPEN ")).isEmpty());
}

void TestBrowserTools::pageUrlReusesWebPolicy()
{
    QString normalized;
    QVERIFY(BrowserTools::checkPageUrl(QStringLiteral("https://doc.qt.io/qt-6/"), &normalized)
                .isEmpty());
    QCOMPARE(normalized, QStringLiteral("https://doc.qt.io/qt-6/"));
    // Браузер не получает больше, чем web_fetch: ни локальной машины, ни
    // файлов, ни javascript: — через него ходить туда же, куда нельзя curl-ом.
    for (const QString &bad :
         {QStringLiteral("file:///etc/passwd"), QStringLiteral("about:blank"),
          QStringLiteral("http://localhost:8080/"), QStringLiteral("http://127.0.0.1/"),
          QStringLiteral("data:text/html,<b>hi</b>"), QStringLiteral("javascript:alert(1)")}) {
        QVERIFY2(!BrowserTools::checkPageUrl(bad).isEmpty(), qPrintable(bad));
    }
    // Локальные схемы открывает только сессия и только по флагу живого теста.
    const QString tempPage =
        QUrl::fromLocalFile(QDir::tempPath() + QStringLiteral("/a.html")).toString();
    QVERIFY(!BrowserTools::checkSessionUrl(tempPage).isEmpty());
    qputenv("CHUI_BROWSER_TEST_URLS", "1");
    QVERIFY(BrowserTools::checkSessionUrl(tempPage).isEmpty());
    // Флаг — только временный каталог: ни /etc/passwd, ни домашний файл.
    QVERIFY(!BrowserTools::checkSessionUrl(QStringLiteral("file:///etc/passwd")).isEmpty());
    QVERIFY(!BrowserTools::checkSessionUrl(
                 QUrl::fromLocalFile(QDir::homePath() + QStringLiteral("/a.html")).toString())
                 .isEmpty());
    QVERIFY(BrowserTools::checkSessionUrl(QStringLiteral("data:text/html,<b>hi</b>")).isEmpty());
    // И с флагом localhost остаётся запрещён: флаг — про схемы, не про хосты.
    QVERIFY(!BrowserTools::checkSessionUrl(QStringLiteral("http://127.0.0.1/")).isEmpty());
    qunsetenv("CHUI_BROWSER_TEST_URLS");
}

void TestBrowserTools::launchArgumentsAreHeadlessAndOwnProfile()
{
    const QStringList args = BrowserTools::launchArguments(QStringLiteral("/tmp/chui-profile"), 0);
    QVERIFY(args.contains(QStringLiteral("--headless=new")));
    QVERIFY(args.contains(QStringLiteral("--remote-debugging-port=0")));
    QVERIFY(args.contains(QStringLiteral("--user-data-dir=/tmp/chui-profile")));
    QVERIFY(args.contains(QStringLiteral("--disable-extensions")));
    // Песочница по умолчанию включена: страница — чужой код, и снимать её
    // можно только осознанно, окружением.
    QVERIFY(!args.contains(QStringLiteral("--no-sandbox")));
    qputenv("CHUI_BROWSER_NO_SANDBOX", "1");
    QVERIFY(BrowserTools::launchArguments(QStringLiteral("/tmp/p"), 9222)
                .contains(QStringLiteral("--no-sandbox")));
    qunsetenv("CHUI_BROWSER_NO_SANDBOX");
    // Порт попадает во флаг как есть (0 — свободный, фактический придёт в
    // строке «DevTools listening on»).
    QVERIFY(BrowserTools::launchArguments(QStringLiteral("/tmp/p"), 9222)
                .contains(QStringLiteral("--remote-debugging-port=9222")));
}

void TestBrowserTools::devToolsUrlParsesChromeLine()
{
    QUrl url;
    QVERIFY(BrowserTools::devToolsUrl(
        QByteArrayLiteral("DevTools listening on ws://127.0.0.1:45123/devtools/browser/8a5d-42"),
        &url));
    QCOMPARE(url.port(), 45123);
    QVERIFY(url.path().startsWith(QStringLiteral("/devtools/browser/")));
    // Обычный шум Chrome в stderr — не адрес.
    QVERIFY(!BrowserTools::devToolsUrl(QByteArrayLiteral("Failed to connect to the bus"), &url));
    QVERIFY(!BrowserTools::devToolsUrl(
        QByteArrayLiteral("DevTools listening on http://127.0.0.1:1/x"), &url));
    QVERIFY(!BrowserTools::devToolsUrl(QByteArrayLiteral("DevTools listening on ws://"), &url));
}

void TestBrowserTools::snapshotFormatNumbersAndClips()
{
    const QJsonObject value{
        {QStringLiteral("title"), QStringLiteral("Пример")},
        {QStringLiteral("url"), QStringLiteral("https://example.com/")},
        {QStringLiteral("ready"), QStringLiteral("complete")},
        {QStringLiteral("text"), QStringLiteral("Текст страницы")},
        {QStringLiteral("elements"),
         QJsonArray{
             QJsonObject{{QStringLiteral("index"), 0},
                         {QStringLiteral("tag"), QStringLiteral("a")},
                         {QStringLiteral("label"), QStringLiteral("Документация")},
                         {QStringLiteral("href"), QStringLiteral("https://example.com/doc")}},
             QJsonObject{{QStringLiteral("index"), 1},
                         {QStringLiteral("tag"), QStringLiteral("button")},
                         {QStringLiteral("label"), QStringLiteral("Войти")}},
             QJsonObject{{QStringLiteral("index"), 2},
                         {QStringLiteral("tag"), QStringLiteral("input")},
                         {QStringLiteral("label"), QStringLiteral("Поиск")},
                         {QStringLiteral("value"), QStringLiteral("qt")}}}}};
    const QString text = BrowserTools::formatSnapshot(value);
    QVERIFY2(text.contains(QStringLiteral("Страница: Пример")), qPrintable(text));
    QVERIFY(text.contains(QStringLiteral("Адрес: https://example.com/")));
    QVERIFY(text.contains(QStringLiteral("Текст страницы")));
    QVERIFY(text.contains(QStringLiteral("[0] a «Документация» → https://example.com/doc")));
    QVERIFY(text.contains(QStringLiteral("[1] button «Войти»")));
    QVERIFY(text.contains(QStringLiteral("[2] input «Поиск» = «qt»")));
    QVERIFY(!text.endsWith(QLatin1Char('\n')));

    // Незавершённая страница честно говорит об этом: иначе модель считает
    // пустой текст пустой страницей.
    const QString loading = BrowserTools::formatSnapshot(
        QJsonObject{{QStringLiteral("title"), QString()},
                    {QStringLiteral("url"), QStringLiteral("https://example.com/")},
                    {QStringLiteral("ready"), QStringLiteral("loading")},
                    {QStringLiteral("text"), QString()},
                    {QStringLiteral("elements"), QJsonArray{}}});
    QVERIFY(loading.contains(QStringLiteral("ещё грузится")));
    QVERIFY(loading.contains(QStringLiteral("(без заголовка)")));
    QVERIFY(loading.contains(QStringLiteral("кликать нечего")));
    QVERIFY(loading.contains(QStringLiteral("Текст: пустой")));
}

void TestBrowserTools::elementFormatReadsFieldValue()
{
    const QJsonObject field{{QStringLiteral("ok"), true},
                            {QStringLiteral("index"), 3},
                            {QStringLiteral("tag"), QStringLiteral("input")},
                            {QStringLiteral("label"), QStringLiteral("Поиск")},
                            {QStringLiteral("value"), QStringLiteral("qt")}};
    const QString text = BrowserTools::formatElement(field);
    QVERIFY2(text.contains(QStringLiteral("[3] input «Поиск»")), qPrintable(text));
    // У поля текст пустой, а содержимое — в value: без этого read по полю
    // отвечал бы пустой строкой.
    QVERIFY(text.contains(QStringLiteral("значение: qt")));

    // Отказ скрипта уходит модели как есть: «нет элемента» объясняет, что
    // нужен новый снимок.
    const QJsonObject missing{
        {QStringLiteral("ok"), false},
        {QStringLiteral("index"), 9},
        {QStringLiteral("error"), QStringLiteral("элемента 9 нет: сделай новый снимок")}};
    QCOMPARE(BrowserTools::formatElement(missing),
             QStringLiteral("элемента 9 нет: сделай новый снимок"));
}

void TestBrowserTools::approvalCoversBrowser()
{
    // Браузер в списке подтверждаемых: это исходящий трафик и процесс,
    // который исполняет чужие скрипты, а не чтение проекта. Список один на
    // схему и на контроллер (ToolSchema::approvalTools), поэтому проверяется
    // он, а не копия в ChatController.
    QVERIFY(ToolSchema::approvalTools().contains(QStringLiteral("browser")));
    QVERIFY(!ToolSchema::approvalTools().contains(QStringLiteral("read_file")));
    // Цель вызова названа: «разрешить browser» без действия и адреса ничего
    // не говорит о том, что именно разрешают.
    const QString open = BrowserTools::describeAction(
        QStringLiteral("open"),
        QJsonObject{{QStringLiteral("url"), QStringLiteral("https://example.com/a")}});
    QVERIFY2(open.contains(QStringLiteral("example.com/a")), qPrintable(open));
    const QString click = BrowserTools::describeAction(QStringLiteral("click"),
                                                       QJsonObject{{QStringLiteral("element"), 4}});
    QVERIFY2(click.contains(QStringLiteral("элемент 4")), qPrintable(click));
}

void TestBrowserTools::schemaHasBrowserOnlyWithFullAccess()
{
    const auto names = [](const QJsonArray &tools) {
        QStringList list;
        for (const QJsonValue &value : tools)
            list.append(value.toObject()
                            .value(QStringLiteral("function"))
                            .toObject()
                            .value(QStringLiteral("name"))
                            .toString());
        return list;
    };
    // «Спрашивать» браузера не даёт: разговор с браузером — это запрос наружу.
    QVERIFY(
        !names(ToolSchema::definitions(QStringLiteral("ask"))).contains(QStringLiteral("browser")));
    QVERIFY(
        names(ToolSchema::definitions(QStringLiteral("full"))).contains(QStringLiteral("browser")));
    QVERIFY(names(ToolSchema::definitions(QStringLiteral("confirm")))
                .contains(QStringLiteral("browser")));
    // /explain сеть не режет, /tests — режет: браузер там не нужен.
    QVERIFY(names(ToolSchema::definitions(QStringLiteral("full"), QStringLiteral("/explain")))
                .contains(QStringLiteral("browser")));
    QVERIFY(!names(ToolSchema::definitions(QStringLiteral("full"), QStringLiteral("/tests")))
                 .contains(QStringLiteral("browser")));
}

// Таймаут старта браузера: штатные 25 с двигаются окружением, а не заменяются
// «мгновенным отказом» от опечатки (TASKS.md, P1.7).
void TestBrowserTools::startupTimeoutFromEnv()
{
    QCOMPARE(BrowserTools::startupMs(), BrowserTools::kStartupMs);
    qputenv("CHUI_BROWSER_START_MS", "90000");
    QCOMPARE(BrowserTools::startupMs(), 90000);
    for (const char *bad : {"abc", "0", "-5", "999", "  "}) {
        qputenv("CHUI_BROWSER_START_MS", bad);
        QCOMPARE(BrowserTools::startupMs(), BrowserTools::kStartupMs);
    }
    // Верхняя граница: «подольше» — не «навсегда».
    qputenv("CHUI_BROWSER_START_MS", "99999999");
    QCOMPARE(BrowserTools::startupMs(), 600000);
    qunsetenv("CHUI_BROWSER_START_MS");
    QCOMPARE(BrowserTools::startupMs(), BrowserTools::kStartupMs);
}

// Живой браузер: тест запускает настоящий Chrome. Без Chrome в PATH он
// пропускается — как живой тест сетевых инструментов без сети.
class TestBrowserSession : public QObject
{
    Q_OBJECT

private slots:
    void livePageSnapshotClickTypeRead();
    void profileGuardRefusesSymlink();
    void chromeProgramRefusesUntrustedBin();
};

void TestBrowserSession::livePageSnapshotClickTypeRead()
{
    if (BrowserTools::chromeProgram().isEmpty())
        QSKIP("Chrome не найден — живой тест браузера пропущен");

    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    // Свой профиль и свой флаг: страницу открываем с диска, сети в тесте нет.
    qputenv("CHUI_BROWSER_PROFILE", profile.path().toUtf8());
    qputenv("CHUI_BROWSER_TEST_URLS", "1");
    // Живой Chrome под санитайзерами поднимается дольше штатных 25 с: тесту
    // нужен запас, а не чужой секундомер (P1.7).
    qputenv("CHUI_BROWSER_START_MS", "60000");

    QTemporaryDir pages;
    QVERIFY(pages.isValid());
    QFile html(pages.path() + QStringLiteral("/page.html"));
    QVERIFY(html.open(QIODevice::WriteOnly));
    html.write("<html><head><title>Тест браузера</title></head><body>"
               "<h1>Счёт: <span id='n'>0</span></h1>"
               "<button id='b' onclick=\"document.getElementById('n').textContent='42'\">"
               "Прибавить</button>"
               "<input id='q' placeholder='поиск'>"
               "</body></html>");
    html.close();

    BrowserSession session;
    QString output;
    bool ok = false;
    bool done = false;
    connect(&session, &BrowserSession::finished, this,
            [&output, &ok, &done](const QString &text, bool success) {
                output = text;
                ok = success;
                done = true;
            });
    // Запуск и ожидание сигнала: живой Chrome поднимается секунды, поэтому
    // ждём с запасом, а не «сколько получится».
    const auto startAction = [&](const QString &action, const QJsonObject &arguments) {
        done = false;
        output.clear();
        ok = false;
        session.run(action, arguments);
    };

    startAction(
        QStringLiteral("open"),
        QJsonObject{{QStringLiteral("url"),
                     QUrl::fromLocalFile(pages.path() + QStringLiteral("/page.html")).toString()}});
    QTRY_VERIFY_WITH_TIMEOUT(done, BrowserTools::startupMs() + BrowserTools::kCommandMs);
    QVERIFY2(ok, qPrintable(output));
    QVERIFY2(output.contains(QStringLiteral("Страница: Тест браузера")), qPrintable(output));
    QVERIFY2(output.contains(QStringLiteral("Счёт: 0")), qPrintable(output));
    // Элементы размечены: кнопка и поле — номера 0 и 1 в порядке разметки.
    QVERIFY2(output.contains(QStringLiteral("[0] button «Прибавить»")), qPrintable(output));
    QVERIFY2(output.contains(QStringLiteral("[1] input «поиск»")), qPrintable(output));

    // Клик по кнопке: ответ — новый снимок, а не «нажато». Текст на странице
    // меняется скриптом, поэтому проверяем именно его.
    startAction(QStringLiteral("click"), QJsonObject{{QStringLiteral("element"), 0}});
    QTRY_VERIFY_WITH_TIMEOUT(done, BrowserTools::startupMs() + BrowserTools::kCommandMs);
    QVERIFY2(ok, qPrintable(output));
    QVERIFY2(output.contains(QStringLiteral("Клик по «Прибавить»")), qPrintable(output));
    QVERIFY2(output.contains(QStringLiteral("Счёт: 42")), qPrintable(output));

    // Ввод: значение приходит из страницы, а не из наших предположений.
    startAction(QStringLiteral("type"),
                QJsonObject{{QStringLiteral("element"), 1},
                            {QStringLiteral("text"), QStringLiteral("qt")}});
    QTRY_VERIFY_WITH_TIMEOUT(done, BrowserTools::startupMs() + BrowserTools::kCommandMs);
    QVERIFY2(ok, qPrintable(output));
    QVERIFY2(output.contains(QStringLiteral("значение: qt")), qPrintable(output));

    // Чтение элемента в контекст: текст того самого поля.
    startAction(QStringLiteral("read"), QJsonObject{{QStringLiteral("element"), 1}});
    QTRY_VERIFY_WITH_TIMEOUT(done, BrowserTools::startupMs() + BrowserTools::kCommandMs);
    QVERIFY2(ok, qPrintable(output));
    QVERIFY2(output.contains(QStringLiteral("[1] input")), qPrintable(output));

    // Закрытие гасит процесс: после него сессия не «жива».
    startAction(QStringLiteral("close"), QJsonObject());
    QTRY_VERIFY_WITH_TIMEOUT(done, BrowserTools::startupMs() + BrowserTools::kCommandMs);
    QVERIFY2(ok, qPrintable(output));
    QVERIFY(!session.running());

    qunsetenv("CHUI_BROWSER_TEST_URLS");
    qunsetenv("CHUI_BROWSER_PROFILE");
    qunsetenv("CHUI_BROWSER_START_MS");
}

void TestBrowserSession::profileGuardRefusesSymlink()
{
    // CHUI_BROWSER_PROFILE — каталог человека: ссылку на чужой каталог (или на
    // файл) не берём, иначе браузер агента писал бы куки в чужое место.
    // Отказ случается до запуска Chrome, поэтому тест не живой.
    QTemporaryDir base;
    QVERIFY(base.isValid());
    const QString real = base.path() + QStringLiteral("/real");
    QVERIFY(QDir().mkpath(real));
    const QString link = base.path() + QStringLiteral("/link");
    QVERIFY(QFile::link(real, link));

    qputenv("CHUI_BROWSER_PROFILE", link.toUtf8());
    BrowserSession session;
    QString output;
    bool ok = true;
    bool done = false;
    connect(&session, &BrowserSession::finished, this,
            [&output, &ok, &done](const QString &text, bool success) {
                output = text;
                ok = success;
                done = true;
            });
    session.run(QStringLiteral("open"),
                QJsonObject{{QStringLiteral("url"), QStringLiteral("https://example.com/")}});
    QTRY_VERIFY_WITH_TIMEOUT(done, BrowserTools::kStartupMs);
    qunsetenv("CHUI_BROWSER_PROFILE");
    QVERIFY(!ok);
    QVERIFY2(output.contains(QStringLiteral("CHUI_BROWSER_PROFILE")), qPrintable(output));
}

// CHUI_BROWSER_BIN — путь из окружения: несуществующий файл, файл без бита
// выполнения и ссылка на чужой файл не запускаются.
void TestBrowserSession::chromeProgramRefusesUntrustedBin()
{
#ifdef Q_OS_WIN
    QSKIP("на Windows права и ссылки проверяет сам профиль пользователя");
#else
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    qputenv("CHUI_BROWSER_BIN", (dir.path() + QStringLiteral("/no-such-chrome")).toUtf8());
    QVERIFY(BrowserTools::chromeProgram().isEmpty());

    const QString plain = dir.filePath(QStringLiteral("chrome.sh"));
    {
        QFile file(plain);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("#!/bin/sh\n");
    }
    qputenv("CHUI_BROWSER_BIN", plain.toUtf8());
    QVERIFY(BrowserTools::chromeProgram().isEmpty()); // без бита выполнения

    QVERIFY(QFile::setPermissions(plain, QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                             QFileDevice::ExeOwner));
    QCOMPARE(BrowserTools::chromeProgram(), plain);

    const QString link = dir.filePath(QStringLiteral("chrome-link"));
    QVERIFY(QFile::link(plain, link));
    qputenv("CHUI_BROWSER_BIN", link.toUtf8());
    QVERIFY(BrowserTools::chromeProgram().isEmpty()); // ссылка не запускается

    qunsetenv("CHUI_BROWSER_BIN");
#endif
}

// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestWebSocket(int argc, char **argv)
{
    TestWebSocket test;
    return QTest::qExec(&test, argc, argv);
}

int runTestBrowserTools(int argc, char **argv)
{
    TestBrowserTools test;
    return QTest::qExec(&test, argc, argv);
}

int runTestBrowserSession(int argc, char **argv)
{
    TestBrowserSession test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "WebTests.moc"
