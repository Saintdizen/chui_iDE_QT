#pragma once

#include <QSortFilterProxyModel>
#include <QFileSystemModel>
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

    QModelIndex projectIndex() const { return m_projectIndex; }

    Q_INVOKABLE QModelIndex indexForPath(const QString &path) const;
    Q_INVOKABLE void activate(const QModelIndex &index);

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

signals:
    void rootPathChanged();
    void filterTextChanged();
    void projectIndexChanged();
    void fileActivated(const QString &path);
    void operationFailed(const QString &message);

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override;

private slots:
    void onDirectoryLoaded(const QString &dir);

private:
    QModelIndex sourceOf(const QModelIndex &proxyIndex) const;

    QFileSystemModel *m_fs = nullptr;
    QModelIndex m_projectIndex;
    QString m_rootPath;
    QString m_filterText;
};
