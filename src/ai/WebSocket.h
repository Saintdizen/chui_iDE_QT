#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QVector>

class QTcpSocket;

// Минимальный клиент WebSocket (RFC 6455) поверх QTcpSocket — ровно тот кусок
// протокола, который нужен Chrome DevTools Protocol: ws:// (без TLS),
// текстовые кадры, склейка фрагментов, ping/pong и закрытие. Ни расширений, ни
// сжатия, ни подпротоколов: CDP их не просит, а платить за них пришлось бы
// разбором и состоянием.
//
// Почему свой, а не QWebSocket: dev-пакет Qt WebSockets в системе не стоит —
// есть только рантайм libQt6WebSockets.so.6, без заголовков и без
// Qt6WebSocketsConfig.cmake, то есть линковать нечего. Тянуть обязательный
// модуль Qt ради одного соединения с localhost — плохая сделка, а сам протокол
// здесь укладывается в двести строк.
//
// Проверки протокола (ключ рукопожатия, длина и маска кадра, фрагменты) —
// статические функции: тесты гоняют их без сокета, без браузера и без сети.
class WebSocketClient : public QObject
{
    Q_OBJECT
public:
    enum class Opcode : quint8 {
        Continuation = 0x0,
        Text = 0x1,
        Binary = 0x2,
        Close = 0x8,
        Ping = 0x9,
        Pong = 0xA,
    };

    struct Frame
    {
        Opcode opcode = Opcode::Text;
        QByteArray payload;
        bool fin = true;
    };

    explicit WebSocketClient(QObject *parent = nullptr);
    ~WebSocketClient() override;

    // Открыть ws://host:port/path. wss не поддержан намеренно: CDP слушает
    // localhost в открытом виде, а TLS здесь означал бы свой стек проверки
    // сертификатов ради адреса, который и так наш.
    void open(const QUrl &url);
    bool isOpen() const;
    void sendText(const QByteArray &text);
    void close();

    // Sec-WebSocket-Key — 16 случайных байт в base64; Accept — base64 от
    // sha1(ключ + GUID). GUID — часть протокола, а не настройка.
    static QByteArray handshakeKey();
    static QByteArray acceptFor(const QByteArray &key);
    static QByteArray handshakeRequest(const QUrl &url, const QByteArray &key);
    // Пустая строка — рукопожатие принято; иначе причина отказа текстом.
    static QString checkHandshake(const QByteArray &response, const QByteArray &key);

    // Кадр клиента. Маска обязательна (получив немаскированный кадр, сервер
    // обязан закрыть соединение), поэтому она параметр: тест подаёт свою и
    // видит побайтно предсказуемый кадр.
    static QByteArray encodeFrame(Opcode opcode, const QByteArray &payload, quint32 mask,
                                  bool fin = true);
    // Разбор принятого: buffer укорачивается на разобранное, кадры копятся в out.
    // false — протокол нарушен (причина в error), соединение надо закрывать.
    // Неполный кадр в конце буфера — не ошибка: ждём следующую порцию.
    static bool decodeFrames(QByteArray *buffer, QVector<Frame> *frames, QString *error);

    // Потолок одного сообщения: DOM большой страницы — это мегабайты, но не
    // сотни. Выше — обрыв с ошибкой, а не тихая память под чужой текст.
    static constexpr int kMaxMessageBytes = 16 * 1024 * 1024;

signals:
    void opened();
    void textMessage(const QByteArray &payload);
    // Бинарные сообщения — отдельным сигналом: CDP шлёт только текст, и
    // пихать двоичный мусор в textMessage значило бы отдавать его
    // JSON-парсеру вызывающего. Не подписан — сообщение отброшено.
    void binaryMessage(const QByteArray &payload);
    void failed(const QString &error);
    void closed();

private:
    void onConnected();
    void onReadyRead();
    void onSocketClosed();
    void sendRaw(const QByteArray &bytes);

    QTcpSocket *m_socket = nullptr;
    // Адрес рукопожатия: путь CDP важен (/devtools/browser/<id>), а из сокета
    // его уже не восстановить.
    QUrl m_url;
    QByteArray m_key;
    QByteArray m_in; // всё, что пришло и ещё не разобрано
    bool m_upgraded = false;
    // Склейка фрагментированного сообщения: код первого кадра и накопленное.
    Opcode m_messageOpcode = Opcode::Text;
    QByteArray m_message;
    bool m_inMessage = false;
};
