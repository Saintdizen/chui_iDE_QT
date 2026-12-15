#include "ai/GhostTextClient.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

GhostTextClient::GhostTextClient(QObject *parent)
    : QObject(parent), m_ownedNetwork(new QNetworkAccessManager(this)),
      m_idle(new QTimer(this))
{
    m_network = m_ownedNetwork;
    m_idle->setSingleShot(true);
    m_idle->setInterval(kIdleMs);
    connect(m_idle, &QTimer::timeout, this, [this] { start(); });
}

GhostTextClient::~GhostTextClient()
{
    abortReply();
}

void GhostTextClient::setTransport(QNetworkAccessManager *manager)
{
    m_network = manager ? manager : m_ownedNetwork;
}

void GhostTextClient::setProvider(const QString &baseUrl, const QString &apiKey,
                                  const QString &model, const QString &authHeader,
                                  const QString &authPrefix)
{
    m_baseUrl = baseUrl;
    m_apiKey = apiKey;
    m_model = model;
    m_authHeader = authHeader.trimmed();
    m_authPrefix = authPrefix;
}

// Снять текущий ответ: отключить сигналы и отпустить. Отключение — до abort:
// QNetworkReply::abort у настоящего ответа шлёт finished, и без этого
// обработчик принял бы обрыв за конец ответа и показал обрезанный текст.
void GhostTextClient::abortReply()
{
    if (!m_reply)
        return;
    QNetworkReply *reply = m_reply;
    m_reply = nullptr;
    reply->disconnect(this);
    reply->abort();
    reply->deleteLater();
    m_streamBuf.clear();
    m_sawData = false;
    m_sse = false;
}

void GhostTextClient::setSuggestion(int anchor, const QString &suggestion)
{
    const int nextAnchor = suggestion.isEmpty() ? -1 : anchor;
    if (m_anchor == nextAnchor && m_suggestion == suggestion)
        return;
    m_anchor = nextAnchor;
    m_suggestion = suggestion;
    emit changed();
}

void GhostTextClient::cancel()
{
    m_idle->stop();
    abortReply();
    m_raw.clear();
    m_requestAnchor = -1;
    setSuggestion(-1, QString());
}

void GhostTextClient::request(const QString &path, const QString &language, const QString &text,
                              int position)
{
    // Новая просьба всегда отменяет прежнюю: подсказка про старое место
    // устарела в тот же миг, а два ответа разом показывать нечего.
    abortReply();
    m_idle->stop();
    setSuggestion(-1, QString());

    if (path.isEmpty() || text.isEmpty() || m_baseUrl.isEmpty() || m_model.isEmpty()) {
        m_requestAnchor = -1;
        return;
    }

    const int at = qBound(0, position, text.size());
    m_requestAnchor = at;
    m_language = language;

    // Окно вокруг каретки: большой файл целиком — лишние токены и задержка.
    // Границу двигаем к переводу строки, чтобы не разрезать строку кода
    // пополам: модель дописывает строку, а не половину токена.
    QString prefix = text.left(at);
    if (prefix.size() > kPrefixChars) {
        prefix = prefix.right(kPrefixChars);
        const int nl = prefix.indexOf(QLatin1Char('\n'));
        if (nl >= 0 && nl + 1 < prefix.size())
            prefix = prefix.mid(nl + 1);
    }
    QString suffix = text.mid(at);
    if (suffix.size() > kSuffixChars) {
        suffix = suffix.left(kSuffixChars);
        const int nl = suffix.lastIndexOf(QLatin1Char('\n'));
        if (nl > 0)
            suffix = suffix.left(nl + 1);
    }
    m_prefix = prefix;
    m_suffix = suffix;
    m_raw.clear();
    m_streamBuf.clear();
    m_sawData = false;
    m_sse = false;

    m_idle->start(kIdleMs);
}

