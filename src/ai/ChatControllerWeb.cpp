// web_* и браузерный инструмент: запросы, ответы, сброс.
//
// Часть ChatController: см. src/ai/ChatControllerPrivate.h и ChatController.h.

#include "ai/ChatController.h"

#include "ai/ChatControllerPrivate.h"

using namespace chui::ai::chatdetail;

// Сеть: web_fetch читает страницу по адресу, web_answer — короткий факт из
// DuckDuckGo Instant Answer. Проверки адреса, кодировки и разбор HTML живут в
// WebTools (тестируются без сети); здесь только транспорт: таймаут, потолок
// тела, редиректы по одному и возврат результата в шаг.
void ChatController::startWeb(const QJsonObject &call, const QString &name,
                              const QJsonObject &arguments)
{
    // Сеть — исходящий трафик: вопрос уходит наружу, страница приходит внутрь.
    // Как run_command, инструменты запрещены только при доступе «Спрашивать»;
    // отказ нужен и здесь, а не только в схеме: шаг мог начаться до смены
    // режима. Режим подтверждения доходит сюда уже разрешённым.
    if (m_settings.access == QLatin1String("ask")) {
        completeCallAsync(call,
                          QStringLiteral("сеть запрещена: доступ «Спрашивать». "
                                         "Предложи, что открыть, текстом."),
                          0, false);
        return;
    }

    // Бюджет сети на ход. Кончился — вызов закрывается ошибкой, а не «стоп»:
    // прочитанное уже у модели, и шаг должен дойти до ответа, а не замереть.
    if (m_webCalls >= m_webCallBudget) {
        completeCallAsync(call,
                          QStringLiteral("бюджет сети на ход исчерпан: %1 вызовов из %2. "
                                         "Дальше — отвечай по уже прочитанному или спроси "
                                         "человека, что открыть.")
                              .arg(m_webCalls)
                              .arg(m_webCallBudget),
                          0, false);
        return;
    }
    // Бюджет времени на ход: вызовов может остаться много, а секунд — нет.
    // Три медленных сайта по 19 с иначе держали бы шаг около минуты, и видно
    // это было бы только по выросшему счёту.
    if (m_webBudgetMs > 0 && m_webSpentMs >= m_webBudgetMs) {
        completeCallAsync(call,
                          QStringLiteral("бюджет времени сети на ход исчерпан: %1 с из %2. "
                                         "Дальше — отвечай по уже прочитанному или спроси "
                                         "человека, что открыть.")
                              .arg(m_webSpentMs / 1000)
                              .arg(m_webBudgetMs / 1000),
                          0, false);
        return;
    }
    ++m_webCalls;

    QUrl url;
    m_webQuery.clear();
    if (name == QLatin1String("web_answer")) {
        const QString query = arguments.value(QStringLiteral("query")).toString().trimmed();
        if (query.isEmpty()) {
            completeCallAsync(call, QStringLiteral("пустой query: нужен вопрос или термин"), 0,
                              false);
            return;
        }
        QUrlQuery params;
        params.addQueryItem(QStringLiteral("q"), query);
        params.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
        // no_html=1 — Instant Answer приходит текстом: разметку внутри JSON
        // разбирать незачем, а skip_disambig — без страниц неоднозначностей.
        params.addQueryItem(QStringLiteral("no_html"), QStringLiteral("1"));
        params.addQueryItem(QStringLiteral("skip_disambig"), QStringLiteral("1"));
        url = QUrl(QStringLiteral("https://api.duckduckgo.com/"));
        url.setQuery(params);
        m_webQuery = query;
        m_webAnswer = true;
    } else {
        const QString raw = arguments.value(QStringLiteral("url")).toString();
        // Адрес из checkUrl — уже кодированный (пробел в пути стал %20):
        // в сеть уходит ровно то, что проверили, а не «как разберётся QUrl».
        QString normalized;
        const QString refusal = WebTools::checkUrl(raw, &normalized);
        if (!refusal.isEmpty()) {
            completeCallAsync(call, refusal, 0, false);
            return;
        }
        url = QUrl(normalized);
        m_webAnswer = false;
    }

    m_webCall = call;
    m_webTimedOut = false;
    // Часы вызова идут весь вызов, включая редиректы: бюджет хода — про время
    // в сети, а не про число хопов.
    m_webClock.start();
    m_webBody.clear();
    m_webTruncated = false;
    m_webHop = 0;
    m_webStatus = 0;
    m_webContentType.clear();
    requestWeb(url, 0);
}

