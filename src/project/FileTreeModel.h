#pragma once

#include <atomic>
#include <QFileSystemModel>
#include <QSharedPointer>
#include <QHash>
#include <QSortFilterProxyModel>
#include <QQmlEngine>
#include <QStringList>

class IgnoreRules;
class QTimer;

namespace GitStatus {
class Watcher;
}

// FileTreeModel — прокси над QFileSystemModel для QML TreeView.
//
// Раньше это был QAbstractItemModel, возвращавший индексы ЧУЖОЙ модели
// (QFileSystemModel). Такой индекс несёт model() == m_fs, а не this, и
// TreeView его отбрасывает — дерево оставалось пустым. QSortFilterProxyModel
// отдаёт СВОИ индексы, поэтому index/parent/data/rowCount согласованы.
class FileTreeModel : public QSortFilterProxyModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by ApplicationController")
    Q_PROPERTY(QString rootPath READ rootPath WRITE setRootPath NOTIFY rootPathChanged)
    Q_PROPERTY(QString filterText READ filterText WRITE setFilterText NOTIFY filterTextChanged)
    Q_PROPERTY(QModelIndex projectIndex READ projectIndex NOTIFY projectIndexChanged)
    // Счётчик обновлений git-статуса (отладка и тесты). Вид перерисовывает
    // буквы по dataChanged роли gitStatus — без пересчёта привязок делегата.
    Q_PROPERTY(int gitRevision READ gitRevision NOTIFY gitStatusChanged)
    // «изменено 3 · новых 1» — строка под фильтром. Пусто — либо чисто, либо
    // не репозиторий: подсвечивать нечего.
    Q_PROPERTY(QString gitSummary READ gitSummary NOTIFY gitStatusChanged)
    // Фильтр упёрся в бюджет обхода: совпадение в глубине есть, а строки в
    // дереве нет. Вид говорит об этом словами вместо молчания.
    Q_PROPERTY(bool filterTruncated READ filterTruncated NOTIFY filterTruncatedChanged)
    // Последний listFiles() урезан потолком индекса: палитра файлов — тоже.
    Q_PROPERTY(bool listTruncated READ listTruncated NOTIFY listTruncatedChanged)

