#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QList>
#include <QtCore/QObject>
#include <QtCore/QProcessEnvironment>
#include <QtCore/QString>
#include <QtCore/QStringList>

#if defined(Q_OS_WIN)
// Каналы ConPTY читаются и пишутся в отдельных std::thread.
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#endif

class QSocketNotifier;
class QTimer;

// TerminalProcess — программа (обычно оболочка) внутри псевдотерминала.
//
// POSIX: posix_openpt/grantpt/unlockpt + fork/setsid/TIOCSCTTY. Специально без
// forkpty: тот живёт в libutil на части систем и на macOS объявлен в другом
// заголовке, а posix_openpt есть везде, где есть /dev/ptmx.
//
// Windows: ConPTY (CreatePseudoConsole). Функции берутся из kernel32 через
// GetProcAddress: бинарник собирается и на старых SDK/системах, где ConPTY
// отсутствует, — там запуск вернёт честную ошибку вместо падения.
//
// Объект живёт в UI-потоке. POSIX читает по QSocketNotifier, Windows — в
// отдельном std::thread; наружу всё приходит сигналами.
class TerminalProcess : public QObject
{
    Q_OBJECT

public:
    explicit TerminalProcess(QObject *parent = nullptr);
    ~TerminalProcess() override;

    // Пустая строка в *error — запуск удался.
    bool start(const QString &program, const QStringList &arguments,
               const QString &workingDirectory, const QProcessEnvironment &environment,
               int columns, int rows, QString *error);

    void write(const QByteArray &data);
    void resize(int columns, int rows);
    void terminate();
    void kill();

    bool isRunning() const { return m_running; }
    qint64 processId() const { return m_pid; }
    int exitCode() const { return m_exitCode; }

    static bool supported();

signals:
    void output(const QByteArray &data);
    void finished(int exitCode);
    void errorOccurred(const QString &message);

private:
    void onReadable();
    void onWritable();
    void flushPending();
    void checkChild();
    void closeHandles();
    void finish(int code);
    void onChannelClosed();

#if defined(Q_OS_UNIX)
    int m_master = -1;
    QSocketNotifier *m_reader = nullptr;
    QSocketNotifier *m_writer = nullptr;
    QByteArray m_pending;
    QTimer *m_reaper = nullptr;
    QTimer *m_killTimer = nullptr;
#elif defined(Q_OS_WIN)
    void *m_pseudoConsole = nullptr;
    void *m_input = nullptr;
    void *m_output = nullptr;
    void *m_process = nullptr;
    QTimer *m_reaper = nullptr;
    QTimer *m_killTimer = nullptr;
    QList<QByteArray> m_writeQueue;
    std::mutex m_writeMutex;
    std::condition_variable m_writeWake;
    std::thread m_writeThread;
    std::atomic<bool> m_writeStop{false};
    std::thread m_readThread;
#endif

    bool m_running = false;
    qint64 m_pid = 0;
    int m_exitCode = -1;
    int m_columns = 80;
    int m_rows = 24;
};