void ChatController::requestWeb(const QUrl &url, int hop)
{
    m_webUrl = url;
    m_webHop = hop;

    // Строка уже прошла WebTools::checkUrl, но имя вроде localtest.me ведёт в
    // 127.0.0.1: нужен резолв. Он блокирующий, поэтому в пуле агента, а не в
    // UI-потоке; ответ DNS из прошлого вызова отсекается номером.
    const quint64 seq = ++m_webResolveSeq;
    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher, url, seq] {
        watcher->deleteLater();
        if (seq != m_webResolveSeq || m_webCall.isEmpty())
            return;
        const QString refusal = watcher->result();
        if (!refusal.isEmpty()) {
            qInfo("[INFO] WEB отказ %s: %s", qUtf8Printable(url.toString()),
                  qUtf8Printable(refusal));
            finishWeb(refusal, false);
            return;
        }
        sendWebRequest(url);
    });
    watcher->setFuture(
        QtConcurrent::run(m_agentPool, [url] { return WebTools::checkResolvedHost(url); }));
}

void ChatController::sendWebRequest(const QUrl &url)
{
    QNetworkRequest request{url};
    // Редиректы — вручную: NoLessSafeRedirectPolicy сходил бы по адресу, который
    // WebTools не проверял (публичная ссылка на localhost обошла бы запрет).
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute,
                         QNetworkRequest::PreferNetwork);
    // Свой User-Agent обязателен: на пустой серверы отвечают 403, а этот ещё и
    // честно говорит, кто пришёл.
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("chui_iDE/1.0 (+agent web tools)"));
    request.setRawHeader("Accept", "text/html,application/json;q=0.9,text/plain;q=0.8,*/*;q=0.5");

    // Таймер создаётся один раз; взводится он ниже и живёт весь вызов, включая
    // редиректы.
    if (!m_webTimeout) {
        m_webTimeout = new QTimer(this);
        m_webTimeout->setSingleShot(true);
        connect(m_webTimeout, &QTimer::timeout, this, [this] {
            // Пустой вызов означает, что закрывать нечего: таймер остался от
            // прошлого раза. Проверка по m_webReply не годится — между
            // редиректами ответа в руках нет, а вызов идёт.
            if (m_webCall.isEmpty())
                return;
            qInfo("[INFO] WEB timeout %s", qUtf8Printable(m_webUrl.toString()));
            m_webTimedOut = true;
            abortWeb();
            finishWeb(QStringLiteral("таймаут %1 с: %2")
                          .arg(m_webTimerMs / 1000)
                          .arg(m_webUrl.toString()),
                      false);
        });
    }
    // Таймаут — на весь вызов, а не на каждый хоп: иначе пять редиректов
    // растянули бы шаг на пять раз по двадцать секунд. Остаток бюджета времени
    // хода режет его: вызов, начатый на последней секунде, не тянет свои 20 с.
    m_webTimerMs = m_webTimeoutMs;
    if (m_webBudgetMs > 0 && m_webTimerMs > 0) {
        const qint64 leftMs = m_webBudgetMs - m_webSpentMs;
        m_webTimerMs = int(qMin<qint64>(m_webTimerMs, qMax<qint64>(1, leftMs)));
    }
    if (m_webTimerMs > 0 && !m_webTimeout->isActive())
        m_webTimeout->start(m_webTimerMs);

    m_webReply = m_network->get(request);
    QNetworkReply *reply = m_webReply;
    // Тело копим порциями: страница в сотни мегабайт не должна оказаться в
    // памяти целиком, а 12 КБ модели от этого не меняются.
    connect(reply, &QNetworkReply::readyRead, this, [this, reply] {
        if (reply != m_webReply)
            return;
        m_webBody += reply->readAll();
        if (m_webBody.size() <= WebTools::kFetchMaxBytes)
            return;
        m_webBody.truncate(WebTools::kFetchMaxBytes);
        m_webTruncated = true;
        // Дальше качать незачем: обрываем, а finished с OperationCanceledError
        // разберётся как наше усечение, а не как ошибка сети (см. handleWebReply).
        reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] { handleWebReply(reply); });
}