public:
    explicit FileTreeModel(QObject *parent = nullptr);

    QString rootPath() const { return m_rootPath; }
    void setRootPath(const QString &path);

    QString filterText() const { return m_filterText; }
    void setFilterText(const QString &text);

    QModelIndex projectIndex() const;
    int gitRevision() const { return m_gitRevision; }
    QString gitSummary() const { return m_gitSummary; }
    bool filterTruncated() const { return m_filterTruncated.load(); }
    bool listTruncated() const { return m_listTruncated; }
    // Перечитать git-статус в фоне (QtConcurrent): `git status` на большом
    // дереве думает секунды, а вызывается он из UI-потока — и при открытии
    // проекта, и после каждой правки файла из дерева.
    Q_INVOKABLE void refreshGitStatus();
    // «Обновить» в шапке панели: события файлового вольера теряются (сеть,
    // чужие монтирования), и тогда дерево показывает старое до перезапуска.
    // Перечитывает корень и сбрасывает индекс путей проекта: без сброса новые
    // и исчезнувшие файлы не увидят ни палитра, ни поиск, ни агент до TTL.
    Q_INVOKABLE void refresh();

    // Дерево показывает только имена: у QFileSystemModel четыре колонки
    // (имя, размер, тип, дата), и TreeView рисовал делегат в каждой.
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;

    // Роли строки для делегата дерева. Данные приходят через модель, а НЕ
    // через TreeView.index(row, 0): QFileSystemModel шлёт layoutChanged на
    // каждое изменение на диске, и в момент перестройки дерева индекс,
    // собранный видом, указывал не на ту строку. Делегат, спросивший его в
    // этот момент (ответ git приходил ровно тогда), залипал на чужих
    // строках — проводник показывал домашний каталог вместо проекта.
    enum Role {
        GitStatusRole = Qt::UserRole + 100,
        IsDirRole,
        SizeTextRole,
    };
    QHash<int, QByteArray> roleNames() const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    // QFileSystemModel отдаёт содержимое каталога только по fetchMore, а
    // TreeView его не зовёт: раскрытая папка оставалась пустой — в ней были
    // видны лишь те имена, о которых модель уже знала по другим запросам.
    // Спрашивают строки каталога — значит, его раскрыли: просим загрузку.
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;

    Q_INVOKABLE QModelIndex indexForPath(const QString &path) const;
    // План «показать в дереве» (Alt+F1). Раскрытие узла виду мало: QFileSystemModel
    // грузит каталоги лениво, и раскрывать надо всю цепочку родителей — поэтому
    // решение принимает модель, а вид только раскрывает и прокручивает.
    // Возвращает {ok, path, ancestors, filtered, reason}: ancestors — абсолютные
    // пути папок от первого уровня проекта вниз до родителя файла (корень
    // раскрывать не надо, он и есть rootIndex дерева); filtered — путь внутри
    // корня, но прокси-индекс отсечён фильтром (вид снимет фильтр и повторит);
    // reason — почему не вышло, словами для человека (пусто при ok).
    Q_INVOKABLE QVariantMap revealPlan(const QString &path) const;
    Q_INVOKABLE void activate(const QModelIndex &index);
    // Надёжные пути для QML: индекс из делегата TreeView не всегда мапится.
    Q_INVOKABLE void activatePath(const QString &path);
    Q_INVOKABLE QVariantMap rowInfoByPath(const QString &path) const;

    Q_INVOKABLE bool isDir(const QModelIndex &index) const;
    Q_INVOKABLE QString sizeText(const QModelIndex &index) const;
    Q_INVOKABLE QString iconText(const QModelIndex &index) const;

    Q_INVOKABLE void createFolder(const QModelIndex &parentIndex, const QString &name);
    Q_INVOKABLE void createFile(const QModelIndex &parentIndex, const QString &name);
    Q_INVOKABLE void rename(const QModelIndex &item, const QString &newName);
    Q_INVOKABLE bool removeItem(const QModelIndex &item);
    // Удаление пачки (мультивыбор в дереве). Одна запись отмены на всю пачку:
    // «Вернуть» возвращает все строки, а не только последнюю. Возвращает,
    // сколько уехало в корзину.
    Q_INVOKABLE int removePaths(const QStringList &paths);
    // Вернуть можно последнее действие, которое уводит строки с прежнего места:
    // удаление в корзину и перенос. Запись у них одна — «Вернуть» в подсказке
    // относится к последнему действию, и второго «Вернуть» не бывает.
    // Копия, создание и переименование запись НЕ трогают: у них откат не
    // обещан, а уже записанному возврату они не мешают (сбой по дороге
    // отмены — это ответ словами, а не тишина).
    Q_PROPERTY(QString undoKind READ undoKind NOTIFY undoChanged) // remove | move | ""
    Q_PROPERTY(int undoCount READ undoCount NOTIFY undoChanged)
    // Первый путь записи: по нему подпись «Удалено: файл»/«Перенесено: файл».
    Q_PROPERTY(QString undoPath READ undoPath NOTIFY undoChanged)
    QString undoKind() const;
    int undoCount() const { return int(m_undoEntries.size()); }
    QString undoPath() const
    {
        return m_undoEntries.isEmpty() ? QString() : m_undoEntries.first().first;
    }
    Q_INVOKABLE bool
    undoLast(); // Перенос и копирование пачки — один вход на меню, клавиши и перетаскивание
    // в дереве (источник — мультивыбор selectedPaths). Возвращают число строк,
    // которым операция удалась; 0 — причина уходит в operationFailed.
    //
    // Пачка либо проходит целиком, либо не начинается: занятое имя, «папка
    // внутрь себя» и пропавший файл проверяются ДО первой операции
    // (transferRefusal), а сбой в середине откатывает уже сделанное.
    Q_INVOKABLE int movePaths(const QStringList &paths, const QString &targetDir);
    Q_INVOKABLE int copyPaths(const QStringList &paths, const QString &targetDir);
    // Бросок файлов извне (системный менеджер файлов, другой проводник): в
    // DragEvent приходят url, а модели нужны локальные пути — только
    // существующие и без повторов. Чужой url (http) отбрасывается молча: это
    // не файл, и копировать его некуда.
    Q_INVOKABLE QStringList localDropPaths(const QVariantList &urls) const;
    // Копия файлов извне в каталог проекта. От copyPaths одно отличие:
    // возвращает пути копий (панель открывает их, если включено
    // explorer.autoOpenDroppedFile), а не число строк. Пусто — причина уже
    // сказана в operationFailed, как у броска строк дерева.
    Q_INVOKABLE QStringList importPaths(const QStringList &paths, const QString &targetDir);
    // Пусто — бросать можно; иначе причина словами. Тем же правилом живут
    // movePaths/copyPaths: проверка в одном месте, а не в двух.
    Q_INVOKABLE QString transferRefusal(const QStringList &paths, const QString &targetDir) const;
    Q_INVOKABLE QString dirPathOf(const QModelIndex &item) const;
    Q_INVOKABLE QString pathOf(const QModelIndex &item) const;
    Q_INVOKABLE QString nameOf(const QModelIndex &item) const;
    // Каталог, в котором лежит путь (для «создать рядом с файлом»):
    // QFileInfo::absolutePath без лишнего перехода в QML.
    Q_INVOKABLE QString parentPathOf(const QString &path) const;
    Q_INVOKABLE bool openInSystem(const QModelIndex &item) const;
    Q_INVOKABLE bool openPathInSystem(const QString &path) const;

    // Одна выборка на строку делегата вместо трёх isDir/pathOf/nameOf:
    // в QML избегаем трёх переходов через границу C++ на каждый ребинд.
    Q_INVOKABLE QVariantMap rowInfo(const QModelIndex &index) const;

    // Плоский список файлов проекта для палитры (Ctrl+P). Дерево для неё не
    // годится: TreeView отдаёт только раскрытые узлы, а искать надо по всему
    // проекту. Обход синхронный — на больших репозиториях это заметно, поэтому
    // есть потолок limit и пропуск каталогов сборки. Не const: сообщает
    // наружу, что индекс путей урезан (listTruncated).
    Q_INVOKABLE QVariantList listFiles(const QString &needle = QString(), int limit = 500);

