#include "project/FileTreeModel.h"

#include "ai/ProjectIndex.h"
#include "project/GitStatus.h"
// Границы проекта — те же канонические, что у инструментов агента и замены:
// дерево не должно показывать как «в проекте» то, что ссылка вынесла наружу.
#include "project/ProjectPath.h"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QThread>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>
#include <QFile>
#include <QDesktopServices>
#include <QSet>
#include <QUrl>
#include <QLocale>

namespace {
// Сколько записей максимум просматривает рекурсивный поиск при фильтрации.
// Без ограничения фильтр на большом дереве читает сотни тысяч файлов на каждое
// нажатие клавиши — интерфейс замирает.
constexpr int kFilterVisitBudget = 2000;
constexpr int kFilterMaxDepth = 8;
// Пауза перед пересчётом статуса по событию от .git: checkout трогает index,
// HEAD и ссылку ветки по очереди, а таймер с одним выстрелом гасит серию
// в один `git status`. git пишет index одним переименованием, так что дольше
// этой паузы ждать нечего.
constexpr int kGitWatchDelay = 150;
} // namespace

FileTreeModel::FileTreeModel(QObject *parent)
    : QSortFilterProxyModel(parent), m_fs(new QFileSystemModel(this))
{
    m_fs->setFilter(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
    m_fs->setReadOnly(true);

    setSourceModel(m_fs);
    setSortCaseSensitivity(Qt::CaseInsensitive);
    setSortLocaleAware(true);
    // Сортировка включается явно: QFileSystemModel отдаёт строки по мере
    // фоновой загрузки, и без sort() порядок плавал. lessThan()
    // ниже держит папки сверху на каждом уровне.
    sort(0, Qt::AscendingOrder);
    setDynamicSortFilter(true);

    // QFileSystemModel грузит папки в фоне: корневой индекс становится годным
    // только после directoryLoaded, иначе TreeView.rootIndex пуст и дерево
    // не рисуется.
    connect(m_fs, &QFileSystemModel::directoryLoaded, this, &FileTreeModel::onDirectoryLoaded);
}

void FileTreeModel::onDirectoryLoaded(const QString &dir)
{
    // Сравниваем нормализованные абсолютные пути: QDir("~") != QDir("/home/x")
    // и симлинк не равен своей цели, а именно на этом сравнении раньше
    // терялся projectIndex — и проводник оставался пустым.
    if (m_rootPath.isEmpty() ||
        QFileInfo(dir).canonicalFilePath() != QFileInfo(m_rootPath).canonicalFilePath())
        return;

    // srcRoot уже совпадает с m_rootPath — проверка выше это гарантирует.
    // projectIndex() пересчитывает индекс на месте, поэтому протухнуть нечему.
    emit projectIndexChanged();
}

QModelIndex FileTreeModel::projectIndex() const
{
    // Индекс НЕ хранится: invalidateFilter() и перестройка прокси убивают
    // старые индексы, а TreeView.rootIndex на них ссылается — отсюда SEGV
    // в QSortFilterProxyModel::parent() после нескольких раскрытий.
    if (m_rootPath.isEmpty())
        return {};
    const QModelIndex src = m_fs->index(m_rootPath);
    return src.isValid() ? mapFromSource(src) : QModelIndex();
}

void FileTreeModel::setRootPath(const QString &path)
{
    if (m_rootPath == path)
        return;
    m_rootPath = path;
    // Пометки прошлого проекта к новому корню отношения не имеют: до ответа
    // git в дереве не должно быть чужих букв.
    m_gitStatus.clear();
    m_gitSummary.clear();
    ++m_gitRevision;
    emit gitStatusChanged();

    // setRootPath асинхронный: строки придут после directoryLoaded.
    m_fs->setRootPath(path);

    beginFilterChange();
    endFilterChange(QSortFilterProxyModel::Direction::Rows);
    emit rootPathChanged();
    emit projectIndexChanged();
    scheduleGitRefresh(0);

    // Внешние правки репозитория (git add/checkout/commit из терминала) не
    // проходят через модель — о них сообщает наблюдение за .git.
    if (!m_gitWatcher) {
        m_gitWatcher = new GitStatus::Watcher(this);
        connect(m_gitWatcher, &GitStatus::Watcher::changed, this,
                [this] { scheduleGitRefresh(kGitWatchDelay); });
    }
    m_gitWatcher->setRoot(path);
}

void FileTreeModel::scheduleGitRefresh(int delayMs)
{
    if (!m_gitDelay) {
        m_gitDelay = new QTimer(this);
        m_gitDelay->setSingleShot(true);
        connect(m_gitDelay, &QTimer::timeout, this, &FileTreeModel::refreshGitStatus);
    }
    m_gitDelay->start(delayMs);
}

void FileTreeModel::refreshGitStatus()
{
    if (m_rootPath.isEmpty())
        return;
    // Состав наблюдений сверяется с диском и здесь: пока модель жила без
    // репозитория, смотреть надо было за корнем, а теперь, возможно, за .git.
    if (m_gitWatcher)
        m_gitWatcher->setRoot(m_rootPath);
    // git уже думает: второй процесс не запускаем, но после ответа нужен
    // ещё один проход — иначе правка, сделанная во время счёта, потерялась бы.
    if (m_gitBusy) {
        m_gitPending = true;
        return;
    }

    m_gitBusy = true;
    const QString root = m_rootPath;
    auto *watcher = new QFutureWatcher<QHash<QString, QString>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, root] {
        const QHash<QString, QString> statuses = watcher->result();
        watcher->deleteLater();
        m_gitBusy = false;
        // Пока git считал, проект могли сменить: чужой ответ не применяем.
        if (root == m_rootPath) {
            // Ответ git меняет только буквы у строк, поэтому видам хватает
            // dataChanged по затронутым путям (роль gitStatus): так строки
            // перерисовываются без пересчёта всех привязок делегата — а
            // пересчёт в момент перестройки дерева (layoutChanged от
            // QFileSystemModel) и давал чужие строки в проводнике.
            QSet<QString> touched;
            touched.reserve(m_gitStatus.size() + statuses.size());
            for (auto it = m_gitStatus.cbegin(); it != m_gitStatus.cend(); ++it)
                touched.insert(it.key());
            for (auto it = statuses.cbegin(); it != statuses.cend(); ++it) {
                if (m_gitStatus.value(it.key()) != it.value())
                    touched.insert(it.key());
            }

            m_gitStatus = statuses;
            m_gitSummary = GitStatus::summary(statuses);
            ++m_gitRevision;
            emit gitStatusChanged();

            for (const QString &path : touched) {
                const QModelIndex src = m_fs->index(path);
                if (!src.isValid())
                    continue;
                const QModelIndex row = mapFromSource(src);
                if (!row.isValid())
                    continue;
                emit dataChanged(row, row, {GitStatusRole});
            }
        }
        if (m_gitPending) {
            m_gitPending = false;
            refreshGitStatus();
        }
    });
    watcher->setFuture(QtConcurrent::run([root] { return GitStatus::read(root); }));
}

