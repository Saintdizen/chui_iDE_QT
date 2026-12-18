#include "app/RecentProjects.h"

#include "app/SettingsFile.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSaveFile>

namespace {

// Версия формата: понадобится, если у записи появится что-то кроме пути
// (например, время открытия) — старый файл тогда читается, а не считается
// испорченным.
constexpr int kFormatVersion = 1;

// Путь одной записью: без хвостового «/» и без «..». Один и тот же проект
// приходит из argv, из диалога выбора папки и из прошлой записи по-разному —
// без чистки он занял бы в списке три строки.
QString normalize(const QString &path)
{
    if (path.isEmpty())
        return {};
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

} // namespace

QString RecentProjects::filePath()
{
    return SettingsFile::path("CHUI_RECENT_PROJECTS_JSON",
                              QStringLiteral("recent-projects.json"));
}

QStringList RecentProjects::load(QString *error)
{
    const QString path = filePath();
    QFile file(path);
    if (!file.exists())
        return {};
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = QStringLiteral("Не удалось прочитать список проектов %1: %2")
                         .arg(path, file.errorString());
        }
        return {};
    }

    QJsonParseError parse{};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject()) {
        if (error) {
            *error = QStringLiteral("Список проектов %1 испорчен: %2")
                         .arg(path, parse.error == QJsonParseError::NoError
                                        ? QStringLiteral("ожидался объект JSON")
                                        : parse.errorString());
        }
        return {};
    }

    const QJsonObject root = document.object();
    // Чужая версия — не наша история: молча принять её значило бы отдать
    // меню пути, которых мы не понимаем.
    const int version = root.value(QStringLiteral("version")).toInt(0);
    if (version != kFormatVersion) {
        if (error) {
            *error = QStringLiteral("Список проектов %1: неизвестная версия формата %2")
                         .arg(path, QString::number(version));
        }
        return {};
    }

    QStringList result;
    const QJsonArray entries = root.value(QStringLiteral("projects")).toArray();
    for (const QJsonValue &value : entries) {
        const QString entry = normalize(value.toString());
        if (entry.isEmpty() || result.contains(entry))
            continue;
        // Удалённый проект в меню — строка, которая всё равно откажет
        // («папки нет»): история чистится сама при чтении.
        if (!QFileInfo(entry).isDir())
            continue;
        result.append(entry);
        if (result.size() >= kMaxEntries)
            break;
    }
    return result;
}

bool RecentProjects::save(const QStringList &paths, QString *error)
{
    const QString path = filePath();
    if (!SettingsFile::prepareDirectory(path, error))
        return false;

    QJsonArray entries;
    for (const QString &entry : paths)
        entries.append(entry);

    QJsonObject root;
    root.insert(QStringLiteral("version"), kFormatVersion);
    root.insert(QStringLiteral("projects"), entries);
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) {
            *error = QStringLiteral("Не удалось записать список проектов %1: %2")
                         .arg(path, file.errorString());
        }
        return false;
    }
    if (file.write(bytes) != bytes.size()) {
        if (error)
            *error = QStringLiteral("Ошибка записи списка проектов %1").arg(path);
        file.cancelWriting();
        return false;
    }
    // Атомарно: половина файла — это «испорчен», а не «история как раньше».
    if (!file.commit()) {
        if (error) {
            *error = QStringLiteral("Ошибка сохранения списка проектов %1: %2")
                         .arg(path, file.errorString());
        }
        return false;
    }
    return true;
}

QStringList RecentProjects::touch(const QStringList &paths, const QString &root)
{
    const QString fresh = normalize(root);
    if (fresh.isEmpty())
        return paths;

    QStringList result;
    result.append(fresh);
    for (const QString &path : paths) {
        const QString entry = normalize(path);
        if (entry.isEmpty() || entry == fresh || result.contains(entry))
            continue;
        if (result.size() >= kMaxEntries)
            break;
        result.append(entry);
    }
    return result;
}
