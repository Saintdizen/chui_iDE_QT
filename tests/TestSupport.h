// Общие помощники тестов: файл во временном каталоге, права «только владелец»,
// буфер обмена, картинка с настоящими размерами, запуск git, подменённый
// сетевой транспорт, живая страница, имена и цена схемы инструментов.
//
// Заголовок без .cpp: функции inline, потому что файл тестов теперь не один и
// помощник нужен сразу нескольким. Namespace test_support — чтобы имена вроде
// writeFile не спорили с символами приложения, которые линкуются в тесты; в
// каждом файле рядом стоит `using namespace test_support;`.
#pragma once

#include "TestCommon.h"

namespace test_support {

// Файл в каталоге теста: разбору буфера важны путь, размер и mime, а не байты.
inline QString writeFile(const QTemporaryDir &dir, const QString &name, const QByteArray &bytes)
{
    const QString path = dir.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return QString();
    file.write(bytes);
    file.close();
    return path;
}

// Разреженный файл нужного размера: потолок проверяется по QFileInfo::size,
// поэтому мегабайты zeros на диск писать незачем.
inline QString writeSparseFile(const QTemporaryDir &dir, const QString &name, qint64 bytes)
{
    const QString path = dir.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return QString();
    if (!file.resize(bytes))
        return QString();
    file.close();
    return path;
}

// Права «только владелец»: у файла 0600, у каталога 0700. QFileInfo добавляет
// к режиму биты «для нашего пользователя» (ReadUser и такие же) — они не про
// чужих, поэтому в сверке участвуют только Owner/Group/Other.
inline bool ownerOnlyPermissions(const QString &path, bool directory)
{
    const QFileDevice::Permissions perms = QFileInfo(path).permissions();
    const QFileDevice::Permissions nobody = QFileDevice::ReadGroup | QFileDevice::WriteGroup |
                                            QFileDevice::ExeGroup | QFileDevice::ReadOther |
                                            QFileDevice::WriteOther | QFileDevice::ExeOther;
    if ((perms & nobody) != QFileDevice::Permissions())
        return false;
    QFileDevice::Permissions owner = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
    if (directory)
        owner |= QFileDevice::ExeOwner;
    return (perms & owner) == owner;
}

// QClipboard забирает QMimeData во владение — new обязателен.
inline void setClipboardUrls(const QStringList &paths)
{
    auto *mime = new QMimeData;
    QList<QUrl> urls;
    for (const QString &path : paths)
        urls.append(QUrl::fromLocalFile(path));
    mime->setUrls(urls);
    QGuiApplication::clipboard()->setMimeData(mime);
}

inline void setClipboardImage(const QImage &image)
{
    auto *mime = new QMimeData;
    mime->setImageData(QVariant::fromValue(image));
    // Браузерное «копировать картинку» кладёт рядом и текст — именно этот
    // случай ломал обычную вставку текста.
    mime->setText(QStringLiteral("подпись к картинке"));
    QGuiApplication::clipboard()->setMimeData(mime);
}

inline void setClipboardText(const QString &text)
{
    auto *mime = new QMimeData;
    mime->setText(text);
    QGuiApplication::clipboard()->setMimeData(mime);
}

// Кадр с редкими точками: PNG от него маленький, а размеры настоящие.
inline QImage testImage(int width, int height)
{
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(QColor(24, 24, 28));
    for (int y = 0; y < height; y += 16) {
        for (int x = 0; x < width; x += 16)
            image.setPixel(x, y, qRgb(200, 190, 60));
    }
    return image;
}

inline int pastedPngCount(const QString &path)
{
    const QDir folder(QFileInfo(path).absolutePath());
    return int(folder.entryList({QStringLiteral("paste-*.png")}, QDir::Files).size());
}

inline QJsonObject toolArgs(const QString &path)
{
    return QJsonObject{{QStringLiteral("path"), path}};
}

inline QString readFileText(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QString();
    return QString::fromUtf8(file.readAll());
}

// Запуск git в каталоге: нужен там, где проверка требует настоящего
// репозитория (git-статус, чат). Код возврата — единственное, что здесь важно.
inline bool runGit(const QString &dir, const QStringList &arguments)
{
    QProcess git;
    git.setWorkingDirectory(dir);
    git.start(QStringLiteral("git"), arguments);
    if (!git.waitForStarted(1000) || !git.waitForFinished(15000))
        return false;
    return git.exitStatus() == QProcess::NormalExit && git.exitCode() == 0;
}

// Ответ подменённого сервера: тело плюс то, чем handleWebReply решает судьбу
// вызова, — код ответа, Content-Type, Location и ошибка сети. Пока здесь было
// одно тело со статусом 200, любая страница приходила «успехом», и правила
// транспорта (шапка, отказ по коду, ручной редирект, потолок тела, обрыв по
// ошибке) проверить было нечем.
struct FakeReplySpec
{
    // Неявный конструктор от строки: ответы чата в тестах остаются одной
    // строкой, а странице достаточно донабрать поля.
    FakeReplySpec(const QString &body = QStringLiteral("{}")) : body(body) {}

