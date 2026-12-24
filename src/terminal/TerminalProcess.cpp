#include "TerminalProcess.h"

#include "TerminalLimits.h"

#include <QtCore/QFile>
#include <QtCore/QStandardPaths>
#include <QtCore/QTimer>
#if defined(Q_OS_UNIX)
#include <QtCore/QSocketNotifier>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#elif defined(Q_OS_WIN)
#include <QtCore/QCoreApplication>

#include <algorithm>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {

#if defined(Q_OS_UNIX)
QString systemErrorText(const QString &what)
{
    return QStringLiteral("%1: %2").arg(what, QString::fromLocal8Bit(std::strerror(errno)));
}
#endif

} // namespace

TerminalProcess::TerminalProcess(QObject *parent) : QObject(parent) {}

TerminalProcess::~TerminalProcess()
{
    if (m_running) {
        kill();
#if defined(Q_OS_UNIX)
        if (m_pid > 0) {
            int status = 0;
            // Ребёнок уже убит SIGKILL — ждём коротко, чтобы не оставить зомби.
            ::waitpid(pid_t(m_pid), &status, 0);
        }
#endif
    }
    closeHandles();
}

bool TerminalProcess::supported()
{
#if defined(Q_OS_UNIX)
    return ::access("/dev/ptmx", W_OK) == 0 || ::access("/dev/ptmx", R_OK) == 0;
#elif defined(Q_OS_WIN)
    HMODULE kernel = ::GetModuleHandleW(L"kernel32.dll");
    return kernel && ::GetProcAddress(kernel, "CreatePseudoConsole") != nullptr;
#else
    return false;
#endif
}

// ---------------------------------------------------------------------------
// POSIX: posix_openpt + fork
// ---------------------------------------------------------------------------
#if defined(Q_OS_UNIX)

bool TerminalProcess::start(const QString &program, const QStringList &arguments,
                            const QString &workingDirectory, const QProcessEnvironment &environment,
                            int columns, int rows, QString *error)
{
    if (m_running) {
        if (error)
            *error = tr("терминал уже запущен");
        return false;
    }

    QString executable = program;
    if (executable.isEmpty())
        executable = QStringLiteral("/bin/sh");
    if (!executable.startsWith(QLatin1Char('/'))) {
        const QString resolved = QStandardPaths::findExecutable(executable);
        if (resolved.isEmpty()) {
            if (error)
                *error = tr("не найдена программа «%1»").arg(executable);
            return false;
        }
        executable = resolved;
    }

    m_columns = TerminalLimits::clampColumns(columns);
    m_rows = TerminalLimits::clampRows(rows);

    int master = ::posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0) {
        if (error)
            *error = systemErrorText(tr("posix_openpt"));
        return false;
    }
    if (::grantpt(master) != 0 || ::unlockpt(master) != 0) {
        if (error)
            *error = systemErrorText(tr("grantpt/unlockpt"));
        ::close(master);
        return false;
    }

    char slaveName[256] = {};
#if defined(__GLIBC__) || defined(Q_OS_LINUX)
    if (::ptsname_r(master, slaveName, sizeof slaveName) != 0) {
        if (error)
            *error = systemErrorText(tr("ptsname_r"));
        ::close(master);
        return false;
    }
#else
    const char *slavePath = ::ptsname(master);
    if (!slavePath) {
        if (error)
            *error = systemErrorText(tr("ptsname"));
        ::close(master);
        return false;
    }
    std::snprintf(slaveName, sizeof slaveName, "%s", slavePath);
