#pragma once

#include <atomic>
#include <QFileSystemModel>
#include <QHash>
#include <QSortFilterProxyModel>
#include <QQmlEngine>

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

public:
    explicit FileTreeModel(QObject *parent = nullptr);

    QString rootPath() const { return m_rootPath; }
    void setRootPath(const QString &path);

    QString filterText() const { return m_filterText; }
    void setFilterText(const QString &text);

    QModelIndex projectIndex() const;
    int gitRevision() const { return m_gitRevision; }
    QString gitSummary() const { return m_gitSummary; }
    // Перечитать git-статус в фоне (QtConcurrent): `git status` на большом
    // дереве думает секунды, а вызывается он из UI-потока — и при открытии
    // проекта, и после каждой правки файла из дерева.
    Q_INVOKABLE void refreshGitStatus();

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
    QVariant data(const QModelIndex &index,
                  int role = Qt::DisplayRole) const override;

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
    Q_INVOKABLE QString dirPathOf(const QModelIndex &item) const;
    Q_INVOKABLE QString pathOf(const QModelIndex &item) const;
    Q_INVOKABLE QString nameOf(const QModelIndex &item) const;
    Q_INVOKABLE bool openInSystem(const QModelIndex &item) const;
    Q_INVOKABLE bool openPathInSystem(const QString &path) const;

    // Одна выборка на строку делегата вместо трёх isDir/pathOf/nameOf:
    // в QML избегаем трёх переходов через границу C++ на каждый ребинд.
    Q_INVOKABLE QVariantMap rowInfo(const QModelIndex &index) const;

    // Плоский список файлов проекта для палитры (Ctrl+P). Дерево для неё не
    // годится: TreeView отдаёт только раскрытые узлы, а искать надо по всему
    // проекту. Обход синхронный — на больших репозиториях это заметно, поэтому
    // есть потолок limit и пропуск каталогов сборки.
    Q_INVOKABLE QVariantList listFiles(const QString &needle = QString(), int limit = 500) const;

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

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override;
    // Папки всегда выше файлов на одном уровне, внутри группы — по имени.
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override;

private slots:
    void onDirectoryLoaded(const QString &dir);

private:
    QModelIndex sourceOf(const QModelIndex &proxyIndex) const;
    QModelIndex proxyIndexAt(int row) const;
    bool rowMatchesRecursive(const QModelIndex &sourceIndex, int depth) const;
    void refreshDir(const QString &dir);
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
};