void FileTreeModel::setFilterText(const QString &text)
{
    if (m_filterText == text)
        return;
    m_filterText = text;
    // Свежий бюджет на весь проход фильтрации: без сброса он выгорел бы
    // на первой же папке и фильтр перестал бы находить совпадения.
    m_filterVisitBudget = kFilterVisitBudget;
    beginFilterChange();
    endFilterChange(QSortFilterProxyModel::Direction::Rows);
    emit filterTextChanged();
}

bool FileTreeModel::filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const
{
    if (m_filterText.isEmpty())
        return true;

    const QModelIndex idx = m_fs->index(sourceRow, 0, sourceParent);
    if (!idx.isValid())
        return false;

    if (m_fs->fileName(idx).contains(m_filterText, Qt::CaseInsensitive))
        return true;

    // Папка видна, если совпал кто-то внутри неё.
    //
    // ВАЖНО: обход запускаем только из ГЛАВНОГО потока. В Qt 6.8+
    // QSortFilterProxyModel зовёт filterAcceptsRow из рабочих потоков, а
    // QFileSystemModel не потокобезопасен: rowCount()/isDir() на ещё не
    // загруженном узле из фонового потока роняют приложение в build/
    // (тысячи файлов, синхронное чтение диска). В фоновом потоке — только
    // сравнение имени, без рекурсии.
    if (QThread::currentThread() != m_fs->thread())
        return false;
    if (!m_fs->isDir(idx))
        return false;
    return rowMatchesRecursive(idx, 0);
}