#endif

    // argv и envp собираются до fork: в ребёнке нельзя выделять память.
    QList<QByteArray> argumentStorage;
    argumentStorage.append(QFile::encodeName(executable));
    for (const QString &argument : arguments)
        argumentStorage.append(argument.toLocal8Bit());
    QVector<char *> argv;
    argv.reserve(argumentStorage.size() + 1);
    for (QByteArray &argument : argumentStorage)
        argv.append(argument.data());
    argv.append(nullptr);

    QList<QByteArray> environmentStorage;
    const QStringList environmentList = environment.toStringList();
    environmentStorage.reserve(environmentList.size());
    for (const QString &entry : environmentList)
        environmentStorage.append(entry.toLocal8Bit());
    QVector<char *> envp;
    envp.reserve(environmentStorage.size() + 1);
    for (QByteArray &entry : environmentStorage)
        envp.append(entry.data());
    envp.append(nullptr);

    const QByteArray cwd = QFile::encodeName(workingDirectory);
    const char *cwdPointer = cwd.isEmpty() ? nullptr : cwd.constData();
    const QByteArray executableBytes = QFile::encodeName(executable);

    const pid_t pid = ::fork();
    if (pid < 0) {
        if (error)
            *error = systemErrorText(tr("fork"));
        ::close(master);
        return false;
    }

    if (pid == 0) {
        // Новая сессия: оболочка не должна получать сигналы нашего терминала
        // и обязана стать лидером собственной группы процессов.
        ::setsid();
        const int slave = ::open(slaveName, O_RDWR);
        if (slave < 0)
            ::_exit(127);
#ifdef TIOCSCTTY
        ::ioctl(slave, TIOCSCTTY, 0);
#endif
        ::dup2(slave, STDIN_FILENO);
        ::dup2(slave, STDOUT_FILENO);
        ::dup2(slave, STDERR_FILENO);
        if (slave > STDERR_FILENO)
            ::close(slave);
        ::close(master);
        if (cwdPointer) {
            // Ребёнок уже не вернётся в Qt: ошибка chdir лишь значит, что
            // оболочка стартует в текущем каталоге.
            const int changed = ::chdir(cwdPointer);
            (void)changed;
        }
        ::execve(executableBytes.constData(), argv.data(), envp.data());
        ::_exit(127);
    }

    m_master = master;
    m_pid = pid;
    m_running = true;
    m_exitCode = -1;

    const int flags = ::fcntl(m_master, F_GETFL, 0);
    if (flags >= 0)
        ::fcntl(m_master, F_SETFL, flags | O_NONBLOCK);

    struct winsize size = {};
    size.ws_col = ushort(m_columns);
    size.ws_row = ushort(m_rows);
    ::ioctl(m_master, TIOCSWINSZ, &size);

    m_reader = new QSocketNotifier(m_master, QSocketNotifier::Read, this);
    connect(m_reader, &QSocketNotifier::activated, this, &TerminalProcess::onReadable);
    m_writer = new QSocketNotifier(m_master, QSocketNotifier::Write, this);
    m_writer->setEnabled(false);
    connect(m_writer, &QSocketNotifier::activated, this, &TerminalProcess::onWritable);

    m_reaper = new QTimer(this);
    m_reaper->setInterval(200);
    connect(m_reaper, &QTimer::timeout, this, &TerminalProcess::checkChild);
    m_reaper->start();

    return true;
}

void TerminalProcess::onReadable()
{
    if (m_master < 0)
        return;
    char buffer[65536];
    for (;;) {
        const ssize_t read = ::read(m_master, buffer, sizeof buffer);
        if (read > 0) {
            emit output(QByteArray(buffer, int(read)));
            continue;
        }
        if (read == 0)
            break; // slave закрыт: вывод кончился, ждём waitpid
        if (errno == EINTR)
            continue;
        break; // EAGAIN или реальная ошибка
    }
}

void TerminalProcess::onWritable()
{
    flushPending();
}

void TerminalProcess::flushPending()
{
    if (m_master < 0)
        return;
    while (!m_pending.isEmpty()) {
        const ssize_t written = ::write(m_master, m_pending.constData(), size_t(m_pending.size()));
        if (written > 0) {
            m_pending.remove(0, int(written));
            continue;
        }
        if (written < 0 && errno == EINTR)
            continue;
        if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (m_writer)
                m_writer->setEnabled(true);
            return;
        }
        // Терминал закрылся — данные уже некуда писать.
        m_pending.clear();
        break;
    }
    if (m_writer)
        m_writer->setEnabled(false);
}

void TerminalProcess::write(const QByteArray &data)
{
    if (!m_running || m_master < 0)
        return;
    m_pending += data;
    flushPending();
}

void TerminalProcess::resize(int columns, int rows)
{
    m_columns = TerminalLimits::clampColumns(columns);
    m_rows = TerminalLimits::clampRows(rows);
    if (m_master < 0)
        return;
    struct winsize size = {};
    size.ws_col = ushort(m_columns);
    size.ws_row = ushort(m_rows);
    if (::ioctl(m_master, TIOCSWINSZ, &size) == 0 && m_pid > 0)
        ::kill(pid_t(m_pid), SIGWINCH);
}

void TerminalProcess::terminate()
{
    if (!m_running || m_pid <= 0)
        return;
    // Оболочка — лидер своей группы: сигнал уходит и потомкам.
    ::kill(pid_t(-m_pid), SIGHUP);
    ::kill(pid_t(m_pid), SIGHUP);
    if (!m_killTimer) {
        m_killTimer = new QTimer(this);
        m_killTimer->setSingleShot(true);
        connect(m_killTimer, &QTimer::timeout, this, [this] {
            if (m_running)
                kill();
        });
    }
    m_killTimer->start(1500);
}