void ChatController::handleWebReply(QNetworkReply *reply)
{
    if (reply != m_webReply) {
        reply->deleteLater();
        return; // ответ устарел: вызов оборвали и, возможно, начали новый
    }
    m_webReply = nullptr;
    // Таймер здесь не останавливаем: если это редирект, бюджет вызова
    // продолжает идти (см. requestWeb). Закроет его finishWeb/abortWeb.

    // Хвост тела: последняя порция могла прийти вместе с finished.
    m_webBody += reply->readAll();
    if (m_webBody.size() > WebTools::kFetchMaxBytes) {
        m_webBody.truncate(WebTools::kFetchMaxBytes);
        m_webTruncated = true;
    }

    const QVariant redirect = reply->attribute(QNetworkRequest::RedirectionTargetAttribute);
    if (!m_webTruncated && redirect.isValid() && !redirect.toUrl().isEmpty()) {
        const QUrl next = reply->url().resolved(redirect.toUrl());
        if (m_webHop >= WebTools::kFetchRedirects) {
            reply->deleteLater();
            finishWeb(QStringLiteral("слишком много редиректов (больше %1)")
                          .arg(WebTools::kFetchRedirects),
                      false);
            return;
        }
        // Проверяем и идём дальше по каноническому адресу (toEncoded):
        // QUrl отдаёт query раскодированным, и «%20» в адресе редиректа
        // становился пробелом — запрос ушёл бы по другому адресу, чем
        // проверили (checkUrl теперь сам возвращает кодированный).
        QString checked;
        const QString refusal = WebTools::checkUrl(QString::fromUtf8(next.toEncoded()), &checked);
        if (!refusal.isEmpty()) {
            reply->deleteLater();
            finishWeb(QStringLiteral("редирект на запрещённый адрес (%1): %2")
                          .arg(refusal, next.toString()),
                      false);
            return;
        }
        m_webBody.clear();
        reply->deleteLater();
        requestWeb(QUrl(checked), m_webHop + 1);
        return;
    }

    m_webStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    m_webContentType = reply->header(QNetworkRequest::ContentTypeHeader).toString();
    const QNetworkReply::NetworkError error = reply->error();
    // Текст ошибки читаем до deleteLater: после него объект живёт только до
    // возврата в цикл событий, и брать у него что-то — лотерея.
    const QString errorText = reply->errorString();
    reply->deleteLater();

    // Усечение тела обрывает запрос сами: это наш потолок, а не ошибка сети.
    if (error != QNetworkReply::NoError && !m_webTruncated) {
        QString text = errorText;
        if (m_webStatus > 0)
            text = QStringLiteral("HTTP %1 · %2").arg(m_webStatus).arg(text);
        finishWeb(text, false);
        return;
    }

    // Страница с 404 — это всё ещё честный текст: модели он полезнее, чем
    // «ошибка», но зелёной шапка быть не должна.
    const bool ok = m_webStatus == 0 ? error == QNetworkReply::NoError : m_webStatus < 400;
    if (m_webAnswer) {
        const QJsonObject root = QJsonDocument::fromJson(m_webBody).object();
        if (root.isEmpty()) {
            finishWeb(QStringLiteral("Instant Answer не разобрался: пришёл не JSON (http %1)")
                          .arg(m_webStatus),
                      false);
            return;
        }
        finishWeb(WebTools::formatAnswer(m_webQuery, root), ok);
        return;
    }

    const QString text = WebTools::pageText(m_webBody, m_webContentType);
    finishWeb(WebTools::formatPage(m_webUrl, m_webStatus, m_webContentType, m_webBody.size(),
                                   m_webTruncated, text),
              ok);
}

