#include "ai/WebSocket.h"

#include <QCryptographicHash>
#include <QRandomGenerator>
#include <QTcpSocket>
#include <utility>

namespace {
// GUID из RFC 6455, §1.3: без него Accept не сойдётся ни с одним сервером.
const QByteArray kHandshakeGuid = QByteArrayLiteral("258EAFA5-E914-47DA-95CA-C5AB0DC85B11");

bool isControl(WebSocketClient::Opcode opcode)
{
    return quint8(opcode) >= 0x8;
}
} // namespace

WebSocketClient::WebSocketClient(QObject *parent) : QObject(parent) {}

WebSocketClient::~WebSocketClient()
{
    // Сокет удаляем молча: в деструкторе сигналы уже никому не нужны, а
    // «соединение закрыто» на выходе приложения — только шум.
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
        m_socket->deleteLater();
    }
}

void WebSocketClient::open(const QUrl &url)
{
    if (m_socket)
        return;
    if (url.scheme() != QLatin1String("ws")) {
        emit failed(QStringLiteral("нужен адрес ws://, получено «%1»").arg(url.toString()));
        return;
    }

    m_url = url;
    m_key = handshakeKey();
    m_upgraded = false;
    m_in.clear();
    m_message.clear();
    m_inMessage = false;

    m_socket = new QTcpSocket(this);
    connect(m_socket, &QTcpSocket::connected, this, &WebSocketClient::onConnected);
    connect(m_socket, &QTcpSocket::readyRead, this, &WebSocketClient::onReadyRead);
    connect(m_socket, &QTcpSocket::disconnected, this, &WebSocketClient::onSocketClosed);
    connect(m_socket, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
        if (!m_socket)
            return;
        emit failed(QStringLiteral("сокет: %1").arg(m_socket->errorString()));
    });
    m_socket->connectToHost(url.host(), quint16(url.port(80)));
}

bool WebSocketClient::isOpen() const
{
    return m_socket && m_upgraded && m_socket->state() == QAbstractSocket::ConnectedState;
}

void WebSocketClient::close()
{
    if (!m_socket)
        return;
    if (isOpen())
        sendRaw(encodeFrame(Opcode::Close, QByteArray(), QRandomGenerator::global()->generate()));
    QTcpSocket *socket = m_socket;
    m_socket = nullptr;
    m_upgraded = false;
    socket->disconnect(this);
    socket->abort();
    socket->deleteLater();
}

// Рукопожатие уходит сразу после соединения, и адрес в нём — тот же, по
// которому соединялись: путь и запрос важны (CDP кладёт в путь
// /devtools/browser/<id>), поэтому он сохранён в open().
void WebSocketClient::onConnected()
{
    if (!m_socket)
        return;
    m_socket->write(handshakeRequest(m_url, m_key));
}

void WebSocketClient::sendText(const QByteArray &text)
{
    if (!isOpen())
        return;
    sendRaw(encodeFrame(Opcode::Text, text, QRandomGenerator::global()->generate()));
}

void WebSocketClient::sendRaw(const QByteArray &bytes)
{
    if (!m_socket)
        return;
    m_socket->write(bytes);
    m_socket->flush();
}