void TerminalProcess::kill()
{
    if (m_pid <= 0)
        return;
    ::kill(pid_t(-m_pid), SIGKILL);
    ::kill(pid_t(m_pid), SIGKILL);
}

void TerminalProcess::checkChild()
{
    if (m_pid <= 0)
        return;
    int status = 0;
    const pid_t result = ::waitpid(pid_t(m_pid), &status, WNOHANG);
    // waitpid с WNOHANG отдаёт пид, 0 («ещё жив») или -1 (ошибка);
    // всё, кроме своего пида, — не завершение.
    if (result != pid_t(m_pid)) {
        if (result < 0 && errno == ECHILD)
            finish(m_exitCode);
        return;
    }
    // Дочитываем хвост вывода: он мог прийти вместе с завершением процесса.
    onReadable();
    int code = 0;
    if (WIFEXITED(status))
        code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status))
        code = 128 + WTERMSIG(status);
    finish(code);
}

void TerminalProcess::closeHandles()
{
    if (m_reaper) {
        m_reaper->stop();
        m_reaper->deleteLater();
        m_reaper = nullptr;
    }
    if (m_killTimer) {
        m_killTimer->stop();
        m_killTimer->deleteLater();
        m_killTimer = nullptr;
    }
    if (m_writer) {
        m_writer->setEnabled(false);
        m_writer->deleteLater();
        m_writer = nullptr;
    }
    if (m_reader) {
        m_reader->setEnabled(false);
        m_reader->deleteLater();
        m_reader = nullptr;
    }
    if (m_master >= 0) {
        ::close(m_master);
        m_master = -1;
    }
    m_pending.clear();
}

void TerminalProcess::finish(int code)
{
    const bool wasRunning = m_running;
    m_running = false;
    m_exitCode = code;
    m_pid = 0;
    closeHandles();
    if (wasRunning)
        emit finished(code);
}

void TerminalProcess::onChannelClosed()
{
    finish(m_exitCode);
}

#elif defined(Q_OS_WIN)

// ---------------------------------------------------------------------------
// Windows: ConPTY
// ---------------------------------------------------------------------------
namespace {

using CreatePseudoConsoleFn = HRESULT(WINAPI *)(COORD, HANDLE, HANDLE, DWORD, HPCON *);
using ResizePseudoConsoleFn = HRESULT(WINAPI *)(HPCON, COORD);
using ClosePseudoConsoleFn = void(WINAPI *)(HPCON);

struct ConPtyApi
{
    CreatePseudoConsoleFn create = nullptr;
    ResizePseudoConsoleFn resize = nullptr;
    ClosePseudoConsoleFn close = nullptr;

    bool valid() const { return create && resize && close; }
};

ConPtyApi conPtyApi()
{
    ConPtyApi api;
    HMODULE kernel = ::GetModuleHandleW(L"kernel32.dll");
    if (!kernel)
        return api;
    api.create =
        reinterpret_cast<CreatePseudoConsoleFn>(::GetProcAddress(kernel, "CreatePseudoConsole"));
    api.resize =
        reinterpret_cast<ResizePseudoConsoleFn>(::GetProcAddress(kernel, "ResizePseudoConsole"));
    api.close =
        reinterpret_cast<ClosePseudoConsoleFn>(::GetProcAddress(kernel, "ClosePseudoConsole"));
    return api;
}

QString winErrorText(const QString &what)
{
    return QStringLiteral("%1: код %2").arg(what).arg(::GetLastError());
}

// Кавычки — по правилам разбора командной строки Windows (CommandLineToArgvW
// и CRT): слэши перед кавычкой удваиваются, кавычка экранируется, хвостовые
// слэши удваиваются, иначе `C:\Program Files\dir\` «съедает» закрывающую
// кавычку и склеивается со следующим аргументом.
QString quoteArgument(const QString &argument)
{
    if (!argument.isEmpty() && !argument.contains(QLatin1Char(' ')) &&
        !argument.contains(QLatin1Char('\t')) && !argument.contains(QLatin1Char('"')))
        return argument;
    QString quoted;
    quoted.reserve(argument.size() + 2);
    quoted += QLatin1Char('"');
    int backslashes = 0;
    for (const QChar ch : argument) {
        if (ch == QLatin1Char('\\')) {
            ++backslashes;
            continue;
        }
        if (ch == QLatin1Char('"')) {
            quoted += QString(backslashes * 2 + 1, QLatin1Char('\\'));
            quoted += ch;
            backslashes = 0;
            continue;
        }
        if (backslashes > 0) {
            quoted += QString(backslashes, QLatin1Char('\\'));
            backslashes = 0;
        }
        quoted += ch;
    }
    quoted += QString(backslashes * 2, QLatin1Char('\\'));
    quoted += QLatin1Char('"');
    return quoted;
}

} // namespace