void GhostTextClient::start()
{
    if (m_baseUrl.isEmpty() || m_model.isEmpty() || m_requestAnchor < 0)
        return;

    QNetworkRequest request{QUrl(m_baseUrl + QStringLiteral("/chat/completions"))};
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!m_apiKey.isEmpty()) {
        const QByteArray name =
            (m_authHeader.isEmpty() ? QStringLiteral("Authorization") : m_authHeader).toUtf8();
        request.setRawHeader(name, (m_authPrefix + m_apiKey).toUtf8());
    }

    const QJsonObject body = buildBody(m_model, m_language, m_prefix, m_suffix);
    QNetworkReply *reply =
        m_network->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_reply = reply;
    connect(reply, &QNetworkReply::readyRead, this, [this, reply] {
        if (reply != m_reply)
            return;
        readStream(reply);
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        // Ответ устарел (новая просьба или cancel) — молча уходим.
        if (reply != m_reply) {
            reply->deleteLater();
            return;
        }
        readStream(reply);
        m_reply = nullptr;
        finishStream(reply);
        reply->deleteLater();
    });
}

// Разбор потока: строки «data: {…}» как у чата, но с одной разницей — текст
// показывается сразу, а не копится до конца. Формат, как и в ChatController,
// определяется по первому значащему байту: «{» — целый JSON (прокси мог
// проигнорировать stream), «d»/«:» — SSE.
void GhostTextClient::readStream(QNetworkReply *reply)
{
    const QByteArray chunk = reply->readAll();
    if (chunk.isEmpty())
        return;
    m_streamBuf += chunk;
    if (!m_sawData) {
        const QByteArray probe = m_streamBuf.trimmed();
        if (probe.isEmpty())
            return;
        const char first = probe.at(0);
        if (first == '{' || first == '[')
            m_sse = false;
        else if (first == 'd' || first == ':')
            m_sse = true;
        else
            return; // байтов мало — решение по одному байту ошиблось бы
        m_sawData = true;
    }
    if (!m_sse)
        return; // целое тело разберём в finishStream, когда оно придёт целиком

    int from = 0;
    int nl = m_streamBuf.indexOf('\n', from);
    while (nl >= 0) {
        consumeLine(m_streamBuf.mid(from, nl - from).trimmed());
        from = nl + 1;
        nl = m_streamBuf.indexOf('\n', from);
    }
    m_streamBuf.remove(0, from);
}

void GhostTextClient::consumeLine(const QByteArray &line)
{
    if (!line.startsWith("data:"))
        return;
    const QByteArray data = line.mid(5).trimmed();
    if (data.isEmpty() || data == "[DONE]")
        return;
    const QJsonObject chunk = QJsonDocument::fromJson(data).object();
    const QJsonArray choices = chunk.value(QStringLiteral("choices")).toArray();
    if (choices.isEmpty())
        return;
    const QJsonObject delta =
        choices.first().toObject().value(QStringLiteral("delta")).toObject();
    const QString piece = delta.value(QStringLiteral("content")).toString();
    if (piece.isEmpty())
        return;
    m_raw += piece;
    // Показываем уже пришедшее: подсказка растёт вместе с ответом, а не
    // появляется целиком в конце.
    setSuggestion(m_requestAnchor, cleanContinuation(m_raw, m_suffix));
}

void GhostTextClient::finishStream(QNetworkReply *reply)
{
    // Ошибка сети или HTTP: подсказки не будет, но и шума в статусбаре тоже —
    // ghost-text спрашивается сам, без действия человека.
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError || (status != 0 && status >= 400)) {
        m_raw.clear();
        setSuggestion(-1, QString());
        return;
    }

    if (m_sse) {
        // Последняя строка потока могла прийти без перевода строки.
        const QByteArray tail = m_streamBuf.trimmed();
        m_streamBuf.clear();
        if (!tail.isEmpty())
            consumeLine(tail);
    } else if (m_sawData || !m_streamBuf.trimmed().isEmpty()) {
        // Целое тело: choices[0].message.content (обычный ответ) или
        // choices[0].delta.content (стриминг, склеенный прокси в один JSON).
        const QJsonObject root = QJsonDocument::fromJson(m_streamBuf).object();
        m_streamBuf.clear();
        const QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
        if (!choices.isEmpty()) {
            const QJsonObject choice = choices.first().toObject();
            QString text = choice.value(QStringLiteral("message"))
                               .toObject()
                               .value(QStringLiteral("content"))
                               .toString();
            if (text.isEmpty())
                text = choice.value(QStringLiteral("delta"))
                           .toObject()
                           .value(QStringLiteral("content"))
                           .toString();
            m_raw += text;
        }
    }
    setSuggestion(m_requestAnchor, cleanContinuation(m_raw, m_suffix));
}

