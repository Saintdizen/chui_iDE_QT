#include "project/FileTreeModel.h"

#include "ai/ProjectIndex.h"
#include "project/GitStatus.h"
// Правила .gitignore: дерево скрывает то же, что индекс и поиск.
#include "project/IgnoreRules.h"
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
#include <QStandardPaths>
#include <QDateTime>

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

// Корзина, когда системной нет: свой каталог в temp. Без неё удаление либо
// безвозвратно, либо не работает вовсе, а кнопка «Вернуть» обещана.
QString moveToLocalTrash(const QString &path)
{
    const QString dir = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                            .filePath(QStringLiteral("chui-ide-trash"));
    if (!QDir().mkpath(dir))
        return {};
    const QString target = QDir(dir).filePath(QString::number(QDateTime::currentMSecsSinceEpoch()) +
                                              QLatin1Char('-') + QFileInfo(path).fileName());
    if (!QFile::rename(path, target))
        return {};
    return target;
}

// Копия файла или каталога целиком. Нужна и самой команде «копировать», и
// переезду между файловыми системами, где QFile::rename не работает (EXDEV).
// Симлинк остаётся симлинком: копия, разыменованная в дерево, утащила бы
// чужое содержимое (и могла бы уйти в бесконечность по кольцу ссылок).
bool copyPathRecursively(const QString &from, const QString &to)
{
    const QFileInfo info(from);
    if (info.isSymLink())
        return QFile::link(info.symLinkTarget(), to);
    if (!info.isDir()) {
        if (!QFile::copy(from, to))
            return false;
        // Права за собой: копия скрипта без +x — уже не скрипт.
        QFile::setPermissions(to, info.permissions());
        return true;
    }
    if (!QDir().mkpath(to))
        return false;
    const QFileInfoList entries = QDir(from).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot |
                                                           QDir::Hidden | QDir::System);
    for (const QFileInfo &entry : entries) {
        if (!copyPathRecursively(entry.absoluteFilePath(), QDir(to).filePath(entry.fileName())))
            return false;
    }
    return true;
}

// Своё же созданное убираем без корзины: это откат копии, а не удаление
// файла человека — возвращать его в корзину нечего.
bool removePathHard(const QString &path)
{
    const QFileInfo info(path);
    if (info.isDir() && !info.isSymLink())
        return QDir(path).removeRecursively();
    return QFile::remove(path);
}

// Один перенос: rename, а на разных файловых системах — копия и удаление
// источника. Копия, не убравшая источник, переносом не считается: иначе
// «переехало» значило бы «теперь их два».
bool movePathAcross(const QString &from, const QString &to)
{
    if (QFile::rename(from, to))
        return true;
    if (!copyPathRecursively(from, to))
        return false;
    if (removePathHard(from))
        return true;
    removePathHard(to);
    return false;
}

// Годится ли имя для новой строки дерева: без разделителей пути, без «.»/«..»
// и не пустое. Имя с «/» (или «..») — это путь, а не имя: mkdir создал бы
// вложенный каталог, а QFile::rename молча увёл бы файл за пределы выбранной
// папки. Об этом надо сказать словами, а не сделать молча.
bool isPlainName(const QString &name)
{
    if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String(".."))
        return false;
    return !name.contains(QLatin1Char('/')) && !name.contains(QLatin1Char('\\'));
}

