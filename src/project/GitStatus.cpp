#include "project/GitStatus.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QProcess>
#include <QStringList>

namespace {

// Код для одной записи porcelain. В индексе и в рабочем дереве состояние
// своё: «M » — правка подготовлена (staged), « M» — правка на диске.
// Для одного значка в дереве различать их незачем, но приоритет нужен:
// конфликт важнее всего, добавленное важнее правки.
QString fileCode(char index, char worktree)
{
    // Не слитое (конфликт разрешается вручную): git пишет UU/AA/DD/AU/UA/DU…
    // и отдельно «?? » для неотслеживаемого файла.
    if (index == '?' && worktree == '?')
        return QStringLiteral("?");
    if (index == '!' || worktree == '!')
        return QStringLiteral("!");
    if (index == 'U' || worktree == 'U' || (index == 'A' && worktree == 'A')
        || (index == 'D' && worktree == 'D'))
        return QStringLiteral("U");
    // Переименование и копирование видны только в индексе.
    if (index == 'R' || worktree == 'R')
        return QStringLiteral("R");
    if (index == 'A' || worktree == 'A')
        return QStringLiteral("A");
    if (index == 'D' || worktree == 'D')
        return QStringLiteral("D");
    if (index == 'M' || worktree == 'M')
        return QStringLiteral("M");
    if (index == 'C' || worktree == 'C')
        return QStringLiteral("A"); // копия для дерева — новый файл
    return QString();
}

// Родительские каталоги изменённого файла: без них в свёрнутом дереве не
// видно, в какой папке что-то поменялось.
void markParents(QHash<QString, QString> &statuses, const QString &root, const QString &path)
{
    if (root.isEmpty())
        return;
    int at = path.lastIndexOf(QLatin1Char('/'));
    while (at > root.size()) {
        const QString dir = path.left(at);
        if (statuses.contains(dir))
            break; // выше уже отмечено — дальше подниматься незачем
        statuses.insert(dir, QStringLiteral("*"));
        at = dir.lastIndexOf(QLatin1Char('/'));
    }
}

} // namespace

