#include "ai/ChatThreads.h"

#include "app/PrivateFiles.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>

namespace ChatThreads {
namespace {

// Имя файла — и есть id разговора: он приходит из QML при переключении и
// удалении, поэтому проверяется, а не подставляется в путь как есть.
bool validId(const QString &id)
{
    if (id.isEmpty() || id.size() > 96)
        return false;
    for (const QChar character : id) {
        if (!character.isLetterOrNumber() && character != QLatin1Char('-') &&
            character != QLatin1Char('_')) {
            return false;
        }
    }
    return true;
}

} // namespace

QString dirPath()
{
    // CHUI_HISTORY_DIR — подмена каталога истории для тестов и замеров.
    // Подкаталог threads: рядом со снимками правок, но не вместе с ними.
    const QString override = qEnvironmentVariable("CHUI_HISTORY_DIR");
    if (!override.isEmpty())
        return override + QStringLiteral("/threads");
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) +
           QStringLiteral("/chat");
}

QString path(const QString &id)
{
    if (!validId(id))
        return QString();
    return dirPath() + QLatin1Char('/') + id + QStringLiteral(".json");
}

QStringList ids()
{
    const QDir dir(dirPath());
    if (!dir.exists())
        return {};

    QStringList list;
    // Сортировка по времени изменения: последний разговор — первым. Папки и
    // чужие файлы в каталоге пропускаем: там могут оказаться снимки.
    const QFileInfoList files =
        dir.entryInfoList({QStringLiteral("*.json")}, QDir::Files, QDir::Time);
    for (const QFileInfo &file : files) {
        const QString id = file.completeBaseName();
        if (validId(id))
            list.append(id);
    }
    return list;
}

QJsonObject read(const QString &id, QString *error)
{
    const QString file = path(id);
    if (file.isEmpty()) {
        if (error)
            *error = QStringLiteral("негодный id разговора: %1").arg(id);
        return {};
    }
    QFile in(file);
    if (!in.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("%1 не читается: %2").arg(file, in.errorString());
        return {};
    }
    // Потолок чтения: файл разговора пишем мы сами, но каталог истории может
    // оказаться чужим — гигабайт в память оттуда тянуть незачем.
    constexpr qint64 kReadLimit = 16 * 1024 * 1024;
    const QByteArray raw = in.read(kReadLimit);
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(raw, &parseError);
    if (document.isNull() || !document.isObject()) {
        if (error) {
            *error = QStringLiteral("разговор %1 испорчен: %2").arg(id, parseError.errorString());
        }
        return {};
    }
    return document.object();
}

bool write(const QString &id, const QJsonObject &root, QString *error)
{
    const QString file = path(id);
    if (file.isEmpty()) {
        if (error)
            *error = QStringLiteral("негодный id разговора: %1").arg(id);
        return false;
    }
    if (!QDir().mkpath(dirPath())) {
        if (error)
            *error = QStringLiteral("каталог разговоров не создался: %1").arg(dirPath());
        return false;
    }
    // В файле разговора лежит вся переписка: вопросы, ответы и вывод команд.
    // umask 022 дал бы каталогу 0755, а файлу — 0644: только владелец.
    PrivateFiles::keepOwnerOnly(dirPath(), true);

    QSaveFile out(file);
    if (!out.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QStringLiteral("%1 не записался: %2").arg(file, out.errorString());
        return false;
    }
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Compact);
    if (out.write(bytes) != bytes.size() || !out.commit()) {
        if (error)
            *error = QStringLiteral("%1 не записался: %2").arg(file, out.errorString());
        return false;
    }
    // QSaveFile создаёт файл заново, поэтому права ставятся после commit: до
    // него на диске лежал прежний файл (или ничего).
    PrivateFiles::keepOwnerOnly(file, false);
    return true;
}

bool remove(const QString &id)
{
    const QString file = path(id);
    if (file.isEmpty() || !QFile::exists(file))
        return false;
    return QFile::remove(file);
}

QString formatStamp(const QString &iso)
{
    const QDateTime stamp = QDateTime::fromString(iso, Qt::ISODate);
    if (!stamp.isValid())
        return {};
    // Локальное время: в списке разговоров человек ищет «когда это было», а
    // не UTC из файла.
    return stamp.toLocalTime().toString(QStringLiteral("dd.MM HH:mm"));
}

} // namespace ChatThreads