bool FileTreeModel::rowMatchesRecursive(const QModelIndex &sourceIndex, int depth) const
{
    // Обход ограничен по глубине и по числу просмотренных записей.
    //
    // Раньше здесь был только бюджет, и его катастрофически не хватало:
    // m_fs->isDir()/rowCount() на ещё не загруженном узле заставляют
    // QFileSystemModel синхронно читать диск, а рекурсия по build/ (тысячи
    // файлов) уходила вглубь без ограничения — стек кончался, приложение
    // падало без сообщения. Глубина теперь жёстко ограничена.
    if (depth >= kFilterMaxDepth)
        return false;
    if (m_filterVisitBudget <= 0)
        return false;

    const int rows = m_fs->rowCount(sourceIndex);
    for (int r = 0; r < rows; ++r) {
        if (m_filterVisitBudget <= 0)
            return false;
        --m_filterVisitBudget;

        const QModelIndex child = m_fs->index(r, 0, sourceIndex);
        if (!child.isValid())
            continue;
        if (m_fs->fileName(child).contains(m_filterText, Qt::CaseInsensitive))
            return true;
        if (m_fs->isDir(child) && rowMatchesRecursive(child, depth + 1))
            return true;
    }

    // Подкаталог ещё не подгружен QFileSystemModel: не знаем, есть ли там
    // совпадение, — показываем, чтобы оно не потерялось.
    return m_fs->canFetchMore(sourceIndex);
}

int FileTreeModel::columnCount(const QModelIndex &parent) const
{
    Q_UNUSED(parent);
    return 1;
}

QHash<int, QByteArray> FileTreeModel::roleNames() const
{
    // Роли источника (fileName, filePath, fileIcon…) сохраняются: по ним
    // делегат берёт имя и путь, а git-пометку, признак папки и размер
    // добавляет эта модель.
    QHash<int, QByteArray> roles = QSortFilterProxyModel::roleNames();
    roles.insert(GitStatusRole, QByteArrayLiteral("gitStatus"));
    roles.insert(IsDirRole, QByteArrayLiteral("isDir"));
    roles.insert(SizeTextRole, QByteArrayLiteral("sizeText"));
    return roles;
}

QVariant FileTreeModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid())
        return {};
    switch (role) {
    case GitStatusRole: return m_gitStatus.value(pathOf(index));
    case IsDirRole: return isDir(index);
    case SizeTextRole: return sizeText(index);
    default: return QSortFilterProxyModel::data(index, role);
    }
}

QModelIndex FileTreeModel::sourceOf(const QModelIndex &proxyIndex) const
{
    if (!proxyIndex.isValid())
        return {};

    // Индекс может прийти в трёх видах: от этой прокси, от сорс-модели и от
    // внутренней прокси TreeView (делегат строит её по QModelIndex из row, а
    // при rootIndex != {} она вообще не наша и не мапится через mapToSource).
    if (proxyIndex.model() == this)
        return mapToSource(proxyIndex);
    if (proxyIndex.model() == m_fs)
        return proxyIndex;

    // Чужой индекс: чинить нечего — узнаем узел только если модель не врёт // о валидности. QSortFilterProxyModel::parent() на таком индексе — SIGSEGV.
    return {};
}

