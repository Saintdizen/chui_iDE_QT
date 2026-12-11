#include "app/SessionSnapshot.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSaveFile>
#include <QStandardPaths>

QString SessionSnapshot::filePath()
{
    // CHUI_SESSION_JSON — отдельный файл: тесты и смоук не должны трогать
    // боевой снимок (и наоборот — снимок разработчика не должен подменять
    // проверку).
    const QString override = qEnvironmentVariable("CHUI_SESSION_JSON");
    if (!override.isEmpty())
        return override;

    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return dir + QStringLiteral("/session.json");
}

bool SessionSnapshot::needsText(const QString &path, bool modified)
{
    // Вкладка без файла: текста нет больше нигде, читать нечего.
    // Изменённая вкладка: в буфере расходится с файлом — только он и спасает
    // несохранённое. Чистая вкладка восстанавливается чтением с диска.
    return path.isEmpty() || modified;
}

QString SessionSnapshot::toJson(const Session &session, const SessionLimits &limits)
{
    QJsonArray entries;
    qint64 total = 0;
    int stored = 0;
    int droppedEntries = 0;
    for (const Entry &entry : session.entries) {
        if (stored >= qMax(0, limits.maxEntries)) {
            // Считаем то, что действительно не влезло: об этом будет сказано
            // словами при восстановлении, а не только числом вкладок.
            ++droppedEntries;
            continue;
        }

        QJsonObject item;
        if (!entry.path.isEmpty())
            item.insert(QStringLiteral("path"), entry.path);
        if (!entry.displayName.isEmpty())
            item.insert(QStringLiteral("name"), entry.displayName);

        // Текст — только если он нужен вкладке и влезает в потолки. Пустой
        // текст «Безымянного» пишется тоже: вкладка должна вернуться пустой,
        // а не превратиться в чтение с диска (читать нечего).
        const QByteArray utf8 = entry.hasText ? entry.text.toUtf8() : QByteArray();
        bool keepText = entry.hasText;
        if (keepText &&
            (utf8.size() > limits.maxTextBytes ||
             total + qint64(utf8.size()) > limits.maxTotalBytes)) {
            keepText = false;
        }
        if (keepText) {
            item.insert(QStringLiteral("text"), entry.text);
            total += utf8.size();
        } else if (entry.hasText) {
            item.insert(QStringLiteral("droppedText"), true);
        }

        // Флаги пишем только включёнными: у обычного LF-файла без BOM нечего
        // объяснять, и снимок от этого короче.
        if (entry.bom)
            item.insert(QStringLiteral("bom"), true);
        if (entry.crlf)
            item.insert(QStringLiteral("crlf"), true);
        if (entry.modified)
            item.insert(QStringLiteral("modified"), true);
        if (entry.line > 0)
            item.insert(QStringLiteral("line"), entry.line);
        if (entry.column > 0)
            item.insert(QStringLiteral("column"), entry.column);

        entries.append(item);
        ++stored;
    }

    QJsonObject root;
    root.insert(QStringLiteral("version"), kVersion);
    if (!session.projectPath.isEmpty())
        root.insert(QStringLiteral("project"), session.projectPath);
    root.insert(QStringLiteral("active"), session.activeIndex);
    if (droppedEntries > 0)
        root.insert(QStringLiteral("dropped"), droppedEntries);
    root.insert(QStringLiteral("entries"), entries);
    // Indented, а не Compact: снимок читают глазами, когда разбираются, почему
    // вкладки вернулись не те.
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

bool SessionSnapshot::fromJson(const QString &json, Session *session, QString *error)
{
    if (session)
        *session = Session();
    if (json.isEmpty()) {
        if (error)
            *error = QStringLiteral("Снимок сессии пуст");
        return false;
    }

    QJsonParseError parse{};
    const QJsonDocument document = QJsonDocument::fromJson(json.toUtf8(), &parse);
    if (document.isNull() || !document.isObject()) {
        if (error) {
            *error = QStringLiteral("Снимок сессии не разобран: %1")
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
            *error = QStringLiteral("Снимок сессии версии %1 — ожидалась %2")
                         .arg(version)
                         .arg(kVersion);
        }
        return false;
    }

    Session parsed;
    parsed.projectPath = root.value(QStringLiteral("project")).toString();
    parsed.droppedEntries = qMax(0, root.value(QStringLiteral("dropped")).toInt(0));
    const QJsonArray entries = root.value(QStringLiteral("entries")).toArray();
    parsed.entries.reserve(entries.size());
    for (const QJsonValue &value : entries) {
        const QJsonObject item = value.toObject();
        Entry entry;
        entry.path = item.value(QStringLiteral("path")).toString();
        entry.displayName = item.value(QStringLiteral("name")).toString();
        entry.hasText = item.contains(QStringLiteral("text"));
        entry.text = item.value(QStringLiteral("text")).toString();
        entry.textDropped = item.value(QStringLiteral("droppedText")).toBool(false);
        entry.bom = item.value(QStringLiteral("bom")).toBool(false);
        entry.crlf = item.value(QStringLiteral("crlf")).toBool(false);
        entry.modified = item.value(QStringLiteral("modified")).toBool(false);
        entry.line = qMax(0, item.value(QStringLiteral("line")).toInt(0));
        entry.column = qMax(0, item.value(QStringLiteral("column")).toInt(0));
        // Строка без пути, без имени и без текста — не вкладка, а след
        // испорченного файла: восстанавливать нечего.
        if (entry.path.isEmpty() && entry.displayName.isEmpty() && !entry.hasText)
            continue;
        parsed.entries.append(entry);
    }

    parsed.activeIndex = root.value(QStringLiteral("active")).toInt(-1);
    if (!parsed.entries.isEmpty() &&
        (parsed.activeIndex < 0 || parsed.activeIndex >= parsed.entries.size())) {
        // Активная вкладка могла закрыться до записи снимка: открываем первую,
        // а не ничего.
        parsed.activeIndex = 0;
    }
    if (session)
        *session = parsed;
    return true;
}

bool SessionSnapshot::write(const QString &json, QString *error)
{
    const QString path = filePath();
    const QString dir = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(dir)) {
        if (error)
            *error = QStringLiteral("Не удалось создать каталог снимка: %1").arg(dir);
        return false;
    }

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) {
            *error = QStringLiteral("Не удалось записать снимок сессии %1: %2")
                         .arg(path, file.errorString());
        }
        return false;
    }
    const QByteArray bytes = json.toUtf8();
    if (file.write(bytes) != bytes.size()) {
        if (error)
            *error = QStringLiteral("Ошибка записи снимка сессии %1").arg(path);
        file.cancelWriting();
        return false;
    }
    // Атомарно: снимок, записанный наполовину, хуже отсутствующего — его
    // разбор на старте дал бы «испорчен» вместо вкладок.
    if (!file.commit()) {
        if (error) {
            *error = QStringLiteral("Ошибка сохранения снимка сессии %1: %2")
                         .arg(path, file.errorString());
        }
        return false;
    }
    return true;
}

bool SessionSnapshot::save(const Session &session, QString *error, const SessionLimits &limits)
{
    return write(toJson(session, limits), error);
}

bool SessionSnapshot::load(Session *session, QString *error)
{
    if (session)
        *session = Session();
    const QString path = filePath();
    QFile file(path);
    if (!file.exists())
        return false; // снимка нет — восстанавливать нечего, это не ошибка
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = QStringLiteral("Не удалось прочитать снимок сессии %1: %2")
                         .arg(path, file.errorString());
        }
        return false;
    }
    const QString json = QString::fromUtf8(file.readAll());
    file.close();
    return fromJson(json, session, error);
}