bool TerminalProcess::start(const QString &program, const QStringList &arguments,
                            const QString &workingDirectory, const QProcessEnvironment &environment,
                            int columns, int rows, QString *error)
{
    if (m_running) {
        if (error)
            *error = tr("терминал уже запущен");
        return false;
    }
    const ConPtyApi api = conPtyApi();
    if (!api.valid()) {
        if (error)
            *error = tr("система не поддерживает ConPTY (нужна Windows 10 1809+)");
        return false;
    }

    m_columns = TerminalLimits::clampColumns(columns);
    m_rows = TerminalLimits::clampRows(rows);

    SECURITY_ATTRIBUTES security = {};
    security.nLength = sizeof security;
    security.bInheritHandle = TRUE;

    HANDLE inputRead = nullptr;
    HANDLE inputWrite = nullptr;
    HANDLE outputRead = nullptr;
    HANDLE outputWrite = nullptr;
    if (!::CreatePipe(&inputRead, &inputWrite, &security, 0) ||
        !::CreatePipe(&outputRead, &outputWrite, &security, 0)) {
        if (error)
            *error = winErrorText(tr("CreatePipe"));
        if (inputRead || inputWrite)
            ::CloseHandle(inputRead ? inputRead : inputWrite);
        return false;
    }

    HPCON console = nullptr;
    const HRESULT created =
        api.create(COORD{SHORT(m_columns), SHORT(m_rows)}, inputRead, outputWrite, 0, &console);
    ::CloseHandle(inputRead);
    ::CloseHandle(outputWrite);
    if (FAILED(created)) {
        if (error)
            *error = tr("CreatePseudoConsole: 0x%1").arg(ulong(created), 8, 16, QLatin1Char('0'));
        ::CloseHandle(inputWrite);
        ::CloseHandle(outputRead);
        return false;
    }

    QString commandLine = quoteArgument(program);
    for (const QString &argument : arguments)
        commandLine += QLatin1Char(' ') + quoteArgument(argument);

    STARTUPINFOEXW startup = {};
    startup.StartupInfo.cb = sizeof startup;
    SIZE_T attributeSize = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeSize);
    startup.lpAttributeList = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(
        ::HeapAlloc(::GetProcessHeap(), 0, attributeSize));
    bool attributesReady =
        startup.lpAttributeList &&
        ::InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &attributeSize);
    if (attributesReady) {
        attributesReady = ::UpdateProcThreadAttribute(startup.lpAttributeList, 0,
                                                      PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, console,
                                                      sizeof console, nullptr, nullptr);
    }

    std::wstring environmentBlock;
    const QStringList environmentList = environment.toStringList();
    for (const QString &entry : environmentList) {
        environmentBlock += entry.toStdWString();
        environmentBlock.push_back(L'\0');
    }
    environmentBlock.push_back(L'\0');

    std::wstring executable = program.toStdWString();
    std::wstring command = commandLine.toStdWString();
    std::wstring cwd = workingDirectory.toStdWString();

    PROCESS_INFORMATION process = {};
    const BOOL started =
        attributesReady
            ? ::CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                               EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                               environmentBlock.data(), cwd.empty() ? nullptr : cwd.c_str(),
                               &startup.StartupInfo, &process)
            : FALSE;
    const DWORD startError = started ? 0 : ::GetLastError();

    if (startup.lpAttributeList) {
        ::DeleteProcThreadAttributeList(startup.lpAttributeList);
        ::HeapFree(::GetProcessHeap(), 0, startup.lpAttributeList);
    }

    if (!started) {
        if (error)
            *error = tr("CreateProcess: код %1").arg(startError);
        api.close(console);
        ::CloseHandle(inputWrite);
        ::CloseHandle(outputRead);
        return false;
    }

    ::CloseHandle(process.hThread);

    m_pseudoConsole = console;
    m_input = inputWrite;
    m_output = outputRead;
    m_process = process.hProcess;
    m_pid = qint64(process.dwProcessId);
    m_running = true;
    m_exitCode = -1;
    m_writeStop.store(false);

    const HANDLE outputHandle = static_cast<HANDLE>(m_output);
    m_readThread = std::thread([this, outputHandle] {
        std::vector<char> buffer(65536);
        for (;;) {
            DWORD read = 0;
            const BOOL ok =
                ::ReadFile(outputHandle, buffer.data(), DWORD(buffer.size()), &read, nullptr);
            if (!ok || read == 0)
                break;
            const QByteArray data(buffer.data(), int(read));
            QMetaObject::invokeMethod(
                this, [this, data] { emit output(data); }, Qt::QueuedConnection);
        }
        QMetaObject::invokeMethod(this, [this] { onChannelClosed(); }, Qt::QueuedConnection);
    });

    const HANDLE inputHandle = static_cast<HANDLE>(m_input);
    m_writeThread = std::thread([this, inputHandle] {
        for (;;) {
            QList<QByteArray> chunk;
            {
                std::unique_lock<std::mutex> lock(m_writeMutex);
                m_writeWake.wait(lock,
                                 [this] { return m_writeStop.load() || !m_writeQueue.isEmpty(); });
                if (m_writeStop.load())
                    return;
                chunk.swap(m_writeQueue);
            }
            for (const QByteArray &data : chunk) {
                DWORD written = 0;
                if (!::WriteFile(inputHandle, data.constData(), DWORD(data.size()), &written,
                                 nullptr))
                    return;
            }
        }
    });

    m_reaper = new QTimer(this);
    m_reaper->setInterval(200);
    connect(m_reaper, &QTimer::timeout, this, [this] {
        if (!m_process)
            return;
        if (::WaitForSingleObject(static_cast<HANDLE>(m_process), 0) != WAIT_OBJECT_0)
            return;
        DWORD code = 0;
        ::GetExitCodeProcess(static_cast<HANDLE>(m_process), &code);
        finish(int(code));
    });
    m_reaper->start();

    return true;
}