void WebSocketClient::onReadyRead()
{
    if (!m_socket)
        return;
    m_in += m_socket->readAll();

    if (!m_upgraded) {
        const int end = m_in.indexOf("\r\n\r\n");
        if (end < 0) {
            // Ответ на рукопожатие — сотня байт; больше — значит там не то.
            if (m_in.size() > 64 * 1024) {
                emit failed(QStringLiteral("ответ на рукопожатие без конца заголовков"));
                close();
            }
            return;
        }
        const QByteArray response = m_in.left(end + 4);
        const QString refusal = checkHandshake(response, m_key);
        if (!refusal.isEmpty()) {
            emit failed(refusal);
            close();
            return;
        }
        // Хвост после заголовков — уже кадры: 101 и первое сообщение сервер
        // вправе прислать одним пакетом.
        m_in.remove(0, end + 4);
        m_upgraded = true;
        emit opened();
    }

    QVector<Frame> frames;
    QString error;
    if (!decodeFrames(&m_in, &frames, &error)) {
        emit failed(error);
        close();
        return;
    }
    for (const Frame &frame : frames) {
        if (isControl(frame.opcode)) {
            if (frame.opcode == Opcode::Ping) {
                sendRaw(encodeFrame(Opcode::Pong, frame.payload,
                                    QRandomGenerator::global()->generate()));
            } else if (frame.opcode == Opcode::Close) {
                close();
            }
            // Pong — ответ на наш ping; мы их не шлём, ждать нечего.
            continue;
        }
        if (frame.opcode != Opcode::Continuation) {
            if (m_inMessage) {
                // Новое сообщение внутри незакрытого фрагмента — потеря
                // целостности: продолжать разбор бессмысленно.
                emit failed(QStringLiteral("фрагмент не закончен, а началось новое сообщение"));
                close();
                return;
            }
            m_messageOpcode = frame.opcode;
            m_message.clear();
            m_inMessage = true;
        } else if (!m_inMessage) {
            emit failed(QStringLiteral("продолжение без начала сообщения"));
            close();
            return;
        }
        m_message += frame.payload;
        if (m_message.size() > kMaxMessageBytes) {
            emit failed(
                QStringLiteral("сообщение больше %1 МБ").arg(kMaxMessageBytes / (1024 * 1024)));
            close();
            return;
        }
        if (!frame.fin)
            continue;
        // Готовое сообщение отдаём без копии: байты уезжают в сигнал
        // перемещением, а m_message остаётся под следующее.
        QByteArray complete = std::move(m_message);
        m_message = QByteArray();
        m_inMessage = false;
        // Двоичное — своим сигналом: в textMessage его отдавать нельзя,
        // вызывающий читает текст как JSON и молча получил бы мусор.
        if (m_messageOpcode == Opcode::Binary)
            emit binaryMessage(complete);
        else
            emit textMessage(complete);
    }
}

void WebSocketClient::onSocketClosed()
{
    if (!m_socket)
        return; // закрыли сами
    m_upgraded = false;
    emit closed();
}

QByteArray WebSocketClient::handshakeKey()
{
    QByteArray raw(16, '\0');
    for (int i = 0; i < raw.size(); i += 4) {
        const quint32 value = QRandomGenerator::global()->generate();
        for (int byte = 0; byte < 4; ++byte)
            raw[i + byte] = char((value >> (8 * byte)) & 0xFF);
    }
    return raw.toBase64();
}

QByteArray WebSocketClient::acceptFor(const QByteArray &key)
{
    return QCryptographicHash::hash(key + kHandshakeGuid, QCryptographicHash::Sha1).toBase64();
}

QByteArray WebSocketClient::handshakeRequest(const QUrl &url, const QByteArray &key)
{
    QString path = url.path(QUrl::FullyEncoded);
    if (path.isEmpty())
        path = QStringLiteral("/");
    QString query = url.query(QUrl::FullyEncoded);
    if (!query.isEmpty())
        path += QLatin1Char('?') + query;
    const bool defaultPort = url.port(80) == 80;
    const QByteArray host =
        (defaultPort ? url.host() : url.host() + QLatin1Char(':') + QString::number(url.port(80)))
            .toUtf8();

    QByteArray request;
    request += "GET " + path.toUtf8() + " HTTP/1.1\r\n";
    request += "Host: " + host + "\r\n";
    request += "Upgrade: websocket\r\n";
    request += "Connection: Upgrade\r\n";
    request += "Sec-WebSocket-Key: " + key + "\r\n";
    request += "Sec-WebSocket-Version: 13\r\n";
    request += "\r\n";
    return request;
}

QString WebSocketClient::checkHandshake(const QByteArray &response, const QByteArray &key)
{
    const int end = response.indexOf("\r\n\r\n");
    if (end < 0)
        return QStringLiteral("ответ на рукопожатие не закончен заголовками");

    const QList<QByteArray> lines = response.left(end).split('\n');
    if (lines.isEmpty())
        return QStringLiteral("пустой ответ на рукопожатие");
    const QByteArray status = lines.first().trimmed();
    if (!status.contains(" 101")) {
        return QStringLiteral("сервер ответил «%1» вместо «101 Switching Protocols»")
            .arg(QString::fromUtf8(status));
    }

    bool acceptOk = false;
    bool upgradeOk = false;
    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray line = lines.at(i).trimmed();
        const int colon = line.indexOf(':');
        if (colon <= 0)
            continue;
        const QByteArray name = line.left(colon).trimmed().toLower();
        const QByteArray value = line.mid(colon + 1).trimmed();
        if (name == "sec-websocket-accept")
            acceptOk = value == acceptFor(key);
        else if (name == "upgrade")
            upgradeOk = value.toLower().contains("websocket");
    }
    if (!acceptOk)
        return QStringLiteral("ключ рукопожатия не сошёлся: сервер ответил не на наш запрос");
    if (!upgradeOk)
        return QStringLiteral("сервер не подтвердил «Upgrade: websocket»");
    return QString();
}

