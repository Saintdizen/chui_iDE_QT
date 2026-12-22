#include "app/StartScreen.h"

#include "app/RecentProjects.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>

namespace {

// Хвост вывода git: окну нужны последние строки хода, а не весь лог.
constexpr int kTailLines = 6;

// Папка по умолчанию для новых проектов и клонов: ~/Projects, если она уже
// есть (обычное место для кода), иначе домашний каталог.
QString defaultParentDir()
{
    const QDir home(QDir::homePath());
    const QString projects = home.absoluteFilePath(QStringLiteral("Projects"));
    return QFileInfo(projects).isDir() ? projects : home.absolutePath();
}

} // namespace

StartScreen::StartScreen(QObject *parent)
    : QObject(parent), m_recent(RecentProjects::load())
{
}

StartScreen::~StartScreen()
{
    // Клон в полёте не должен достучаться до уже умирающего окна.
    if (m_clone) {
        m_clone->disconnect(this);
        m_clone->kill();
        m_clone->waitForFinished(1000);
    }
}

QString StartScreen::defaultFolder() const
{
    return defaultParentDir();
}

QString StartScreen::repoNameFromUrl(const QString &url)
{
    QString text = url.trimmed();
    while (text.endsWith(QLatin1Char('/')) || text.endsWith(QLatin1Char('\\')))
        text.chop(1);
    // Последний разделитель пути: «/» у ссылок и локальных путей, «:» у
    // git@host:user/repo (у https://host/… двоеточие стоит раньше слэшей).
    const int cut = qMax(text.lastIndexOf(QLatin1Char('/')), text.lastIndexOf(QLatin1Char(':')));
    if (cut >= 0)
        text = text.mid(cut + 1);
    if (text.endsWith(QLatin1String(".git"), Qt::CaseInsensitive))
        text.chop(4);
    return text;
}

QString StartScreen::checkRepoUrl(const QString &url)
{
    const QString text = url.trimmed();
    if (text.isEmpty())
        return tr("Укажите адрес репозитория");
    if (text.contains(QRegularExpression(QStringLiteral("\\s"))))
        return tr("В адресе репозитория пробел недопустим");
    const bool hasScheme = text.contains(QLatin1String("://"));
    const bool hasScpForm = QRegularExpression(QStringLiteral("^[^@/\\s]+@[^:/\\s]+:.+")).match(text).hasMatch();
    const bool isLocal = QDir::isAbsolutePath(text) || text.startsWith(QLatin1String("./"))
                        || text.startsWith(QLatin1String("../"));
    if (!hasScheme && !hasScpForm && !isLocal)
        return tr("Адрес не похож на ссылку на репозиторий");
    if (repoNameFromUrl(text).isEmpty())
        return tr("В адресе не видно имени репозитория");
    return {};
}

QString StartScreen::checkFolderName(const QString &name)
{
    const QString text = name.trimmed();
    if (text.isEmpty())
        return tr("Укажите имя папки");
    if (text == QLatin1String(".") || text == QLatin1String(".."))
        return tr("Такое имя папки недопустимо");
    if (text.contains(QLatin1Char('/')) || text.contains(QLatin1Char('\\')))
        return tr("В имени папки не должно быть «/»");
    // Путь в имя не подставляем: «~» и «..» ломали бы QDir::absoluteFilePath
    // иначе, чем ожидает человек.
    if (text.startsWith(QLatin1Char('~')))
        return tr("Имя папки не может начинаться с «~»");
    return {};
}

QString StartScreen::suggestedName(const QString &url) const
{
    return repoNameFromUrl(url);
}

void StartScreen::chooseProject(const QString &path)
{
    const QString text = path.trimmed();
    if (text.isEmpty()) {
        setMessage(tr("Путь проекта пуст"), true);
        return;
    }
    const QFileInfo info(text);
    if (!info.exists() || !info.isDir()) {
        setMessage(tr("Папки нет: %1").arg(text), true);
        return;
    }
    const QString root = info.absoluteFilePath();
    rememberProject(root);
    emit projectChosen(root);
}

void StartScreen::forgetRecent(const QString &path)
{
    QStringList next = m_recent;
    next.removeAll(path);
    if (next == m_recent)
        return;
    QString error;
    if (!RecentProjects::save(next, &error)) {
        setMessage(tr("Не удалось записать историю: %1").arg(error), true);
        return;
    }
    m_recent = next;
    emit recentProjectsChanged();
}

void StartScreen::rememberProject(const QString &root)
{
    // История та же, что у меню «Проект»: правило MRU и потолок — в RecentProjects.
    const QStringList next = RecentProjects::touch(m_recent, root);
    if (next == m_recent)
        return;
    QString error;
    if (!RecentProjects::save(next, &error)) {
        // Проект открыть это не мешает: сбой истории — не отказ открытия.
        setMessage(tr("Не удалось записать историю: %1").arg(error), true);
        return;
    }
    m_recent = next;
    emit recentProjectsChanged();
}

