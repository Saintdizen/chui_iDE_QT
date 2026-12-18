#pragma once

// BrowserSession — браузер агента: отдельный процесс Chrome в режиме без окна
// и разговор с ним по Chrome DevTools Protocol.
//
// Почему отдельный процесс, а не WebEngine в IDE: чужая страница — это чужой
// скрипт, и его падение (бесконечный цикл, сотни мегабайт DOM) не должно
// ронять редактор. Свой процесс можно придушить или убить, не теряя ни
// открытых файлов, ни хода агента.
//
// Соединение — WebSocket поверх QTcpSocket (см. ai/WebSocket.h: dev-пакет Qt
// WebSockets в системе не стоит). Команды идут в плоскую сессию вкладки
// (Target.attachToTarget с flatten): одна вкладка, один сокет.
//
// Состояние браузера живёт между вызовами одного хода (open → snapshot → click
// → snapshot): страница, куки и прокрутка те же, что видел предыдущий вызов.
// После хода браузер гаснет сам (kIdleShutdownMs), а «стоп» гасит его сразу.
#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <functional>

class QProcess;
class QTemporaryDir;
class QTimer;
class WebSocketClient;

class BrowserSession : public QObject
{
    Q_OBJECT
public:
    explicit BrowserSession(QObject *parent = nullptr);
    ~BrowserSession() override;

    // Через сколько тишины браузер закрывается сам. Держать его дольше — это
    // сотни мегабайт в памяти после хода, который давно закончился.
    static constexpr int kIdleShutdownMs = 60000;

    bool busy() const { return !m_action.isEmpty(); }
    bool running() const { return m_process != nullptr; }

    // Выполнить действие инструмента (open|snapshot|click|type|read|close).
    // Ровно один вызов за раз: очередь держит ChatController.
    void run(const QString &action, const QJsonObject &arguments);
    // «Стоп»: бросить вызов и погасить браузер — отменённый ход не должен
    // оставлять живой процесс в фоне.
    void abort();
    void shutdown();

signals:
    // Результат действия: текст для модели и карточки плюс признак успеха.
    // Один сигнал на вызов — ровно как у остальных асинхронных инструментов.
    void finished(const QString &output, bool ok);
    // Что происходит, пока вызов идёт (запуск браузера, переход): строка
    // статуса, чтобы «ничего не происходит» не длилось секунды молча.
    void phase(const QString &text);

private:
    using Reply = std::function<void(const QJsonObject &result, const QString &error)>;
    using ValueReply = std::function<void(const QJsonObject &value, const QString &error)>;
    // Готовность отвечает только причиной отказа: тела нет, есть «можно»
    // или «нельзя, потому что…».
    using ReadyReply = std::function<void(const QString &error)>;

    void ensureReady(ReadyReply done);
    void takeReady(const QString &error);
    void startProcess();
    void readProcessLog();
    void openSocket(const QUrl &url);
    void onSocketOpened();
    void onSocketText(const QByteArray &payload);
    void onLoad();

    void send(const QString &method, const QJsonObject &params, Reply done, bool pageLevel = true);
    void evaluate(const QString &expression, ValueReply done);

    void startAction();
    void stepOpen();
    void stepSnapshot();
    void stepClick();
    void stepType();
    void stepRead();
    void press(double x, double y, std::function<void(const QString &)> done);

    void finish(const QString &output, bool ok);
    void fail(const QString &error);
    void killProcess();

    QProcess *m_process = nullptr;
    WebSocketClient *m_socket = nullptr;
    QTimer *m_startTimer = nullptr;
    QTimer *m_callTimer = nullptr;
    QTimer *m_navTimer = nullptr;
    QTimer *m_idleTimer = nullptr;

    QString m_profileDir;
    // Свой временный профиль (mkdtemp, 0700). nullptr, если каталог задал
    // человек через CHUI_BROWSER_PROFILE: его каталог нам не принадлежит.
    QTemporaryDir *m_tempProfile = nullptr;
    QString m_sessionId;
    QString m_targetId;
    QString m_action;
    QJsonObject m_arguments;
    QByteArray m_log; // недособранная строка stderr Chrome
    QStringList m_tail; // последние строки stderr — для сообщения об отказе

    qint64 m_nextId = 0;
    qint64 m_pendingId = 0;
    QString m_pendingMethod;
    Reply m_pendingReply;
    ReadyReply m_readyReply;
    quint64 m_seq = 0;
    bool m_navDone = false;
    QString m_clickLabel;
    QElapsedTimer m_clock;
    qint64 m_processPid = 0;
};