QByteArray WebSocketClient::encodeFrame(Opcode opcode, const QByteArray &payload, quint32 mask,
                                        bool fin)
{
    QByteArray out;
    out.reserve(payload.size() + 14);
    out.append(char((fin ? 0x80 : 0x00) | quint8(opcode)));

    const quint64 size = quint64(payload.size());
    if (size < 126) {
        out.append(char(0x80 | quint8(size)));
    } else if (size <= 0xFFFF) {
        out.append(char(0x80 | 126));
        out.append(char((size >> 8) & 0xFF));
        out.append(char(size & 0xFF));
    } else {
        out.append(char(0x80 | 127));
        for (int byte = 7; byte >= 0; --byte)
            out.append(char((size >> (8 * byte)) & 0xFF));
    }

    const char maskBytes[4] = {char((mask >> 24) & 0xFF), char((mask >> 16) & 0xFF),
                               char((mask >> 8) & 0xFF), char(mask & 0xFF)};
    out.append(maskBytes, 4);
    // Маскируем одним resize: append на каждый байт — это проверка размера и
    // рост буфера на каждом байте полезной нагрузки.
    const int offset = int(out.size());
    const int length = int(payload.size());
    out.resize(offset + length);
    char *dst = out.data() + offset;
    const char *src = payload.constData();
    for (int i = 0; i < length; ++i)
        dst[i] = char(src[i] ^ maskBytes[i & 3]);
    return out;
}

bool WebSocketClient::decodeFrames(QByteArray *buffer, QVector<Frame> *frames, QString *error)
{
    const auto fail = [error](const QString &text) {
        if (error)
            *error = text;
        return false;
    };

    int at = 0;
    while (buffer->size() - at >= 2) {
        const auto *bytes = reinterpret_cast<const uchar *>(buffer->constData() + at);
        const bool fin = (bytes[0] & 0x80) != 0;
        const quint8 rsv = quint8(bytes[0] & 0x70);
        const auto opcode = Opcode(bytes[0] & 0x0F);
        const bool masked = (bytes[1] & 0x80) != 0;
        quint64 length = bytes[1] & 0x7F;
        int header = 2;

        // RSV — это согласованные расширения (сжатие permessage-deflate и
        // прочее). Мы их не просили, значит кадр с ними разобрать нечем.
        if (rsv != 0)
            return fail(
                QStringLiteral("кадр с зарезервированными битами: расширения не поддержаны"));

        if (length == 126) {
            if (buffer->size() - at < 4)
                break;
            length = (quint64(bytes[2]) << 8) | quint64(bytes[3]);
            header = 4;
        } else if (length == 127) {
            if (buffer->size() - at < 10)
                break;
            length = 0;
            for (int byte = 0; byte < 8; ++byte)
                length = (length << 8) | quint64(bytes[2 + byte]);
            header = 10;
        }
        if (length > quint64(kMaxMessageBytes))
            return fail(QStringLiteral("кадр больше %1 МБ").arg(kMaxMessageBytes / (1024 * 1024)));
        // Управляющий кадр не фрагментируется и не бывает длиннее 125 байт —
        // так его можно разобрать, не дожидаясь остального потока.
        if (isControl(opcode) && (length > 125 || !fin))
            return fail(QStringLiteral("управляющий кадр длиннее 125 байт или фрагментирован"));

        QByteArray mask;
        if (masked) {
            if (buffer->size() - at < header + 4)
                break;
            mask = buffer->mid(at + header, 4);
            header += 4;
        }
        if (quint64(buffer->size() - at - header) < length)
            break; // кадр придёт следующей порцией

        QByteArray payload = buffer->mid(at + header, int(length));
        if (!mask.isEmpty()) {
            // По указателям и без %: это один из горячих циклов приёма
            // (кадр CDP бывает на сотни килобайт).
            char *out = payload.data();
            const char *key = mask.constData();
            const int size = int(payload.size());
            for (int i = 0; i < size; ++i)
                out[i] = char(out[i] ^ key[i & 3]);
        }
        switch (opcode) {
        case Opcode::Text:
        case Opcode::Binary:
        case Opcode::Continuation:
        case Opcode::Close:
        case Opcode::Ping:
        case Opcode::Pong:
            break;
        default:
            return fail(QStringLiteral("неизвестный код кадра 0x%1").arg(quint8(opcode), 0, 16));
        }
        frames->append(Frame{opcode, payload, fin});
        at += header + int(length);
    }
    buffer->remove(0, at);
    return true;
}