QModelIndex FileTreeModel::indexForPath(const QString &path) const
{
    if (path.isEmpty())
        return {};

    const QModelIndex src = m_fs->index(path);
    if (!src.isValid())
        return {};

    // mapFromSource возвращает невалидный индекс для путей вне дерева И для
    // путей, отсечённых текущим фильтром — оба случая для вызывающего равны.
    return mapFromSource(src);
}

QVariantMap FileTreeModel::revealPlan(const QString &path) const
{
    QVariantMap plan;
    plan.insert(QStringLiteral("ok"), false);
    plan.insert(QStringLiteral("path"), path);
    plan.insert(QStringLiteral("ancestors"), QStringList());
    plan.insert(QStringLiteral("filtered"), false);
    plan.insert(QStringLiteral("reason"), QString());

    auto fail = [&plan](const QString &reason) {
        plan.insert(QStringLiteral("reason"), reason);
        return plan;
    };

    if (path.isEmpty())
        return fail(tr("Открытой вкладки нет — раскрывать нечего"));

    const QFileInfo info(path);
    if (!info.exists())
        return fail(tr("Файла нет на диске"));

    const QString absolute = info.absoluteFilePath();
    plan.insert(QStringLiteral("path"), absolute);

    if (m_rootPath.isEmpty())
        return fail(tr("Проект не открыт"));
    // Вне корня: в дереве такого узла нет и не будет. Сказать об этом надо
    // прямо — иначе «показать в дереве» молча ничего не делало бы.
    if (!ProjectPath::inside(m_rootPath, absolute))
        return fail(tr("Файл вне корня проекта — в дереве его нет"));

    // Родители: от первого уровня проекта вниз до родителя файла. Считаем по
    // относительному пути, а не по родителям QFileSystemModel: у того каждый
    // уровень — отдельный узел, и после его фоновой загрузки связь теряется.
    const QString root = QDir::cleanPath(QFileInfo(m_rootPath).absoluteFilePath());
    const QString rel = QDir(root).relativeFilePath(absolute);
    QStringList ancestors;
    const QStringList parts = rel.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QString accumulated;
    for (int i = 0; i + 1 < parts.size(); ++i) {
        accumulated =
            accumulated.isEmpty() ? parts.at(i) : accumulated + QLatin1Char('/') + parts.at(i);
        // У корня «/» уже есть свой разделитель — иначе вышло бы «//home».
        ancestors.append(root.endsWith(QLatin1Char('/')) ? root + accumulated
                                                         : root + QLatin1Char('/') + accumulated);
    }
    plan.insert(QStringLiteral("ancestors"), ancestors);

    // Сам вызов индекса заодно заставляет QFileSystemModel построить узлы пути:
    // каталоги он грузит лениво, и до первого запроса прокси-индекса нет.
    const QModelIndex sourceIndex = m_fs->index(absolute);
    if (!sourceIndex.isValid())
        return fail(tr("Дерево не знает этот путь"));

    // Внутри корня, но не в прокси: спрятал фильтр. Вид снимет его и повторит
    // план — раскрывать по отсечённому индексу нечего.
    if (!mapFromSource(sourceIndex).isValid() && !m_filterText.isEmpty()) {
        plan.insert(QStringLiteral("filtered"), true);
        plan.insert(QStringLiteral("ok"), true);
        return plan;
    }

    plan.insert(QStringLiteral("ok"), true);
    return plan;
}

void FileTreeModel::activate(const QModelIndex &index)
{
    // QModelIndex в делегате TreeView приходит в пространстве видимых строк и
    // не всегда мапится обратно — путь берём только через rowInfo(), который
    // резолвит узел сам. Для надёжности дополнительно есть activatePath().
    const QVariantMap info = rowInfo(index);
    const QString path = info.value(QStringLiteral("path")).toString();
    if (!path.isEmpty() && !info.value(QStringLiteral("isDir")).toBool()) {
        emit fileActivated(path);
        return;
    }

    // Фолбэк: индекс уже сорсовый — читаем файл напрямую по нему.
    const QModelIndex src = sourceOf(index);
    if (src.isValid() && !m_fs->isDir(src)) {
        const QString direct = m_fs->filePath(src);
        if (!direct.isEmpty())
            emit fileActivated(direct);
    }
}

