#include "project/FileTreeModel.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QDesktopServices>
#include <QUrl>
#include <QLocale>

FileTreeModel::FileTreeModel(QObject *parent)
    : QSortFilterProxyModel(parent)
    , m_fs(new QFileSystemModel(this))
{
    m_fs->setFilter(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
    m_fs->setReadOnly(true);

    setSourceModel(m_fs);
    setDynamicSortFilter(true);

    // QFileSystemModel грузит папки в фоне: корневой индекс становится годным
    // только после directoryLoaded, иначе TreeView.rootIndex пуст и дерево
    // не рисуется.
    connect(m_fs, &QFileSystemModel::directoryLoaded,
            this, &FileTreeModel::onDirectoryLoaded);
}

void FileTreeModel::onDirectoryLoaded(const QString &dir)
{
    if (m_rootPath.isEmpty() || QDir(dir) != QDir(m_rootPath))
        return;

    const QModelIndex srcRoot = m_fs->index(m_rootPath);
    const QModelIndex proxied = srcRoot.isValid() ? mapFromSource(srcRoot) : QModelIndex();
    if (proxied != m_projectIndex) {
        m_projectIndex = proxied;
        emit projectIndexChanged();
    }
}

void FileTreeModel::setRootPath(const QString &path)
{
    if (m_rootPath == path)
        return;
    m_rootPath = path;
    // setRootPath асинхронный: строки придут после directoryLoaded.
    m_fs->setRootPath(path);

    // Корневой индекс для TreeView. QFileSystemModel заполняет папку в фоне,
    // поэтому индекс обновляется в onDirectoryLoaded().
    const QModelIndex srcRoot = m_fs->index(path);
    m_projectIndex = srcRoot.isValid() ? mapFromSource(srcRoot) : QModelIndex();

    invalidateFilter();
    emit rootPathChanged();
    emit projectIndexChanged();
}

void FileTreeModel::setFilterText(const QString &text)
{
    if (m_filterText == text)
        return;
    m_filterText = text;
    invalidateFilter();
    emit filterTextChanged();
}

bool FileTreeModel::filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const
{
    if (m_filterText.isEmpty())
        return true;

    const QModelIndex idx = m_fs->index(sourceRow, 0, sourceParent);
    if (!idx.isValid())
        return false;

    // Папки пропускаем всегда — иначе до совпавшего файла не добраться.
    if (m_fs->isDir(idx))
        return true;

    return m_fs->fileName(idx).contains(m_filterText, Qt::CaseInsensitive);
}

QModelIndex FileTreeModel::sourceOf(const QModelIndex &proxyIndex) const
{
    return mapToSource(proxyIndex);
}

QModelIndex FileTreeModel::indexForPath(const QString &path) const
{
    if (path.isEmpty())
        return {};
    return mapFromSource(m_fs->index(path));
}

void FileTreeModel::activate(const QModelIndex &index)
{
    const QString path = pathOf(index);
    if (!path.isEmpty())
        emit fileActivated(path);
}

// --- данные для делегата ----------------------------------------------------

QString FileTreeModel::pathOf(const QModelIndex &item) const
{
    const QModelIndex src = sourceOf(item);
    return src.isValid() ? m_fs->filePath(src) : QString();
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
    const qint64 bytes = QFileInfo(m_fs->filePath(src)).size();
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
    if (!QDir(dir).mkdir(name))
        emit operationFailed(tr("Не удалось создать папку: %1").arg(name));
}

void FileTreeModel::createFile(const QModelIndex &parentIndex, const QString &name)
{
    const QString dir = dirPathOf(parentIndex);
    if (name.trimmed().isEmpty()) {
        emit operationFailed(tr("Имя файла пустое"));
        return;
    }
    QFile file(QDir(dir).filePath(name));
    if (!file.open(QIODevice::WriteOnly)) {
        emit operationFailed(tr("Не удалось создать файл: %1").arg(name));
        return;
    }
    file.close();
}

void FileTreeModel::rename(const QModelIndex &item, const QString &newName)
{
    const QString oldPath = pathOf(item);
    if (oldPath.isEmpty() || newName.trimmed().isEmpty())
        return;
    if (newName == QFileInfo(oldPath).fileName())
        return;
    const QString newPath = QFileInfo(oldPath).dir().filePath(newName);
    if (!QFile::rename(oldPath, newPath))
        emit operationFailed(tr("Не удалось переименовать: %1").arg(oldPath));
}

bool FileTreeModel::removeItem(const QModelIndex &item)
{
    const QString path = pathOf(item);
    if (path.isEmpty())
        return false;
    const QFileInfo info(path);
    const bool ok = info.isDir() ? QDir(path).removeRecursively() : QFile::remove(path);
    if (!ok)
        emit operationFailed(tr("Не удалось удалить: %1").arg(path));
    return ok;
}

bool FileTreeModel::openInSystem(const QModelIndex &item) const
{
    const QString path = pathOf(item);
    if (path.isEmpty())
        return false;
    return QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}