    QString body;
    int status = 200;
    QString contentType;
    // Абсолютный адрес следующего хопа (Location). Относительный не нужен:
    // подмена не знает адреса запроса, а resolve проверяется живьём.
    QString redirect;
    QNetworkReply::NetworkError error = QNetworkReply::NoError;
    // Текст ошибки: то, что в настоящем ответе приходит от сервера/DNS.
    QString errorText = QStringLiteral("подмена транспорта: ошибка сети");
    // Ответ, который не завершается никогда: так проверяется таймаут вызова без
    // двадцати секунд ожидания.
    bool hang = false;
    // Куски SSE: тело приходит по readyRead по кусочку, как у настоящего
    // потока. По умолчанию пусто — ответ приходит целиком (как раньше).
    QStringList chunks;
};

class FakeReply : public QNetworkReply
{
public:
    explicit FakeReply(const FakeReplySpec &spec, QObject *parent = nullptr) : QNetworkReply(parent)
    {
        m_body.setData(spec.body.toUtf8());
        m_body.open(QIODevice::ReadOnly);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, spec.status);
        if (!spec.contentType.isEmpty())
            setHeader(QNetworkRequest::ContentTypeHeader, spec.contentType);
        if (!spec.redirect.isEmpty())
            setAttribute(QNetworkRequest::RedirectionTargetAttribute, QUrl(spec.redirect));
        open(QIODevice::ReadOnly);
        // Ошибку ставим после open() и до finished: open() сбрасывает текст
        // ошибки, а handleWebReply читает error() и errorString() уже в
        // обработчике. Текст — отдельно от кода: QNetworkReply::setError в этой
        // версии Qt запоминает код, а строку нет, и errorString() начинает
        // отдавать «Unknown error».
        if (spec.error != QNetworkReply::NoError) {
            setError(spec.error, spec.errorText);
            setErrorString(spec.errorText);
        }
        m_chunks = spec.chunks;
        m_hang = spec.hang;
        // Поток кусками: каждый кусок — отдельный readyRead, как у настоящего
        // SSE. Иначе стриминг было бы нечем проверить. Зависший поток отдаёт
        // куски и не закрывается: так видно текст до конца ответа.
        if (!m_chunks.isEmpty()) {
            QMetaObject::invokeMethod(this, [this] { emitNextChunk(); }, Qt::QueuedConnection);
            return;
        }
        // Зависший ответ: finished не придёт вовсе — вызов закроет таймаут.
        if (m_hang)
            return;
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
        if (!m_chunks.isEmpty())
            return m_stream.size() - m_pos + QNetworkReply::bytesAvailable();
        return m_body.bytesAvailable() + QNetworkReply::bytesAvailable();
    }

protected:
    qint64 readData(char *data, qint64 maxSize) override
    {
        if (m_chunks.isEmpty())
            return m_body.read(data, maxSize);
        // Отдаём только то, что уже пришло потоком: иначе readAll вернул бы и
        // будущие куски.
        const qint64 left = m_stream.size() - m_pos;
        const qint64 take = qMin(maxSize, left);
        if (take > 0) {
            memcpy(data, m_stream.constData() + m_pos, size_t(take));
            m_pos += take;
        }
        return take;
    }

private:
    // Следующий кусок потока: дописываем байты и шлём readyRead. Кончились
    // куски — закрываем ответ, как настоящий сервер после [DONE].
    void emitNextChunk()
    {
        if (m_chunkIndex >= m_chunks.size()) {
            if (m_hang)
                return; // поток остаётся открытым: finished не придёт
            setFinished(true);
            emit finished();
            return;
        }
        m_stream += m_chunks.at(m_chunkIndex++).toUtf8();
        emit readyRead();
        QMetaObject::invokeMethod(this, [this] { emitNextChunk(); }, Qt::QueuedConnection);
    }