void FileTreeModel::activatePath(const QString &path)
{
    if (path.isEmpty())
        return;

    // Папку нельзя отправлять как файл: раньше activatePath слепо слал
    // fileActivated, и двойной клик по каталогу открывал его содержимое
    // (например .chui_ide -> .chui_ide/layout.json). Раскрытие папки — дело
    // вида, здесь только файлы.
    const QFileInfo fi(path);
    if (fi.isDir())
        return;   // папку раскрывает вид, не открываем её как файл
    if (!fi.exists())
        return;

    emit fileActivated(path);
}

QVariantMap FileTreeModel::rowInfoByPath(const QString &path) const
{
    QVariantMap m;
    m.insert(QStringLiteral("valid"), false);
    m.insert(QStringLiteral("isDir"), false);
    m.insert(QStringLiteral("path"), path);
    m.insert(QStringLiteral("name"), QFileInfo(path).fileName());
    if (path.isEmpty())
        return m;
    m.insert(QStringLiteral("valid"), true);
    m.insert(QStringLiteral("isDir"), QFileInfo(path).isDir());
    // Статус git берём тем же путём, что и дерево: QML вправе спросить
    // строку по пути, не вытаскивая индекс из TreeView.
    m.insert(QStringLiteral("gitStatus"), m_gitStatus.value(path));
    return m;
}

// --- палитра файлов ---------------------------------------------------------

QVariantList FileTreeModel::listFiles(const QString &needle, int limit) const
{
    QVariantList out;
    if (m_rootPath.isEmpty() || limit <= 0)
        return out;

    // Список файлов берём у индекса проекта: он уже обошёл дерево и помнит
    // результат (до TTL), пропускает build/.git и прочие шумные каталоги и
    // держит свой потолок числа файлов. Прежний QDirIterator обходил дерево
    // заново на КАЖДОЕ нажатие в палитре и в подсказке «@» чата, да ещё и
    // спускался внутрь build/: пропуск проверялся уже после выдачи файла,
    // отсекая результат, но не сам обход.
    // allFiles, а не files: индексу нужен только текст, а палитра показывает
    // все файлы проекта — иначе из неё пропали бы .svg, .ttf и прочее.
    const QStringList files = ProjectIndex::allFiles(m_rootPath);
    const QString lower = needle.trimmed().toLower();
    const QDir root(m_rootPath);

    for (const QString &rel : files) {
        if (out.size() >= limit)
            break;

        // Подстрока, а не префикс: набирающий «editoritem» должен найти
        // src/editor/CodeEditorItem.cpp. Сравнение сразу без учёта регистра:
        // копия toLower() на каждый файл дерева была бы лишней работой.
        if (!lower.isEmpty() && !rel.contains(lower, Qt::CaseInsensitive))
            continue;

        QVariantMap row;
        row.insert(QStringLiteral("path"), root.filePath(rel));
        row.insert(QStringLiteral("name"), QFileInfo(rel).fileName());
        row.insert(QStringLiteral("relPath"), rel);
        // dir — только для серой подписи под именем, поиск по нему уже идёт
        // через relPath.
        row.insert(QStringLiteral("dir"), QFileInfo(rel).path());
        out.append(row);
    }
    return out;
}

// --- данные для делегата ----------------------------------------------------

QString FileTreeModel::pathOf(const QModelIndex &item) const
{
    const QModelIndex src = sourceOf(item);
    // QFileSystemModel ленивый: у недогруженной ветки fileInfo пуст, и
    // filePath() на таком индексе — неопределённое поведение.
    if (!src.isValid() || !src.model())
        return QString();
    return m_fs->filePath(src);
}

QString FileTreeModel::nameOf(const QModelIndex &item) const
{
    const QModelIndex src = sourceOf(item);
    return src.isValid() ? m_fs->fileName(src) : QString();
}

