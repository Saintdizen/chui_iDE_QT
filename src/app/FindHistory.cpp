#include "app/FindHistory.h"

#include "app/PrivateFiles.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSaveFile>
#include <QStandardPaths>

namespace {

// Одно правило на все входы: пустые, слишком длинные, дубли и хвост за
// потолком срезаются и при записи, и при чтении. Две копии этого правила
// разошлись бы — а файл правят руками, когда история ведёт себя странно.
QStringList normalized(const QStringList &entries)
{
    QStringList result;
    result.reserve(qMin(entries.size(), int(FindHistory::kMaxEntries)));
    for (const QString &entry : entries) {
        // Вставленный кусок файла запросом не является: он вытеснил бы десяток
        // настоящих.
        if (entry.trimmed().isEmpty() || entry.size() > FindHistory::kMaxLength)
            continue;
        if (result.contains(entry))
            continue;
        result.append(entry);
        if (result.size() >= FindHistory::kMaxEntries)
            break;
    }
    return result;
}

} // namespace

QString FindHistory::filePath()
{
    // CHUI_FIND_JSON — отдельный файл: тесты и смоук не должны трогать боевой
    // (и наоборот).
    const QString override = qEnvironmentVariable("CHUI_FIND_JSON");
    if (!override.isEmpty())
        return override;

    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return dir + QStringLiteral("/find.json");
}

QStringList FindHistory::remember(const QStringList &entries, const QString &needle)
{
    // Пробелы по краям не обрезаются: в запросе они часть запроса, и поиск
    // «x » отличается от «x». Отбрасывается только строка из одних пробелов.
    QStringList all;
    all.append(needle);
    all.append(entries);
    return normalized(all);
}

QString FindHistory::toJson(const QStringList &entries)
{
    QJsonObject root;
    root.insert(QStringLiteral("version"), kVersion);
    root.insert(QStringLiteral("entries"), QJsonArray::fromStringList(normalized(entries)));
    // Indented, а не Compact: файл читают глазами, когда история начала
    // подставлять не то, что искали.
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

bool FindHistory::fromJson(const QString &json, QStringList *entries, QString *error)
{
    if (entries)
        entries->clear();
    if (json.isEmpty()) {
        if (error)
            *error = QStringLiteral("История поиска пуста");
        return false;
    }

    QJsonParseError parse{};
    const QJsonDocument document = QJsonDocument::fromJson(json.toUtf8(), &parse);
    if (document.isNull() || !document.isObject()) {
        if (error) {
            *error = QStringLiteral("История поиска не разобрана: %1")
                         .arg(parse.error == QJsonParseError::NoError
                                  ? QStringLiteral("ожидался объект JSON")
                                  : parse.errorString());
        }
        return false;
    }

    const QJsonObject root = document.object();
    const int version = root.value(QStringLiteral("version")).toInt(0);
    if (version != kVersion) {
        if (error) {
            *error = QStringLiteral("История поиска версии %1 — ожидалась %2")
                         .arg(version)
                         .arg(kVersion);
        }
        return false;
    }

    const QJsonValue list = root.value(QStringLiteral("entries"));
    if (!list.isArray()) {
        if (error)
            *error = QStringLiteral("История поиска без списка строк");
        return false;
    }

    QStringList read;
    const QJsonArray array = list.toArray();
    read.reserve(array.size());
    for (const QJsonValue &value : array) {
        // Не строка — значит, файл правили руками и ошиблись: пропускаем, а не
        // отказываемся от всей истории.
        if (value.isString())
            read.append(value.toString());
    }
    if (entries)
        *entries = normalized(read);
    return true;
}

bool FindHistory::write(const QString &json, QString *error)
{
    const QString path = filePath();
    const QString dirPath = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(dirPath)) {
        if (error)
            *error = QStringLiteral("Не удалось создать каталог %1").arg(dirPath);
        return false;
    }
    // Каталог — до записи: QSaveFile пишет новый файл по umask, и права нужны
    // на каталог тоже, иначе 0600 у файла не мешает узнать, где он лежит.
    PrivateFiles::keepOwnerOnly(dirPath, true);

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QStringLiteral("Не удалось открыть %1: %2").arg(path, file.errorString());
        return false;
    }
    if (file.write(json.toUtf8()) < 0 || !file.commit()) {
        if (error)
            *error = QStringLiteral("Не удалось записать %1: %2").arg(path, file.errorString());
        return false;
    }
    // Права — уже на готовый файл: до commit() его ещё нет.
    PrivateFiles::keepOwnerOnly(path, false);
    return true;
}

bool FindHistory::load(QStringList *entries, QString *error)
{
    if (entries)
        entries->clear();
    const QString path = filePath();
    QFile file(path);
    // Истории ещё нет — не ошибка: панель откроется с пустым полем.
    if (!file.exists())
        return false;
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("Не удалось прочитать историю поиска %1: %2")
                         .arg(path, file.errorString());
        return false;
    }
    return fromJson(QString::fromUtf8(file.readAll()), entries, error);
}

bool FindHistory::save(const QStringList &entries, QString *error)
{
    return write(toJson(entries), error);
}