QJsonObject GhostTextClient::buildBody(const QString &model, const QString &language,
                                       const QString &prefix, const QString &suffix)
{
    QString system = QStringLiteral(
        "Ты — автодополнение кода в редакторе. Продолжи код с места %1. Верни только "
        "текст продолжения — без объяснений, без markdown и без повторения уже "
        "написанного до и после %1. Если продолжение не очевидно, верни пустую строку. "
        "Не больше %2 строк.")
                         .arg(QLatin1String(kCursorMark))
                         .arg(kMaxLines);
    if (!language.isEmpty())
        system += QStringLiteral(" Язык: %1.").arg(language);

    QJsonArray messages;
    messages.append(
        QJsonObject{{QStringLiteral("role"), QStringLiteral("system")},
                    {QStringLiteral("content"), system}});
    messages.append(
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                    {QStringLiteral("content"),
                     prefix + QLatin1String(kCursorMark) + suffix}});

    QJsonObject body;
    body.insert(QStringLiteral("model"), model);
    body.insert(QStringLiteral("messages"), messages);
    body.insert(QStringLiteral("stream"), true);
    // Temperature не шлём: размышляющие модели её игнорируют или отвергают,
    // а для короткого продолжения она всё равно ничего не решает.
    body.insert(QStringLiteral("max_tokens"), kMaxTokens);
    return body;
}

QString GhostTextClient::cleanContinuation(const QString &raw, const QString &suffix)
{
    QString text = raw;
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    // Markdown-заборы модель добавляет по привычке: ```cpp … ``` после каретки —
    // это разметка ответа, а не код файла. Верхний забор снимаем вместе со
    // строкой языка, закрывающий — с хвоста. Пока ответ идёт кусками, забор
    // может быть недописан («``»): тогда подсказки просто нет, и это честно.
    if (text.startsWith(QStringLiteral("```"))) {
        const int nl = text.indexOf(QLatin1Char('\n'));
        text = nl < 0 ? QString() : text.mid(nl + 1);
    } else if (!text.isEmpty() && text.size() < 3 &&
               text == QString(text.size(), QLatin1Char('`'))) {
        // Недописанный забор в начале (ответ идёт кусками): «`» и «``» — не
        // код. Пустая подсказка лучше, чем вспышка разметки.
        return QString();
    }
    // Закрывающий забор мог прийти с переводом строки после него: хвостовые
    // пробелы отрезаем до проверки, а сам забор — с конца текста.
    int tail = text.size();
    while (tail > 0 && text.at(tail - 1).isSpace())
        --tail;
    if (tail >= 3 && text.mid(tail - 3, 3) == QStringLiteral("```")) {
        text.truncate(tail - 3);
        if (text.endsWith(QLatin1Char('\n')))
            text.chop(1);
    }

    // Модель часто повторяет то, что уже стоит справа от каретки: убираем
    // длиннейший хвост подсказки, совпавший с началом суффикса. Иначе Tab
    // вставил бы «return 0;return 0;» — суффикс-то в файле уже есть.
    const int maxOverlap = qMin(text.size(), suffix.size());
    for (int k = maxOverlap; k > 0; --k) {
        if (suffix.startsWith(text.right(k))) {
            text.chop(k);
            break;
        }
    }

    if (text.size() > kMaxChars)
        text.truncate(kMaxChars);
    int lines = 0;
    for (int i = 0; i < text.size(); ++i) {
        if (text.at(i) == QLatin1Char('\n') && ++lines >= kMaxLines) {
            text.truncate(i);
            break;
        }
    }
    // Хвостовые пробелы и пустые строки не показываем: подсказка — это код,
    // а не место под курсором.
    while (!text.isEmpty() && text.at(text.size() - 1).isSpace())
        text.chop(1);
    return text;
}