void ChatController::finishWeb(const QString &output, bool ok)
{
    if (m_webTimeout)
        m_webTimeout->stop();
    if (m_webReply) {
        QNetworkReply *reply = m_webReply;
        m_webReply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }

    // Время вызова уходит в бюджет хода: вызов закрывается и вовремя, и по
    // таймауту, и редиректом на запрещённый адрес — всё это секунды в сети.
    if (m_webClock.isValid()) {
        qint64 spent = m_webClock.elapsed();
        // Таймаут, равный остатку бюджета, — это выбор остатка до конца (он же
        // и был урезан): таймер срабатывает на миллисекунду раньше, а бюджет
        // должен закрыться, иначе следующий вызов всё равно пойдёт в сеть и
        // снова утрётся в тот же остаток.
        const qint64 leftMs = qint64(m_webBudgetMs) - m_webSpentMs;
        if (m_webTimedOut && leftMs > 0 && m_webTimerMs >= leftMs)
            spent = qMax(spent, leftMs);
        m_webSpentMs += spent;
        m_webClock.invalidate();
    }
    const QJsonObject call = m_webCall;
    m_webCall = QJsonObject();
    const int elapsedMs = int(m_toolClock.elapsed());
    qInfo("[INFO] WEB ok=%d %dms spent=%lldms/%dms %s", int(ok), elapsedMs,
          static_cast<long long>(m_webSpentMs), m_webBudgetMs, qUtf8Printable(m_webUrl.toString()));
    m_webBody.clear();
    completeCallAsync(call, output, elapsedMs, ok);
}

void ChatController::abortWeb()
{
    if (m_webTimeout)
        m_webTimeout->stop();
    // Резолв в полёте тоже отменяется: его ответ уже не должен уйти в сеть.
    ++m_webResolveSeq;
    if (!m_webReply)
        return;
    QNetworkReply *reply = m_webReply;
    m_webReply = nullptr;
    reply->disconnect(this);
    reply->abort();
    reply->deleteLater();
}

