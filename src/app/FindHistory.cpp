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
//
// keepWhitespace — для замен: «x» → « » это настоящая правка, а запрос из
// одних пробелов искать нечего. Полностью пустая строка отбрасывается в обоих
// случаях: подставлять в пустое поле нечего.
QStringList normalized(const QStringList &entries, bool keepWhitespace)
{
    QStringList result;
    result.reserve(qMin(entries.size(), int(FindHistory::kMaxEntries)));
    for (const QString &entry : entries) {
        const bool empty = keepWhitespace ? entry.isEmpty() : entry.trimmed().isEmpty();
        if (empty || entry.size() > FindHistory::kMaxLength)
            continue;
        if (result.contains(entry))
            continue;
        result.append(entry);
        if (result.size() >= FindHistory::kMaxEntries)
            break;
    }
    return result;
}

// Список строк из JSON. Не строка — значит, файл правили руками и ошиблись:
// пропускаем, а не отказываемся от всей истории.
QStringList stringsIn(const QJsonValue &value)
{
    QStringList read;
    const QJsonArray array = value.toArray();
    read.reserve(array.size());
    for (const QJsonValue &item : array) {
        if (item.isString())
            read.append(item.toString());
    }
    return read;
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

FindHistory::Lists FindHistory::remember(const Lists &lists, const QString &needle)
{
    // Пробелы по краям не обрезаются: в запросе они часть запроса, и поиск
    // «x » отличается от «x». Отбрасывается только строка из одних пробелов.
    QStringList all;
    all.append(needle);
    all.append(lists.searches);
    Lists kept = lists;
    kept.searches = normalized(all, false);
    return kept;
}

FindHistory::Lists FindHistory::rememberReplace(const Lists &lists, const QString &replacement)
{
    QStringList all;
    all.append(replacement);
    all.append(lists.replacements);
    Lists kept = lists;
    kept.replacements = normalized(all, true);
    return kept;
}

QString FindHistory::toJson(const Lists &lists)
{
    QJsonObject root;
    root.insert(QStringLiteral("version"), kVersion);
    // «entries» — имя из версии 1, когда список был один: смена имени сломала
    // бы чтение старых файлов ради красоты.
    root.insert(QStringLiteral("entries"),
                QJsonArray::fromStringList(normalized(lists.searches, false)));
    root.insert(QStringLiteral("replacements"),
                QJsonArray::fromStringList(normalized(lists.replacements, true)));
    // Indented, а не Compact: файл читают глазами, когда история начала
    // подставлять не то, что искали.
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

bool FindHistory::fromJson(const QString &json, Lists *lists, QString *error)
{
    if (lists)
        *lists = Lists{};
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
    // Старая версия — не чужой формат: в ней был один список, второй пуст.
    if (version < kOldestVersion || version > kVersion) {
        if (error) {
            *error = QStringLiteral("История поиска версии %1 — ожидалась %2")
                         .arg(version)
                         .arg(kVersion);
        }
        return false;
    }

    const QJsonValue entries = root.value(QStringLiteral("entries"));
    if (!entries.isArray()) {
        if (error)
            *error = QStringLiteral("История поиска без списка строк");
        return false;
    }

    // Замен в версии 1 не было вовсе: отсутствующий список — пустой, а не
    // испорченный файл. Если он есть, но не массив — вот это уже порча.
    const QJsonValue replacements = root.value(QStringLiteral("replacements"));
    if (!replacements.isUndefined() && !replacements.isNull() && !replacements.isArray()) {
        if (error)
            *error = QStringLiteral("История замены без списка строк");
        return false;
    }

    Lists read;
    read.searches = normalized(stringsIn(entries), false);
    read.replacements = normalized(stringsIn(replacements), true);
    if (lists)
        *lists = read;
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

bool FindHistory::load(Lists *lists, QString *error)
{
    if (lists)
        *lists = Lists{};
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
    return fromJson(QString::fromUtf8(file.readAll()), lists, error);
}

bool FindHistory::save(const Lists &lists, QString *error)
{
    return write(toJson(lists), error);
}
