#pragma once

#include <atomic>
#include <QFileSystemModel>
#include <QSortFilterProxyModel>
#include <QQmlEngine>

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

public:
    explicit FileTreeModel(QObject *parent = nullptr);

    QString rootPath() const { return m_rootPath; }
    void setRootPath(const QString &path);

    QString filterText() const { return m_filterText; }
    void setFilterText(const QString &text);

    QModelIndex projectIndex() const;

    // Дерево показывает только имена: у QFileSystemModel четыре колонки
    // (имя, размер, тип, дата), и TreeView рисовал делегат в каждой.
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;

    Q_INVOKABLE QModelIndex indexForPath(const QString &path) const;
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

    QFileSystemModel *m_fs = nullptr;
    // Прокси-индекс корня НЕЛЬЗЯ хранить: invalidateFilter() его убивает,
    // а TreeView.rootIndex продолжает на него указывать. Отсюда SEGV
    // в QSortFilterProxyModel::parent(). Держим путь и считаем индекс на месте.
    QString m_rootPath;
    QString m_filterText;

    // filterAcceptsRow — const, но обход папок нужно ограничивать по бюджету:
    // mutable, чтобы не заводить из-за счётчика неконстантный API.
    // atomic: Qt 6 зовёт фильтр из нескольких потоков прокси-модели, и
    // обычный int при --  в двух потоках уводит бюджет в минус без остановки.
    mutable std::atomic<int> m_filterVisitBudget{0};
};
