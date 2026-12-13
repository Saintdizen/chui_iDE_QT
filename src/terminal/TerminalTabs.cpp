#include "TerminalTabs.h"

#include "TerminalSession.h"

#include <QtCore/QDir>
#include <QtCore/QtGlobal>

#include <utility>

namespace {
// Короткое имя оболочки для вкладки: «bash» читается лучше, чем «Терминал 2».
QString shellName(const TerminalSession *session)
{
    const QString shell = session ? session->shell() : QString();
    const int slash = shell.lastIndexOf(QLatin1Char('/'));
    return slash >= 0 ? shell.mid(slash + 1) : shell;
}
} // namespace

TerminalTabs::TerminalTabs(QObject *parent) : QObject(parent)
{
    // История читается один раз на панель: файл небольшой, а промах чтения
    // не должен мешать терминалу работать — он просто начнёт с пустой.
    QString error;
    if (!m_history.load(&error))
        qInfo("[INFO] TERMINAL history unreadable: %s", qUtf8Printable(error));
}

TerminalSession *TerminalTabs::createSession(const QString &directory)
{
    auto *session = new TerminalSession(this);
    session->setWorkingDirectory(directory.isEmpty() ? m_workingDirectory : directory);
    connect(session, &TerminalSession::titleChanged, this, &TerminalTabs::titlesChanged);
    // Запись идёт в историю того каталога, где сессия на самом деле работает:
    // после смены проекта старая вкладка остаётся в старом каталоге.
    connect(session, &TerminalSession::commandSubmitted, this,
            [this, session](const QString &command) {
                appendCommand(session->workingDirectory(), command);
            });
    return session;
}

TerminalSession *TerminalTabs::current() const
{
    if (m_currentIndex < 0 || m_currentIndex >= m_sessions.size())
        return nullptr;
    return m_sessions.at(m_currentIndex);
}

TerminalSession *TerminalTabs::sessionAt(int index) const
{
    if (index < 0 || index >= m_sessions.size())
        return nullptr;
    return m_sessions.at(index);
}

QString TerminalTabs::titleAt(int index) const
{
    TerminalSession *session = sessionAt(index);
    if (!session)
        return QString();
    const QString title = session->title().trimmed();
    if (!title.isEmpty())
        return title;
    const QString shell = shellName(session);
    // Номер вкладки — по месту в панели: после закрытия соседней он сдвинется,
    // зато две вкладки никогда не называются одинаково.
    return shell.isEmpty() ? tr("Терминал %1").arg(index + 1)
                           : tr("%1 %2").arg(shell).arg(index + 1);
}

QStringList TerminalTabs::titles() const
{
    QStringList result;
    result.reserve(m_sessions.size());
    for (int i = 0; i < m_sessions.size(); ++i)
        result.append(titleAt(i));
    return result;
}

void TerminalTabs::setCurrentIndex(int index)
{
    if (m_sessions.isEmpty()) {
        if (m_currentIndex == -1)
            return;
        m_currentIndex = -1;
        emit currentIndexChanged();
        emit currentChanged();
        return;
    }

    index = qBound(0, index, int(m_sessions.size()) - 1);
    if (index == m_currentIndex)
        return;
    m_currentIndex = index;
    emit currentIndexChanged();
    emit currentChanged();
}

void TerminalTabs::setWorkingDirectory(const QString &path)
{
    if (m_workingDirectory == path)
        return;
    m_workingDirectory = path;
    // Каталог уже запущенных сессий не меняем: их оболочка свой рабочий
    // каталог не переезжает. Он нужен новым вкладкам и перезапуску.
    for (TerminalSession *session : std::as_const(m_sessions)) {
        if (!session->running())
            session->setWorkingDirectory(path);
    }
    emit workingDirectoryChanged();
    // Сменился проект — сменился и список истории команд.
    emit historyChanged();
}

int TerminalTabs::addTab()
{
    return appendSession(createSession());
}

int TerminalTabs::addTabIn(const QString &directory)
{
    // Каталог проверяется один раз и здесь, а не в сессии: относительный путь
    // иначе считался бы от процесса, а не от проекта.
    if (directory.isEmpty() || !QDir(directory).exists())
        return addTab();
    return appendSession(createSession(QDir(directory).absolutePath()));
}

int TerminalTabs::appendSession(TerminalSession *session)
{
    m_sessions.append(session);
    emit countChanged();
    emit titlesChanged();
    setCurrentIndex(int(m_sessions.size()) - 1);
    qInfo("[INFO] TERMINAL tab add count=%d dir=\"%s\"", count(),
          qUtf8Printable(session->workingDirectory()));
    return m_sessions.size() - 1;
}

void TerminalTabs::closeTab(int index)
{
    if (index < 0 || index >= m_sessions.size())
        return;

    TerminalSession *session = m_sessions.takeAt(index);
    // Процесс добивается деструктором сессии, но stop() даёт ему шанс выйти
    // по SIGTERM; сигналы отключаем — вкладки уже нет, перерисовывать нечего.
    session->stop();
    session->disconnect(this);
    session->deleteLater();

    emit countChanged();
    emit titlesChanged();

    if (m_sessions.isEmpty()) {
        m_currentIndex = -1;
        emit currentIndexChanged();
        emit currentChanged();
    } else if (m_currentIndex >= m_sessions.size()) {
        setCurrentIndex(int(m_sessions.size()) - 1);
    } else if (m_currentIndex > index) {
        --m_currentIndex;
        emit currentIndexChanged();
    }
    qInfo("[INFO] TERMINAL tab close count=%d", count());
}

void TerminalTabs::rememberCommand(const QString &command)
{
    appendCommand(m_workingDirectory, command);
}

void TerminalTabs::appendCommand(const QString &scope, const QString &command)
{
    if (!m_history.add(scope, command))
        return;
    // Показывается история текущего каталога: чужая запись её не меняет.
    if (TerminalHistory::scopeKey(scope) == TerminalHistory::scopeKey(m_workingDirectory))
        emit historyChanged();
    saveHistory();
}

void TerminalTabs::forgetCommand(const QString &command)
{
    if (!m_history.remove(m_workingDirectory, command))
        return;
    emit historyChanged();
    saveHistory();
}

void TerminalTabs::clearHistory()
{
    if (m_history.commands(m_workingDirectory).isEmpty())
        return;
    m_history.clear(m_workingDirectory);
    emit historyChanged();
    saveHistory();
}

void TerminalTabs::saveHistory()
{
    QString error;
    if (m_history.save(&error))
        return;
    qInfo("[INFO] TERMINAL history write failed: %s", qUtf8Printable(error));
}