QString FileTreeModel::dirPathOf(const QModelIndex &item) const
{
    const QModelIndex src = sourceOf(item);
    if (!src.isValid())
        return m_rootPath;
    const QString path = m_fs->filePath(src);
    return m_fs->isDir(src) ? path : QFileInfo(path).absolutePath();
}

bool FileTreeModel::isDir(const QModelIndex &index) const
{
    const QModelIndex src = sourceOf(index);
    return src.isValid() && m_fs->isDir(src);
}

QString FileTreeModel::sizeText(const QModelIndex &index) const
{
    const QModelIndex src = sourceOf(index);
    if (!src.isValid() || m_fs->isDir(src))
        return {};
    // Размер берём у QFileSystemModel: он уже снят при обходе каталога и лежит
    // в узле модели. Прежний QFileInfo(filePath).size() — это ещё один stat
    // на каждую перерисовку строки делегатом.
    const qint64 bytes = m_fs->size(src);
    return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat);
}

QString FileTreeModel::iconText(const QModelIndex &index) const
{
    const QModelIndex src = sourceOf(index);
    if (!src.isValid())
        return {};
    return m_fs->isDir(src) ? QStringLiteral("\u25A0") : QStringLiteral("\u25A1");
}

// --- файловые операции ------------------------------------------------------

void FileTreeModel::createFolder(const QModelIndex &parentIndex, const QString &name)
{
    const QString dir = dirPathOf(parentIndex);
    if (name.trimmed().isEmpty()) {
        emit operationFailed(tr("Имя папки пустое"));
        return;
    }
    const QString target = QDir(dir).filePath(name);
    if (QFileInfo::exists(target)) {
        emit operationFailed(tr("Уже существует: %1").arg(name));
        return;
    }
    if (!QDir(dir).mkdir(name)) {
        emit operationFailed(tr("Не удалось создать папку: %1").arg(name));
        return;
    }

    refreshDir(dir);
    emit itemCreated(target);
    // Новый файл — неотслеживаемый: буква «?» в дереве должна появиться без
    // ручного обновления (пауза — чтобы пачка правок не стоила пачки git).
    scheduleGitRefresh(300);
}

void FileTreeModel::createFile(const QModelIndex &parentIndex, const QString &name)
{
    const QString dir = dirPathOf(parentIndex);
    if (name.trimmed().isEmpty()) {
        emit operationFailed(tr("Имя файла пустое"));
        return;
    }
    const QString target = QDir(dir).filePath(name);
    if (QFileInfo::exists(target)) {
        emit operationFailed(tr("Уже существует: %1").arg(name));
        return;
    }
    QFile file(target);
    if (!file.open(QIODevice::WriteOnly)) {
        emit operationFailed(tr("Не удалось создать файл: %1").arg(name));
        return;
    }
    file.close();

    refreshDir(dir);
    emit itemCreated(target);
    scheduleGitRefresh(300);
}

bool FileTreeModel::lessThan(const QModelIndex &left, const QModelIndex &right) const
{
    const bool lDir = m_fs->isDir(left);
    const bool rDir = m_fs->isDir(right);
    if (lDir != rDir)
        return lDir; // папка всегда раньше файла

    return QString::localeAwareCompare(m_fs->fileName(left), m_fs->fileName(right)) < 0;
}

QVariantMap FileTreeModel::rowInfo(const QModelIndex &idx) const
{
    // Всё, что нужно делегату строки, одним вызовом из QML: раньше isDir/nameOf/
    // pathOf дёргали C++ независимо на каждый ребинд свойства.
    QVariantMap m;
    m.insert(QStringLiteral("valid"), false);
    m.insert(QStringLiteral("isDir"), false);
    m.insert(QStringLiteral("path"), QString());
    m.insert(QStringLiteral("name"), QString());

    const QModelIndex src = sourceOf(idx);
    if (!src.isValid())
        return m;

    const bool isDir = m_fs->isDir(src);
    const QString path = m_fs->filePath(src);

    m.insert(QStringLiteral("valid"), true);
    m.insert(QStringLiteral("isDir"), isDir);
    m.insert(QStringLiteral("path"), path);
    m.insert(QStringLiteral("name"), m_fs->fileName(src));
    // Git-статус строки: буква у файла, «*» у каталога с изменениями внутри.
    // Пустая строка — чисто (или не репозиторий) — делегат ничего не рисует.
    m.insert(QStringLiteral("gitStatus"), m_gitStatus.value(path));
    return m;
}