// Строки, с которыми действительно надо работать: без дублей и без вложенных
// в выбранную папку. В пачке из дерева бывает и папка, и файл внутри неё
// (Ctrl+клик по двум строкам), и одна и та же строка дважды: файл уедет вместе
// с папкой, а после первого переноса (или удаления) его старого пути уже нет —
// второй заход по нему был бы ошибкой, которую человек не заказывал. Порядок
// строк сохраняем: по нему видно, что выделили первым.
QStringList topLevelPaths(const QStringList &paths)
{
    QStringList cleaned;
    for (const QString &path : paths) {
        if (path.isEmpty())
            continue;
        const QString clean = QDir::cleanPath(path);
        if (!cleaned.contains(clean))
            cleaned.append(clean);
    }

    QStringList picked;
    picked.reserve(cleaned.size());
    for (const QString &path : std::as_const(cleaned)) {
        bool nested = false;
        for (const QString &other : std::as_const(cleaned)) {
            if (other != path && (path + QLatin1Char('/')).startsWith(other + QLatin1Char('/'))) {
                nested = true;
                break;
            }
        }
        if (!nested)
            picked.append(path);
    }
    return picked;
}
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
    // Правила .gitignore — свои у каждого проекта, и собираются они под новый
    // корень, а не под старый.
    reloadIgnoreRules();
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

void FileTreeModel::refresh()
{
    if (m_rootPath.isEmpty())
        return;
    // Индекс путей проекта: без сброса новые и исчезнувшие файлы не увидят ни
    // палитра файлов, ни поиск, ни агент — до истечения TTL.
    ProjectIndex::invalidate(m_rootPath);
    // Корень — единственный каталог, чьё содержимое видно без раскрытия; его и
    // перечитываем. Раскрытые вложенные каталоги QFileSystemModel обновляет сам
    // по событиям вольера, а «обновить» — про то, что вольер пропустил.
    refreshDir(m_rootPath);
    // «Обновить» — единственный путь узнать о правке .gitignore руками: файл
    // пишут не через дерево, а вольер не различает «правила изменились».
    reloadIgnoreRules();
    refreshGitStatus();
}

void FileTreeModel::reloadIgnoreRules()
{
    m_ignore = IgnoreRules::load(m_rootPath);
    beginFilterChange();
    endFilterChange(QSortFilterProxyModel::Direction::Rows);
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
    const bool wasTruncated = m_filterTruncated.exchange(false);
    beginFilterChange();
    endFilterChange(QSortFilterProxyModel::Direction::Rows);
    emit filterTextChanged();
    if (wasTruncated || m_filterTruncated.load())
        emit filterTruncatedChanged();
}