void StartScreen::cloneRepository(const QString &url, const QString &parentDir, const QString &name)
{
    if (m_clone)
        return;
    const QString urlError = checkRepoUrl(url);
    if (!urlError.isEmpty()) {
        setMessage(urlError, true);
        return;
    }
    const QString parent = parentDir.trimmed().isEmpty()
                               ? defaultParentDir()
                               : QDir(parentDir.trimmed()).absolutePath();
    if (!QDir().mkpath(parent)) {
        setMessage(tr("Не удалось создать папку: %1").arg(parent), true);
        return;
    }
    const QString folder = name.trimmed().isEmpty() ? repoNameFromUrl(url) : name.trimmed();
    const QString nameError = checkFolderName(folder);
    if (!nameError.isEmpty()) {
        setMessage(nameError, true);
        return;
    }
    const QString target = QDir(parent).absoluteFilePath(folder);
    if (QFileInfo::exists(target)) {
        setMessage(tr("Папка уже есть: %1").arg(target), true);
        return;
    }
    const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
    if (git.isEmpty()) {
        setMessage(tr("git не найден в PATH — клонировать нечем"), true);
        return;
    }

    m_cloneTarget = target;
    m_cloneCancelled = false;
    m_tail.clear();
    emit cloneTailChanged();

    m_clone = new QProcess(this);
    m_clone->setWorkingDirectory(parent);
    // Прогресс git пишет в stderr: сливаем каналы, чтобы читать одним потоком.
    m_clone->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_clone, &QProcess::readyReadStandardOutput, this,
            [this]() { appendLog(QString::fromLocal8Bit(m_clone->readAllStandardOutput())); });
    connect(m_clone, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this](int exitCode, QProcess::ExitStatus status) { finishClone(exitCode, status); });
    connect(m_clone, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finishClone(-1, QProcess::CrashExit);
    });

    setMessage(tr("Клонирование в %1…").arg(target), false);
    emit cloningChanged();
    // «--» перед адресом: адрес с ведущим «-» иначе приняли бы за ключ git.
    m_clone->start(git, {QStringLiteral("clone"), QStringLiteral("--progress"),
                         QStringLiteral("--"), url.trimmed(), target});
}

void StartScreen::cancelClone()
{
    if (!m_clone)
        return;
    m_cloneCancelled = true;
    m_clone->kill();
}

void StartScreen::finishClone(int exitCode, QProcess::ExitStatus status)
{
    QProcess *proc = m_clone;
    if (!proc)
        return;
    m_clone = nullptr;
    const bool cancelled = m_cloneCancelled;
    m_cloneCancelled = false;
    appendLog(QString::fromLocal8Bit(proc->readAllStandardOutput()));
    proc->deleteLater();
    emit cloningChanged();

    const QString target = m_cloneTarget;
    m_cloneTarget.clear();
    if (cancelled) {
        // Недоклонированную папку git за собой не убирает: убираем сами, иначе
        // следующий запуск споткнётся о «папка уже есть».
        if (!target.isEmpty())
            QDir(target).removeRecursively();
        setMessage(tr("Клонирование отменено"), false);
        return;
    }
    if (status == QProcess::NormalExit && exitCode == 0) {
        setMessage(tr("Репозиторий склонирован"), false);
        chooseProject(target);
        return;
    }
    const QString last = m_tail.isEmpty() ? QString() : m_tail.last();
    setMessage(last.isEmpty() ? tr("git clone завершился с ошибкой (%1)").arg(exitCode)
                              : tr("git clone: %1").arg(last),
               true);
}

void StartScreen::createProject(const QString &parentDir, const QString &name)
{
    const QString nameError = checkFolderName(name);
    if (!nameError.isEmpty()) {
        setMessage(nameError, true);
        return;
    }
    const QString parent = parentDir.trimmed().isEmpty()
                               ? defaultParentDir()
                               : QDir(parentDir.trimmed()).absolutePath();
    if (!QDir().mkpath(parent)) {
        setMessage(tr("Не удалось создать папку: %1").arg(parent), true);
        return;
    }
    const QString target = QDir(parent).absoluteFilePath(name.trimmed());
    const QFileInfo info(target);
    if (info.exists()) {
        if (!info.isDir()) {
            setMessage(tr("На этом месте файл: %1").arg(target), true);
            return;
        }
        const QStringList existing =
            QDir(target).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
        if (!existing.isEmpty()) {
            setMessage(tr("Папка уже есть и не пуста: %1").arg(target), true);
            return;
        }
    } else if (!QDir().mkpath(target)) {
        setMessage(tr("Не удалось создать папку: %1").arg(target), true);
        return;
    }
    setMessage(tr("Проект создан: %1").arg(target), false);
    chooseProject(target);
}

void StartScreen::quit()
{
    emit quitRequested();
}

void StartScreen::setMessage(const QString &text, bool isError)
{
    if (m_message == text && m_messageIsError == isError)
        return;
    m_message = text;
    m_messageIsError = isError;
    emit messageChanged();
}

void StartScreen::appendLog(const QString &chunk)
{
    // git рисует прогресс возвратом каретки: «\r» — тот же перевод строки, а
    // повторы одной строки (обновление процентов на месте) окну не нужны.
    QString text = chunk;
    text.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList lines = text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    bool changed = false;
    for (const QString &raw : lines) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || m_tail.contains(line))
            continue;
        m_tail.append(line);
        changed = true;
    }
    if (!changed)
        return;
    while (m_tail.size() > kTailLines)
        m_tail.removeFirst();
    emit cloneTailChanged();
}