namespace GitStatus {

QHash<QString, QString> parse(const QByteArray &porcelainZ, const QString &root)
{
    QHash<QString, QString> result;
    if (porcelainZ.isEmpty())
        return result;

    QString base = root;
    while (base.endsWith(QLatin1Char('/')))
        base.chop(1);

    // Записи разделены NUL. У переименования/копии СЛЕДУЮЩИЙ элемент — старый
    // путь: он не файл, и разобрать его как запись значило бы нарисовать в
    // дереве фантом.
    const QList<QByteArray> entries = porcelainZ.split('\0');
    for (int i = 0; i < entries.size(); ++i) {
        const QByteArray entry = entries.at(i);
        // «XY путь»: два байта состояния, пробел, путь (UTF-8).
        if (entry.size() < 4 || entry.at(2) != ' ')
            continue;

        const char index = entry.at(0);
        const char worktree = entry.at(1);
        if (index == 'R' || index == 'C' || worktree == 'R' || worktree == 'C')
            ++i;

        const QString code = fileCode(index, worktree);
        if (code.isEmpty())
            continue; // «  » не бывает, но пустой код рисовать нечем

        const QString relative = QString::fromUtf8(entry.mid(3));
        if (relative.isEmpty())
            continue;
        const QString path = base.isEmpty() ? relative
                                            : base + QLatin1Char('/') + relative;
        result.insert(path, code);
        markParents(result, base, path);
    }
    return result;
}

QHash<QString, QString> read(const QString &root)
{
    if (root.isEmpty())
        return {};

    QProcess git;
    git.setWorkingDirectory(root);
    // Открытый репозиторий — данные, а не код: .git/config приезжает вместе с
    // архивом, и core.fsmonitor/core.pager из него — это команда, которую git
    // запустит в этом каталоге. Свои значения передаём явно: -c сильнее файла.
    // --porcelain=v1 -z: машинный формат, пути не экранируются (пробелы,
    // кириллица и кавычки доезжают как есть). --untracked-files=all: без него
    // git сворачивает неотслеживаемый каталог в одну строку «dir/», и в дереве
    // не подсветился бы ни один файл внутри.
    git.start(QStringLiteral("git"),
              {QStringLiteral("-c"), QStringLiteral("core.fsmonitor=false"), QStringLiteral("-c"),
               QStringLiteral("core.pager=cat"), QStringLiteral("status"),
               QStringLiteral("--porcelain=v1"), QStringLiteral("-z"),
               QStringLiteral("--untracked-files=all")});
    if (!git.waitForStarted(1000))
        return {};
    if (!git.waitForFinished(8000)) {
        git.kill();
        git.waitForFinished(500);
        return {};
    }
    // 128 — не репозиторий (и любой другой отказ git): молчание, а не «всё
    // изменено»; разбираться в stderr — дело человека, а не дерева.
    if (git.exitStatus() != QProcess::NormalExit || git.exitCode() != 0)
        return {};
    return parse(git.readAllStandardOutput(), root);
}

QString summary(const QHash<QString, QString> &statuses)
{
    int modified = 0;
    int added = 0;
    int deleted = 0;
    int renamed = 0;
    int untracked = 0;
    int conflicts = 0;

    for (auto it = statuses.constBegin(); it != statuses.constEnd(); ++it) {
        const QString &code = it.value();
        if (code == QLatin1String("*"))
            continue; // каталог: повторяет состояние своих файлов
        if (code == QLatin1String("M"))
            ++modified;
        else if (code == QLatin1String("A"))
            ++added;
        else if (code == QLatin1String("D"))
            ++deleted;
        else if (code == QLatin1String("R"))
            ++renamed;
        else if (code == QLatin1String("?"))
            ++untracked;
        else if (code == QLatin1String("U"))
            ++conflicts;
    }

    QStringList parts;
    if (conflicts > 0)
        parts.append(QStringLiteral("конфликт %1").arg(conflicts));
    if (modified > 0)
        parts.append(QStringLiteral("изменено %1").arg(modified));
    if (added > 0)
        parts.append(QStringLiteral("новых %1").arg(added));
    if (deleted > 0)
        parts.append(QStringLiteral("удалено %1").arg(deleted));
    if (renamed > 0)
        parts.append(QStringLiteral("переименовано %1").arg(renamed));
    if (untracked > 0)
        parts.append(QStringLiteral("не отслеживается %1").arg(untracked));
    return parts.join(QStringLiteral(" · "));
}

QString gitDir(const QString &root)
{
    if (root.isEmpty())
        return {};
    const QString dotGit = QDir(root).filePath(QStringLiteral(".git"));
    const QFileInfo info(dotGit);
    if (info.isDir())
        return QDir::cleanPath(dotGit);
    if (!info.isFile())
        return {}; // нет .git — не репозиторий (искать родителя не наше дело)

    // `.git` — файл у worktree и подмодуля: «gitdir: <путь>», путь обычно
    // относительный (от корня проекта), но бывает и абсолютным.
    QFile file(dotGit);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QByteArray prefix = QByteArrayLiteral("gitdir:");
    const QByteArray line = file.readLine(4096).trimmed();
    if (!line.startsWith(prefix))
        return {};
    QString target = QString::fromUtf8(line.mid(prefix.size())).trimmed();
    if (target.isEmpty())
        return {};
    if (QDir::isRelativePath(target))
        target = QDir(root).filePath(target);
    return QDir::cleanPath(target);
}

namespace {

// Общий каталог worktree: index и HEAD у него свои, а refs лежат в основном
// репозитории, и файл `commondir` говорит где.
QString commonDirOf(const QString &gitDirPath)
{
    QFile file(QDir(gitDirPath).filePath(QStringLiteral("commondir")));
    if (!file.open(QIODevice::ReadOnly))
        return gitDirPath;
    const QString line = QString::fromUtf8(file.readLine(4096)).trimmed();
    if (line.isEmpty())
        return gitDirPath;
    const QString path = QDir::isRelativePath(line) ? QDir(gitDirPath).filePath(line) : line;
    return QDir::cleanPath(path);
}

// Всё, что git переписывает, меняя состояние рабочего дерева: сам каталог
// (появление и переименование index), HEAD (переключение ветки), packed-refs
// (fetch и pack-refs) и ссылки ветвей/тегов. Всё остальное в .git (логи,
// objects) на `git status` не влияет — следить за ним значило бы будить git
// на каждую мелочь.
QStringList statePaths(const QString &root)
{
    const QString git = GitStatus::gitDir(root);
    if (git.isEmpty()) {
        // Не репозиторий: следим за корнем проекта, чтобы заметить `git init`
        // в открытой папке. Пока репозитория нет, других поводов нет.
        return QFileInfo(root).isDir() ? QStringList{root} : QStringList();
    }

    QStringList paths;
    const auto add = [&paths](const QString &path) {
        if (!paths.contains(path) && QFileInfo::exists(path))
            paths.append(path);
    };
    for (const QString &dir : {git, commonDirOf(git)}) {
        add(dir);
        add(dir + QStringLiteral("/HEAD"));
        add(dir + QStringLiteral("/index"));
        add(dir + QStringLiteral("/packed-refs"));
        add(dir + QStringLiteral("/refs"));
        add(dir + QStringLiteral("/refs/heads"));
        add(dir + QStringLiteral("/refs/tags"));
        add(dir + QStringLiteral("/refs/remotes"));
    }
    return paths;
}

} // namespace

Watcher::Watcher(QObject *parent)
    : QObject(parent)
    , m_watcher(new QFileSystemWatcher(this))
{
    connect(m_watcher, &QFileSystemWatcher::fileChanged, this, &Watcher::onChanged);
    connect(m_watcher, &QFileSystemWatcher::directoryChanged, this, &Watcher::onChanged);
}

QStringList Watcher::watchedPaths() const
{
    return m_watcher->files() + m_watcher->directories();
}

void Watcher::setRoot(const QString &root)
{
    m_root = root.isEmpty() ? QString() : QDir::cleanPath(root);
    // Сверяемся с диском и при том же корне: в открытом проекте могли сделать
    // `git init` или удалить .git, и набор наблюдений устарел.
    rewatch();
}

void Watcher::rewatch()
{
    const QStringList wanted = statePaths(m_root);
    const QStringList current = watchedPaths();

    QStringList stale;
    for (const QString &path : current) {
        if (!wanted.contains(path))
            stale.append(path);
    }
    QStringList missing;
    for (const QString &path : wanted) {
        if (!current.contains(path))
            missing.append(path);
    }
    if (stale.isEmpty() && missing.isEmpty())
        return;

    m_updating = true;
    if (!stale.isEmpty())
        m_watcher->removePaths(stale);
    if (!missing.isEmpty())
        m_watcher->addPaths(missing);
    m_updating = false;
}

void Watcher::onChanged()
{
    if (m_updating)
        return;
    // QFileSystemWatcher снимает наблюдение с файла, который переименовали, а
    // git пишет index именно так (временный файл + rename). Без переустановки
    // наблюдений следующая правка прошла бы мимо. Делается до сигнала: к
    // моменту чтения состояние на диске уже новое.
    rewatch();
    emit changed();
}

} // namespace GitStatus