signals:
    void rootPathChanged();
    void filterTextChanged();
    void projectIndexChanged();
    void gitStatusChanged();
    void fileActivated(const QString &path);
    void operationFailed(const QString &message);
    // Сообщают контроллеру, что открытый документ больше не соответствует диску.
    void itemCreated(const QString &path);
    void itemRenamed(const QString &oldPath, const QString &newPath);
    void itemRemoved(const QString &path);
    void filterTruncatedChanged();
    void listTruncatedChanged();
    void undoChanged();

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override;
    // Папки всегда выше файлов на одном уровне, внутри группы — по имени.
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override;

private slots:
    void onDirectoryLoaded(const QString &dir);

private:
    int transferPaths(const QStringList &paths, const QString &targetDir, bool move);
    QModelIndex sourceOf(const QModelIndex &proxyIndex) const;
    QModelIndex proxyIndexAt(int row) const;
    bool rowMatchesRecursive(const QModelIndex &sourceIndex, int depth) const;
    void refreshDir(const QString &dir);
    // Пересобрать снимок .gitignore корня (смена проекта, «Обновить») и
    // пересчитать видимость строк.
    void reloadIgnoreRules();
    // Отложенный перезапуск: несколько правок подряд (создали файл, переименовали)
    // не должны значить три `git status` подряд.
    void scheduleGitRefresh(int delayMs);

    QFileSystemModel *m_fs = nullptr;
    // Прокси-индекс корня НЕЛЬЗЯ хранить: invalidateFilter() его убивает,
    // а TreeView.rootIndex продолжает на него указывать. Отсюда SEGV
    // в QSortFilterProxyModel::parent(). Держим путь и считаем индекс на месте.
    QString m_rootPath;
    QString m_filterText;
    // Абсолютный путь -> однобуквенный код (см. GitStatus). Пишется только из
    // UI-потока (после finished watcher-а), поэтому rowInfo() читает без мьютекса.
    QHash<QString, QString> m_gitStatus;
    // Снимок правил .gitignore проекта (см. IgnoreRules): собран для корня, а
    // проверяется только по имени строки — фильтр зовётся и из рабочих потоков,
    // где путь из QFileSystemModel читать нельзя. Обновляется там же, где
    // корень и «Обновить».
    QSharedPointer<const IgnoreRules> m_ignore;
    QString m_gitSummary;
    int m_gitRevision = 0;
    bool m_gitBusy = false;
    bool m_gitPending = false;
    QTimer *m_gitDelay = nullptr;
    // Внешние правки репозитория (git add/checkout/commit из терминала)
    // приходят не через модель, а наблюдением за .git — см. GitStatus::Watcher.
    GitStatus::Watcher *m_gitWatcher = nullptr;

    // filterAcceptsRow — const, но обход папок нужно ограничивать по бюджету:
    // mutable, чтобы не заводить из-за счётчика неконстантный API.
    // atomic: Qt 6 зовёт фильтр из нескольких потоков прокси-модели, и
    // обычный int при --  в двух потоках уводит бюджет в минус без остановки.
    mutable std::atomic<int> m_filterVisitBudget{0};
    // Обход фильтра остановился на бюджете или глубине: результат неполный.
    mutable std::atomic<bool> m_filterTruncated{false};
    bool m_listTruncated = false;
    // Запись отмены: пара читается как «где строке место» -> «где она сейчас».
    // У корзины это (место на диске, файл в корзине), у переноса — (откуда
    // уехало, куда приехало). Пачка уходит и возвращается одним вызовом.
    enum class UndoKind { None, Trash, Move };
    void setUndo(UndoKind kind, const QVector<QPair<QString, QString>> &entries);

    UndoKind m_undoKind = UndoKind::None;
    QVector<QPair<QString, QString>> m_undoEntries;
};
