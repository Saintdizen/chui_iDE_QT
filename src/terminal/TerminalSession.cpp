#include "TerminalSession.h"

#include "TerminalProcess.h"

#include <QtCore/QProcessEnvironment>

#include <utility>

TerminalSession::TerminalSession(QObject *parent)
    : QObject(parent)
{
#if defined(Q_OS_WIN)
    m_shell = QString::fromLocal8Bit(qgetenv("COMSPEC"));
    if (m_shell.isEmpty())
        m_shell = QStringLiteral("cmd.exe");
#else
    m_shell = QString::fromLocal8Bit(qgetenv("SHELL"));
    if (m_shell.isEmpty())
        m_shell = QStringLiteral("/bin/sh");
#endif
}

TerminalSession::~TerminalSession()
{
    if (m_process) {
        m_process->kill();
        m_process->disconnect(this);
        delete m_process;
        m_process = nullptr;
    }
}

bool TerminalSession::supported() const
{
    return TerminalProcess::supported();
}

void TerminalSession::setWorkingDirectory(const QString &path)
{
    if (m_workingDirectory == path)
        return;
    m_workingDirectory = path;
    emit workingDirectoryChanged();
}

void TerminalSession::setShell(const QString &shell)
{
    if (m_shell == shell)
        return;
    m_shell = shell;
    emit shellChanged();
}

void TerminalSession::start()
{
    if (m_running)
        return;

    if (!TerminalProcess::supported()) {
        setStatus(tr("псевдотерминал недоступен в этой системе"));
        return;
    }
    if (m_shell.isEmpty()) {
        setStatus(tr("не задана оболочка: укажите shell"));
        return;
    }

    m_process = new TerminalProcess(this);
    connect(m_process, &TerminalProcess::output, this, &TerminalSession::applyOutput);
    connect(m_process, &TerminalProcess::finished, this, &TerminalSession::onFinished);
    connect(m_process, &TerminalProcess::errorOccurred, this, [this](const QString &message) {
        setStatus(message);
    });

    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("TERM"), QStringLiteral("xterm-256color"));
    environment.insert(QStringLiteral("COLORTERM"), QStringLiteral("truecolor"));
    environment.insert(QStringLiteral("TERM_PROGRAM"), QStringLiteral("chui_iDE"));
    environment.insert(QStringLiteral("COLUMNS"), QString::number(m_screen.columns()));
    environment.insert(QStringLiteral("LINES"), QString::number(m_screen.rows()));

    QStringList arguments;
#if !defined(Q_OS_WIN)
    // Логин-оболочка читает профили пользователя, как обычный терминал в IDE.
    arguments << QStringLiteral("-l");
#endif

    QString error;
    if (!m_process->start(m_shell, arguments, m_workingDirectory, environment, m_screen.columns(),
                          m_screen.rows(), &error)) {
        m_process->disconnect(this);
        m_process->deleteLater();
        m_process = nullptr;
        setStatus(error);
        return;
    }

    m_exitCode = -1;
    emit exitCodeChanged();
    // У новой оболочки строка ввода пустая: хвост прошлой не должен попасть
    // в историю команд как отдельная команда.
    m_tracker.reset();
    setRunning(true);
    setStatus(QString());
    emit titleChanged();
    qInfo("[INFO] TERMINAL start shell=%s pid=%lld %dx%d", qUtf8Printable(m_shell),
          static_cast<long long>(m_process->processId()), m_screen.columns(), m_screen.rows());
}

void TerminalSession::restart()
{
    if (!m_process) {
        start();
        return;
    }
    // Новый fork при живом старом оставил бы на экране два приглашения:
    // запуск продолжится из onFinished(), когда процесс действительно умер.
    m_restartPending = true;
    m_process->kill();
}

void TerminalSession::stop()
{
    if (!m_process)
        return;
    setStatus(tr("останавливаю…"));
    m_process->terminate();
}

void TerminalSession::sendText(const QString &text)
{
    if (text.isEmpty())
        return;
    write(text.toUtf8());
}

void TerminalSession::write(const QByteArray &data)
{
    if (data.isEmpty())
        return;

    // Ввод с клавиатуры возвращает экран из истории к живому низу: иначе
    // набранное уходит оболочке, а видно по-прежнему прошлое, и кажется,
    // что терминал не отвечает.
    if (m_screen.scrollOffset() != 0) {
        m_screen.scrollToBottom();
        emit screenChanged();
    }

    // Команды разбираются до отправки и независимо от процесса: вкладка,
    // процесс которой уже умер, тоже не должна терять набранное. На
    // альтернативном экране (vim, htop, less) клавиши — команды приложения,
    // а не оболочки: такой ввод в историю не идёт.
    if (!m_screen.alternateScreen()) {
        const QStringList commands = m_tracker.feed(data);
        for (const QString &command : std::as_const(commands))
            emit commandSubmitted(command);
    }

    if (!m_process)
        return;
    m_process->write(data);
}

void TerminalSession::resize(int columns, int rows)
{
    if (columns == m_screen.columns() && rows == m_screen.rows())
        return;
    m_screen.resize(columns, rows);
    if (m_process)
        m_process->resize(columns, rows);
    emit sizeChanged();
    emit screenChanged();
}

void TerminalSession::clear()
{
    m_screen.feedText(QStringLiteral("\x1b[2J\x1b[H"));
    m_screen.clearScrollback();
    emit screenChanged();
}

void TerminalSession::scrollBy(int lines)
{
    m_screen.scrollBy(lines);
    emit screenChanged();
}

void TerminalSession::scrollToBottom()
{
    if (m_screen.scrollOffset() == 0)
        return;
    m_screen.scrollToBottom();
    emit screenChanged();
}

void TerminalSession::applyOutput(const QByteArray &data)
{
    m_screen.feed(data);

    // DSR/DA — вопросы приложения к терминалу; ответ уходит обратно в PTY.
    const QByteArray reply = m_screen.takeReply();
    if (!reply.isEmpty() && m_process)
        m_process->write(reply);

    if (m_screen.takeBell())
        emit bell();

    if (m_screen.title() != m_lastTitle) {
        m_lastTitle = m_screen.title();
        emit titleChanged();
    }

    // Переход на альтернативный экран и обратно стирает строку ввода в
    // неизвестное состояние: накопитель начинает с чистого листа.
    if (m_screen.alternateScreen() != m_lastAlternateScreen) {
        m_lastAlternateScreen = m_screen.alternateScreen();
        m_tracker.reset();
    }
    emit screenChanged();
}

void TerminalSession::onFinished(int code)
{
    if (m_process) {
        m_process->disconnect(this);
        m_process->deleteLater();
        m_process = nullptr;
    }
    qInfo("[INFO] TERMINAL exit=%d", code);
    m_exitCode = code;
    emit exitCodeChanged();
    setRunning(false);
    setStatus(code == 0 ? tr("процесс завершён") : tr("процесс завершён, код %1").arg(code));
    emit screenChanged();

    if (m_restartPending) {
        m_restartPending = false;
        // Экран отдаётся новой оболочке как есть: история команд остаётся.
        start();
    }
}

void TerminalSession::setStatus(const QString &text)
{
    if (m_statusText == text)
        return;
    m_statusText = text;
    emit statusTextChanged();
}

void TerminalSession::setRunning(bool running)
{
    if (m_running == running)
        return;
    m_running = running;
    emit runningChanged();
}