void FileTreeModel::refreshDir(const QString &dir)
{
    // QFileSystemModel не замечает прямых операций с диском (mkdir/QFile::rename/
    // remove): он держит собственный кэш каталога и обновляет его только по
    // сообщениям своего вольера. Явное перечтение — единственный надёжный способ
    // заставить каталог перечитать себя без полного сброса rootPath.
    const QModelIndex src = m_fs->index(dir);
    if (!src.isValid())
        return;

    // В Qt6 у QFileSystemModel нет публичного refresh: пересоздание rootPath
    // сбрасывает кэш всего дерева, поэтому сначала пробуем точечно.
    m_fs->fetchMore(src);
    const int rows = m_fs->rowCount(src);
    if (rows > 0)
        emit m_fs->dataChanged(m_fs->index(0, 0, src), m_fs->index(rows - 1, 0, src));

    // Если строка не появилась — кэш все равно устарел, сбрасываем корень.
    beginFilterChange();
    endFilterChange(QSortFilterProxyModel::Direction::Rows);
}

void FileTreeModel::rename(const QModelIndex &item, const QString &newName)
{
    const QString oldPath = pathOf(item);
    if (oldPath.isEmpty() || newName.trimmed().isEmpty())
        return;
    if (newName == QFileInfo(oldPath).fileName())
        return;
    const QString newPath = QFileInfo(oldPath).dir().filePath(newName);
    if (QFileInfo::exists(newPath)) {
        emit operationFailed(tr("Уже существует: %1").arg(newName));
        return;
    }
    if (!QFile::rename(oldPath, newPath)) {
        emit operationFailed(tr("Не удалось переименовать: %1").arg(oldPath));
        return;
    }

    // Две папки: после rename изменился и старый, и новый каталог.
    // Без этого дерево показывает старое имя до следующего события вольера.
    refreshDir(QFileInfo(oldPath).absolutePath());
    if (QFileInfo(oldPath).absolutePath() != QFileInfo(newPath).absolutePath())
        refreshDir(QFileInfo(newPath).absolutePath());

    emit itemRenamed(oldPath, newPath);
    scheduleGitRefresh(300);
}

bool FileTreeModel::removeItem(const QModelIndex &item)
{
    const QString path = pathOf(item);
    if (path.isEmpty())
        return false;
    const QFileInfo info(path);
    const bool ok = info.isDir() ? QDir(path).removeRecursively() : QFile::remove(path);
    if (!ok) {
        emit operationFailed(tr("Не удалось удалить: %1").arg(path));
        return false;
    }

    refreshDir(QFileInfo(path).absolutePath());

    emit itemRemoved(path);
    scheduleGitRefresh(300);
    return true;
}

bool FileTreeModel::openInSystem(const QModelIndex &item) const
{
    return openPathInSystem(pathOf(item));
}

bool FileTreeModel::openPathInSystem(const QString &path) const
{
    if (path.isEmpty())
        return false;

    const QFileInfo info(path);
    if (!info.exists()) {
        // Файл успели удалить/переименовать — открываем его папку, это всё равно
        // полезнее молчания.
        const QString parentDir = info.absolutePath();
        if (parentDir.isEmpty() || !QFileInfo::exists(parentDir))
            return false;
        return QDesktopServices::openUrl(QUrl::fromLocalFile(parentDir));
    }

    return QDesktopServices::openUrl(QUrl::fromLocalFile(info.absoluteFilePath()));
}