    QBuffer m_body;
    QStringList m_chunks;
    bool m_hang = false;
    QByteArray m_stream;
    qint64 m_pos = 0;
    int m_chunkIndex = 0;
};

class FakeNetwork : public QNetworkAccessManager
{
public:
    // Ответы сервера по очереди: шаг 1, страница, шаг 2, … Кончились — пустой
    // объект (финального шага в тесте нет).
    QVector<FakeReplySpec> replies;
    QVector<QByteArray> requests;
    // Заголовки запросов по порядку: по ним видно, каким именем и с каким
    // префиксом ушёл ключ (свой заголовок авторизации у шлюза).
    QVector<QNetworkRequest> headers;
    // Адреса запросов по порядку: по ним видно, куда именно пошёл web_fetch и
    // какой хоп выбрал редирект (запрос чата при этом нулевой).
    QVector<QUrl> urls;

protected:
    QNetworkReply *createRequest(Operation operation, const QNetworkRequest &request,
                                 QIODevice *outgoingData = nullptr) override
    {
        Q_UNUSED(operation);
        urls.append(request.url());
        requests.append(outgoingData ? outgoingData->readAll() : QByteArray());
        headers.append(request);
        const FakeReplySpec spec = replies.isEmpty() ? FakeReplySpec() : replies.takeFirst();
        return new FakeReply(spec, this);
    }
};

// Живая страница: тело, тип и то, что видно только в заголовках ответа.
// Заглушка про это не расскажет: gzip ставит HTTP-слой Qt, а кодировку
// задаёт сервер, а не <meta> в файле.
struct LivePage
{
    QByteArray body;
    QString contentType;
    QByteArray encoding;  // Content-Encoding ответа
    qint64 declared = -1; // Content-Length: сколько байт шло по проводу
    int status = 0;
    qint64 ms = 0; // сколько занял запрос: бюджет хода считается этой цифрой
    QString error;
};

inline LivePage fetchLive(const QString &address)
{
    LivePage page;
    QNetworkAccessManager network;
    QNetworkRequest request{QUrl(address)};
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("chui_iDE/1.0 (+agent web tools)"));
    request.setRawHeader("Accept", "text/html,application/json;q=0.9,text/plain;q=0.8,*/*;q=0.5");
    QElapsedTimer clock;
    clock.start();
    QNetworkReply *reply = network.get(request);
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(WebTools::kFetchTimeoutMs);
    loop.exec();
    page.ms = clock.elapsed();
    page.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    page.contentType = reply->header(QNetworkRequest::ContentTypeHeader).toString();
    page.encoding = reply->rawHeader("Content-Encoding");
    page.declared = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
    if (reply->error() != QNetworkReply::NoError)
        page.error = reply->errorString();
    page.body = reply->readAll();
    reply->deleteLater();
    return page;
}

// Цена схемы инструментов: она едет в каждом запросе шагового цикла, поэтому
// её размер — предмет замера, а не вкуса (см. TASKS.md). Правила (диапазоны
// чтения, base_sha1, edit_file против write_file) держатся одним блоком в
// system, а в описаниях инструментов остаётся назначение одной строкой.
inline int schemaTokens(const QJsonArray &schema)
{
    return ChatUsage::estimateTokens(
        QString::fromUtf8(QJsonDocument(schema).toJson(QJsonDocument::Compact)));
}

inline QStringList toolNames(const QJsonArray &schema)
{
    QStringList names;
    for (const QJsonValue &value : schema)
        names.append(value.toObject()
                         .value(QStringLiteral("function"))
                         .toObject()
                         .value(QStringLiteral("name"))
                         .toString());
    return names;
}
} // namespace test_support