void TerminalProcess::onReadable() {}

void TerminalProcess::onWritable() {}

void TerminalProcess::flushPending() {}

void TerminalProcess::write(const QByteArray &data)
{
    if (!m_running || data.isEmpty())
        return;
    {
        std::lock_guard<std::mutex> lock(m_writeMutex);
        m_writeQueue.append(data);
    }
    m_writeWake.notify_one();
}

void TerminalProcess::resize(int columns, int rows)
{
    m_columns = TerminalLimits::clampColumns(columns);
    m_rows = TerminalLimits::clampRows(rows);
    const ConPtyApi api = conPtyApi();
    if (!m_running || !m_pseudoConsole || !api.valid())
        return;
    api.resize(static_cast<HPCON>(m_pseudoConsole), COORD{SHORT(m_columns), SHORT(m_rows)});
}

void TerminalProcess::terminate()
{
    if (!m_running)
        return;
    if (!m_killTimer) {
        m_killTimer = new QTimer(this);
        m_killTimer->setSingleShot(true);
        connect(m_killTimer, &QTimer::timeout, this, [this] {
            if (m_running)
                kill();
        });
    }
    m_killTimer->start(800);
}

void TerminalProcess::kill()
{
    if (!m_process)
        return;
    ::TerminateProcess(static_cast<HANDLE>(m_process), 1);
}

void TerminalProcess::checkChild()
{
}

void TerminalProcess::closeHandles()
{
    if (m_reaper) {
        m_reaper->stop();
        m_reaper->deleteLater();
        m_reaper = nullptr;
    }
    if (m_killTimer) {
        m_killTimer->stop();
        m_killTimer->deleteLater();
        m_killTimer = nullptr;
    }

    m_writeStop.store(true);
    m_writeWake.notify_all();
    if (m_writeThread.joinable())
        m_writeThread.join();

    // Канал вывода закрываем до ожидания потока чтения: ReadFile разблокируется.
    if (m_output) {
        ::CloseHandle(static_cast<HANDLE>(m_output));
        m_output = nullptr;
    }
    if (m_readThread.joinable())
        m_readThread.join();

    if (m_input) {
        ::CloseHandle(static_cast<HANDLE>(m_input));
        m_input = nullptr;
    }
    if (m_pseudoConsole) {
        const ConPtyApi api = conPtyApi();
        if (api.valid())
            api.close(static_cast<HPCON>(m_pseudoConsole));
        m_pseudoConsole = nullptr;
    }
    if (m_process) {
        ::CloseHandle(static_cast<HANDLE>(m_process));
        m_process = nullptr;
    }
}

void TerminalProcess::finish(int code)
{
    const bool wasRunning = m_running;
    m_running = false;
    m_exitCode = code;
    m_pid = 0;
    closeHandles();
    if (wasRunning)
        emit finished(code);
}

void TerminalProcess::onChannelClosed()
{
    // Канал вывода закрылся сам — процесс, скорее всего, тоже уже вышел;
    // точный код заберёт таймер-репер.
}

#endif