bool FileTreeModel::filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const
{
    const QModelIndex idx = m_fs->index(sourceRow, 0, sourceParent);
    if (!idx.isValid())
        return false;
    const QString name = m_fs->fileName(idx);

    // Шумные каталоги (.git, build, node_modules…) в дереве не показываем —
    // тот же список, что у поиска и агента. Сравниваем только имя: isDir()
    // на недогруженном узле из фонового потока читает диск и роняет прокси.
    if (ProjectPath::isNoisyName(name))
        return false;

    // .gitignore проекта — по ПОЛНОМУ пути, как в git: правило вложенного
    // файла правил действует только в своём каталоге, отрицания и шаблоны со
    // слэшем работают.
    //
    // Проверка по одному имени (ignoresName) скрывала лишнее: правила всех
    // вложенных .gitignore сведены в один снимок, и «*» из logs/.gitignore или
    // «*.json» из data/.gitignore накрывали всё дерево, а «build/» — любой
    // каталог с таким именем на любом уровне.
    //
    // filePath() диск не читает (это обход узлов), а «каталог ли это» знает
    // только диск: спрашиваем у него и только тогда, когда путь задела маска
    // «только каталоги». isDir() у модели здесь нельзя — она грузит каталог
    // целиком, а filterAcceptsRow зовут и не из главного потока.
    if (m_ignore && m_ignore->mayIgnoreName(name)) {
        const QString path = m_fs->filePath(idx);
        bool hidden = m_ignore->ignores(path, false);
        if (!hidden && m_ignore->ignores(path, true))
            hidden = QFileInfo(path).isDir();
        if (hidden)
            return false;
    }

    if (m_filterText.isEmpty())
        return true;

    if (name.contains(m_filterText, Qt::CaseInsensitive))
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
    if (depth >= kFilterMaxDepth) {
        // Глубже не смотрим — значит, совпадение могло остаться ненайденным.
        // Молчать об этом нельзя: вид скажет «показаны не все совпадения».
        m_filterTruncated.store(true);
        return false;
    }
    if (m_filterVisitBudget <= 0) {
        m_filterTruncated.store(true);
        return false;
    }

    const int rows = m_fs->rowCount(sourceIndex);
    for (int r = 0; r < rows; ++r) {
        if (m_filterVisitBudget <= 0) {
            m_filterTruncated.store(true);
            return false;
        }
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

int FileTreeModel::rowCount(const QModelIndex &parent) const
{
    // Родитель — индекс дерева; содержимое его каталога QFileSystemModel
    // отдаёт только по fetchMore, а TreeView (в отличие от QTreeView) его не
    // зовёт. Спрашивать строки каталога — это и есть «его раскрыли»: просим
    // загрузку. Она асинхронная, строки придут следом (directoryLoaded →
    // rowsInserted), и вид их подхватит. Без этого раскрытая папка оставалась
    // пустой: в ней были видны только те имена, о которых модель уже знала по
    // другим запросам (например, по открытому файлу).
    const QModelIndex src = mapToSource(parent);
    if (src.isValid() && m_fs->isDir(src) && m_fs->canFetchMore(src))
        m_fs->fetchMore(src);
    return QSortFilterProxyModel::rowCount(parent);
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
    // Шумный каталог (.git, build, node_modules…) дерево не показывает
    // совсем — раскрывать в нём нечего.
    if (ProjectPath::isNoisy(QDir(m_rootPath).relativeFilePath(absolute)))
        return fail(
            tr("Служебный каталог (.git, build, node_modules…) — дерево его не показывает"));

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
        return; // папку раскрывает вид, не открываем её как файл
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

QVariantList FileTreeModel::listFiles(const QString &needle, int limit)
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
    bool truncated = false;
    const QStringList files = ProjectIndex::allFiles(m_rootPath, &truncated);
    if (m_listTruncated != truncated) {
        m_listTruncated = truncated;
        emit listTruncatedChanged();
    }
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

QString FileTreeModel::parentPathOf(const QString &path) const
{
    if (path.isEmpty())
        return m_rootPath;
    const QFileInfo info(path);
    // У каталога «рядом» — он сам (новая папка ложится внутрь), у файла — его
    // родитель. Так диалог создания делает то, что человек видит в дереве.
    return info.isDir() ? info.absoluteFilePath() : info.absolutePath();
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
    const QString clean = name.trimmed();
    if (clean.isEmpty()) {
        emit operationFailed(tr("Имя папки пустое"));
        return;
    }
    if (!isPlainName(clean)) {
        emit operationFailed(tr("Имя папки не может содержать «/» и не быть «.» или «..»: %1")
                                 .arg(clean));
        return;
    }
    const QString target = QDir(dir).filePath(clean);
    if (QFileInfo::exists(target)) {
        emit operationFailed(tr("Уже существует: %1").arg(clean));
        return;
    }
    if (!QDir(dir).mkdir(clean)) {
        emit operationFailed(tr("Не удалось создать папку: %1").arg(clean));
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
    const QString clean = name.trimmed();
    if (clean.isEmpty()) {
        emit operationFailed(tr("Имя файла пустое"));
        return;
    }
    if (!isPlainName(clean)) {
        emit operationFailed(tr("Имя файла не может содержать «/» и не быть «.» или «..»: %1")
                                 .arg(clean));
        return;
    }
    const QString target = QDir(dir).filePath(clean);
    if (QFileInfo::exists(target)) {
        emit operationFailed(tr("Уже существует: %1").arg(clean));
        return;
    }
    QFile file(target);
    if (!file.open(QIODevice::WriteOnly)) {
        emit operationFailed(tr("Не удалось создать файл: %1").arg(clean));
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
    const QString clean = newName.trimmed();
    if (oldPath.isEmpty() || clean.isEmpty())
        return;
    // «a/b» и «../x» — это путь, а не имя: QFile::rename с таким именем увёл бы
    // строку в подкаталог или за пределы папки, ничего не сказав.
    if (!isPlainName(clean)) {
        emit operationFailed(
            tr("Имя не может содержать «/» и не быть «.» или «..»: %1").arg(clean));
        return;
    }
    if (clean == QFileInfo(oldPath).fileName())
        return;
    const QString newPath = QFileInfo(oldPath).dir().filePath(clean);
    if (QFileInfo::exists(newPath)) {
        emit operationFailed(tr("Уже существует: %1").arg(clean));
        return;
    }
    if (!QFile::rename(oldPath, newPath)) {
        emit operationFailed(tr("Не удалось переименовать: %1").arg(oldPath));
        return;
    }

    // Каталог один: новое имя — в той же папке (имя с разделителем отвергнуто
    // выше). Без обновления дерево показывало бы старое имя до следующего
    // события вольера.
    refreshDir(QFileInfo(oldPath).absolutePath());

    emit itemRenamed(oldPath, newPath);
    scheduleGitRefresh(300);
}

bool FileTreeModel::removeItem(const QModelIndex &item)
{
    const QString path = pathOf(item);
    if (path.isEmpty())
        return false;
    return removePaths(QStringList{path}) > 0;
}

int FileTreeModel::removePaths(const QStringList &paths)
{
    // Пачка — одна запись отмены: «Вернуть» после удаления нескольких строк
    // возвращает все, а не только последнюю.
    QVector<QPair<QString, QString>> trashed;
    QStringList failed;
    QStringList dirs;

    // Дубли и вложенные строки убираем: файл внутри выбранной папки уедет
    // вместе с ней, и второй заход по его старому пути был бы ошибкой.
    for (const QString &path : topLevelPaths(paths)) {
        // Удаление — только в корзину: безвозвратное removeRecursively не
        // отменить, а промах мышью в дереве стоит дорого.
        QString inTrash;
        if (!QFile::moveToTrash(path, &inTrash)) {
            // Системной корзины нет (или платформа её не даёт) — своя в temp:
            // безвозвратно удалять файл из дерева нельзя, это обещание «Вернуть».
            inTrash = moveToLocalTrash(path);
        }
        if (inTrash.isEmpty()) {
            failed.append(QFileInfo(path).fileName());
            continue;
        }
        trashed.append({path, inTrash});
        dirs.append(QFileInfo(path).absolutePath());
        emit itemRemoved(path);
    }

    if (!trashed.isEmpty()) {
        setUndo(UndoKind::Trash, trashed);
        for (const QString &dir : dirs)
            refreshDir(dir);
        scheduleGitRefresh(300);
    }
    if (!failed.isEmpty())
        emit operationFailed(
            tr("Не удалось переместить в корзину: %1").arg(failed.join(QStringLiteral(", "))));

    return int(trashed.size());
}

// Одна запись отмены на удаление и перенос. Пустая — отменять нечего, и
// подсказка с «Вернуть» не показывается.
void FileTreeModel::setUndo(UndoKind kind, const QVector<QPair<QString, QString>> &entries)
{
    m_undoKind = entries.isEmpty() ? UndoKind::None : kind;
    m_undoEntries = entries;
    emit undoChanged();
}

QString FileTreeModel::undoKind() const
{
    switch (m_undoKind) {
    case UndoKind::Trash: return QStringLiteral("remove");
    case UndoKind::Move: return QStringLiteral("move");
    case UndoKind::None: break;
    }
    return QString();
}

bool FileTreeModel::undoLast()
{
    if (m_undoEntries.isEmpty())
        return false;

    // Запись снимается до работы: второй откат того же действия вернул бы
    // строки на место неудачного отката, а не туда, где они были.
    const UndoKind kind = m_undoKind;
    const QVector<QPair<QString, QString>> pending = m_undoEntries;
    m_undoKind = UndoKind::None;
    m_undoEntries.clear();

    QStringList dirs;
    QStringList failed;

    for (const auto &[original, current] : pending) {
        // Пара во всех видах записи читается одинаково: где строке место и где
        // она сейчас. Возврат — всегда из второго в первое, отличается только
        // сигнал (у переноса это переезд, у корзины — появление).
        // Один не вернулся — остальные всё равно возвращаются: терять из-за
        // чужого конфликта то, что вернуть можно, незачем.
        const QString from = current;
        const QString to = original;
        if (!QFileInfo::exists(from) || QFileInfo::exists(to) ||
            !QDir().mkpath(QFileInfo(to).absolutePath()) || !movePathAcross(from, to)) {
            failed.append(QFileInfo(original).fileName());
            continue;
        }
        dirs.append(QFileInfo(to).absolutePath());
        dirs.append(QFileInfo(from).absolutePath());
        // Вкладки едут за строками в обе стороны: перенос назад — тоже переезд.
        if (kind == UndoKind::Move)
            emit itemRenamed(current, original);
        else
            emit itemCreated(original);
    }

    emit undoChanged();

    dirs.removeDuplicates();
    for (const QString &dir : dirs)
        refreshDir(dir);
    if (!dirs.isEmpty())
        scheduleGitRefresh(300);
    if (!failed.isEmpty()) {
        emit operationFailed(
            kind == UndoKind::Move
                ? tr("Не удалось вернуть на место: %1").arg(failed.join(QStringLiteral(", ")))
                : tr("Не удалось вернуть: %1").arg(failed.join(QStringLiteral(", "))));
    }

    return !dirs.isEmpty();
}

// --- перенос и копирование --------------------------------------------------

// --- бросок файлов извне ----------------------------------------------------

QStringList FileTreeModel::localDropPaths(const QVariantList &urls) const
{
    QStringList paths;
    for (const QVariant &value : urls) {
        // Из QML приходит QUrl (DragEvent.urls), из теста или смоука может
        // прийти строка: file:///... разбирается и без подсказки типа.
        const QUrl url = value.typeId() == QMetaType::QUrl ? value.toUrl() : QUrl(value.toString());
        if (!url.isLocalFile())
            continue;
        const QString path = QDir::cleanPath(url.toLocalFile());
        // Пропавший файл и дубль того же url — не путь назначения: первый
        // уронил бы всю пачку в transferRefusal, второй занял бы имя сам себе.
        if (path.isEmpty() || !QFileInfo::exists(path) || paths.contains(path))
            continue;
        paths.append(path);
    }
    return paths;
}

QStringList FileTreeModel::importPaths(const QStringList &paths, const QString &targetDir)
{
    // Копия та же, что у Ctrl-броска строк дерева: правила отказа одни
    // (занятое имя, «папка внутрь себя», пропавший файл), и причина уходит
    // в operationFailed. Отличие одно: возвращаем пути копий, а не число.
    if (copyPaths(paths, targetDir) <= 0)
        return {};

    const QString target = QDir(targetDir).absolutePath();
    QStringList copied;
    for (const QString &path : topLevelPaths(paths)) {
        const QString to = QDir(target).filePath(QFileInfo(path).fileName());
        if (QFileInfo::exists(to))
            copied.append(to);
    }
    return copied;
}

QString FileTreeModel::transferRefusal(const QStringList &paths, const QString &targetDir) const
{
    if (targetDir.isEmpty() || !QFileInfo(targetDir).isDir())
        return tr("Нет такого каталога: %1").arg(targetDir);

    const QString target = QDir(targetDir).absolutePath();
    for (const QString &path : paths) {
        if (path.isEmpty())
            continue;
        const QFileInfo info(path);
        if (!info.exists())
            return tr("Нет такого файла: %1").arg(path);
        const QString from = info.absoluteFilePath();
        if (from == target)
            return tr("Нельзя перенести «%1» внутрь самой себя").arg(info.fileName());
        // Папку нельзя положить в её же подкаталог: получилось бы дерево без
        // корня, и вернуть его на место было бы уже нечем.
        if (info.isDir() && (target + QLatin1Char('/')).startsWith(from + QLatin1Char('/')))
            return tr("Нельзя перенести папку «%1» внутрь себя").arg(info.fileName());
        if (info.absolutePath() == target)
            return tr("«%1» уже лежит в этом каталоге").arg(info.fileName());
        // Занятое имя — отказ всей пачке, а не «(2)» к имени: переименование за
        // спиной человека ломает ссылки в коде, а сказать об этом ему некому.
        if (QFileInfo::exists(QDir(target).filePath(info.fileName())))
            return tr("Уже существует: %1").arg(info.fileName());
    }
    return QString();
}

int FileTreeModel::transferPaths(const QStringList &paths, const QString &targetDir, bool move)
{
    // В пачке из дерева может быть и папка, и файл внутри неё (Ctrl+клик по двум
    // строкам): файл переедет вместе с папкой, а отдельно его тащить нельзя —
    // после первого переноса его старого пути уже нет. Дубль той же строки —
    // тот же случай: второй заход упёрся бы в занятое имя и откатил всю пачку.
    const QStringList picked = topLevelPaths(paths);
    if (picked.isEmpty()) {
        emit operationFailed(tr("Переносить нечего: строки не выбраны"));
        return 0;
    }

    const QString refusal = transferRefusal(picked, targetDir);
    if (!refusal.isEmpty()) {
        emit operationFailed(refusal);
        return 0;
    }

    const QString target = QDir(targetDir).absolutePath();
    // Что уже сделано: сбой в середине возвращает пачку в исходное состояние,
    // а не оставляет половину в новом каталоге.
    QVector<QPair<QString, QString>> done;
    QStringList sourceDirs;
    QString failure;
    for (const QString &path : picked) {
        const QFileInfo info(path);
        const QString to = QDir(target).filePath(info.fileName());
        const bool ok = move ? movePathAcross(path, to) : copyPathRecursively(path, to);
        if (!ok) {
            failure = info.fileName();
            break;
        }
        done.append({path, to});
        sourceDirs.append(info.absolutePath());
    }

    if (!failure.isEmpty()) {
        for (int i = done.size() - 1; i >= 0; --i) {
            const auto &[from, to] = done.at(i);
            if (move)
                movePathAcross(to, from);
            else
                removePathHard(to);
        }
        emit operationFailed(move ? tr("Не удалось перенести: %1").arg(failure)
                                  : tr("Не удалось скопировать: %1").arg(failure));
        return 0;
    }

    // О результате сообщаем только после успеха всей пачки: откат не должен
    // оставить вкладки с путями, которых на диске нет.
    for (const auto &[from, to] : done) {
        if (move)
            emit itemRenamed(from, to);
        else
            emit itemCreated(to);
    }

    // Перенос возвращается тем же путём (см. undoLast): пару «откуда/куда»
    // довольно записать. Копия в запись не идёт — её откат не обещан, а
    // прежней записи она не портит: та по-прежнему про своё действие.
    if (move)
        setUndo(UndoKind::Move, done);

    QStringList dirs = sourceDirs;
    dirs.append(target);
    dirs.removeDuplicates();
    for (const QString &dir : dirs)
        refreshDir(dir);
    scheduleGitRefresh(300);
    return int(done.size());
}

int FileTreeModel::movePaths(const QStringList &paths, const QString &targetDir)
{
    return transferPaths(paths, targetDir, true);
}

int FileTreeModel::copyPaths(const QStringList &paths, const QString &targetDir)
{
    return transferPaths(paths, targetDir, false);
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