// Браузер агента: отдельный процесс Chrome и CDP по WebSocket. Правила здесь
// те же, что у сети, и по той же причине: страница уходит наружу, а сюда
// приходит чужой текст, который модель прочитает как свой контекст. Отличие
// одно — вызов запускает процесс, поэтому бюджет браузера отдельный (цена
// вызова другая: сотни мегабайт и секунды на страницу, а не один GET).
void ChatController::startBrowser(const QJsonObject &call, const QJsonObject &arguments)
{
    if (m_settings.access == QLatin1String("ask")) {
        completeCallAsync(call,
                          QStringLiteral("браузер запрещён: доступ «Спрашивать». "
                                         "Предложи, что открыть, текстом."),
                          0, false);
        return;
    }
    if (m_browserCalls >= m_browserCallBudget) {
        completeCallAsync(call,
                          QStringLiteral("бюджет браузера на ход исчерпан: %1 вызовов из %2. "
                                         "Дальше — отвечай по уже увиденному или спроси "
                                         "человека, что открыть.")
                              .arg(m_browserCalls)
                              .arg(m_browserCallBudget),
                          0, false);
        return;
    }
    if (m_browserBudgetMs > 0 && m_browserSpentMs >= m_browserBudgetMs) {
        completeCallAsync(call,
                          QStringLiteral("бюджет времени браузера на ход исчерпан: %1 с из %2. "
                                         "Дальше — отвечай по уже увиденному.")
                              .arg(m_browserSpentMs / 1000)
                              .arg(m_browserBudgetMs / 1000),
                          0, false);
        return;
    }
    ++m_browserCalls;

    const QString action = arguments.value(QStringLiteral("action")).toString().trimmed().toLower();
    const QString refusal = BrowserTools::checkAction(action);
    if (!refusal.isEmpty()) {
        completeCallAsync(call, refusal, 0, false);
        return;
    }
    // Аргументы проверяются до запуска: подъём Chrome — это секунды, и тратить
    // их на вызов без адреса или с номером элемента, которого никто не видел,
    // незачем. Проверка повторяется в сессии — там адрес уже уходит в браузер.
    QString openUrl;
    if (action == QLatin1String("open")) {
        const QString urlRefusal =
            BrowserTools::checkPageUrl(arguments.value(QStringLiteral("url")).toString(), &openUrl);
        if (!urlRefusal.isEmpty()) {
            completeCallAsync(call, urlRefusal, 0, false);
            return;
        }
    } else if (action == QLatin1String("click") || action == QLatin1String("type") ||
               action == QLatin1String("read")) {
        if (arguments.value(QStringLiteral("element")).toInt(-1) < 0) {
            completeCallAsync(call,
                              QStringLiteral("нужен element — номер из снимка "
                                             "(сначала action snapshot)"),
                              0, false);
            return;
        }
        if (action == QLatin1String("type") &&
            arguments.value(QStringLiteral("text")).toString().isEmpty()) {
            completeCallAsync(call, QStringLiteral("для type нужен text"), 0, false);
            return;
        }
    }

    m_browserCall = call;
    m_browserClock.start();
    if (action != QLatin1String("open")) {
        launchBrowser(action, arguments);
        return;
    }
    // Адрес проверен по строке, но имя вроде localtest.me ведёт в 127.0.0.1:
    // резолв — в пуле агента, как у web_fetch, и только потом запуск Chrome.
    const quint64 seq = ++m_browserResolveSeq;
    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this,
            [this, watcher, action, arguments, seq] {
                watcher->deleteLater();
                if (seq != m_browserResolveSeq || m_browserCall.isEmpty())
                    return;
                const QString refused = watcher->result();
                if (!refused.isEmpty()) {
                    finishBrowser(refused, false);
                    return;
                }
                launchBrowser(action, arguments);
            });
    watcher->setFuture(QtConcurrent::run(
        m_agentPool, [url = QUrl(openUrl)] { return WebTools::checkResolvedHost(url); }));
}

void ChatController::launchBrowser(const QString &action, const QJsonObject &arguments)
{
    if (!m_browser) {
        // Сессия одна на контроллер: вызовы шага идут строго по очереди, и
        // страница между ними должна остаться той же (open → click → снимок).
        m_browser = new BrowserSession(this);
        connect(m_browser, &BrowserSession::finished, this, &ChatController::finishBrowser);
        connect(m_browser, &BrowserSession::phase, this, [this](const QString &text) {
            // Стадия — в статусбар: запуск Chrome и переход занимают секунды,
            // и «ничего не происходит» на экране было бы ложью.
            if (m_busy)
                setStatus(text);
        });
    }
    qInfo("[INFO] BROWSER start %s",
          qUtf8Printable(BrowserTools::describeAction(action, arguments)));
    m_browser->run(action, arguments);
}

// Хвост вызова браузера. Пустой m_browserCall означает, что «стоп» или новый
// ход уже забрали вызов: его результат в ленту не пойдёт.
void ChatController::finishBrowser(const QString &output, bool ok)
{
    if (m_browserClock.isValid()) {
        m_browserSpentMs += m_browserClock.elapsed();
        m_browserClock.invalidate();
    }
    const QJsonObject call = m_browserCall;
    m_browserCall = QJsonObject();
    if (call.isEmpty())
        return;
    const int elapsedMs = int(m_toolClock.elapsed());
    qInfo("[INFO] BROWSER ok=%d %dms spent=%lldms/%dms", int(ok), elapsedMs,
          static_cast<long long>(m_browserSpentMs), m_browserBudgetMs);
    completeCallAsync(call, output, elapsedMs, ok);
}

void ChatController::abortBrowser()
{
    m_browserCall = QJsonObject();
    // Резолв в полёте тоже отменяется: его ответ не должен запустить Chrome.
    ++m_browserResolveSeq;
    if (m_browserClock.isValid()) {
        m_browserSpentMs += m_browserClock.elapsed();
        m_browserClock.invalidate();
    }
    if (m_browser)
        m_browser->abort();
    }