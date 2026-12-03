#include "app/ClipboardHelper.h"

#include <QClipboard>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMimeData>
#include <QUrl>
#include <QVariantMap>

ClipboardHelper::ClipboardHelper(QObject *parent)
    : QObject(parent)
{
}

QVariantList ClipboardHelper::files() const
{
    QVariantList files;

    const QClipboard *clipboard = QGuiApplication::clipboard();
    const QMimeData *mime = clipboard ? clipboard->mimeData() : nullptr;
    if (!mime || !mime->hasUrls())
        return files;

    const QList<QUrl> urls = mime->urls();
    for (const QUrl &url : urls) {
        if (!url.isLocalFile())
            continue;
        const QFileInfo info(url.toLocalFile());
        if (!info.isFile() || !info.isReadable())
            continue;

        QVariantMap file;
        file.insert(QStringLiteral("name"), info.fileName());
        file.insert(QStringLiteral("path"), info.absoluteFilePath());
        files.append(file);
    }
    return files;
}
