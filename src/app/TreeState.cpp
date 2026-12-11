#include "app/TreeState.h"

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>

namespace {

// Порядок раскрытия: короткие пути первыми. Раскрытие идёт сверху вниз, и
// вложенная папка, раскрытая раньше родителя, дала бы строку, которой в дереве
// ещё нет.
bool shorterFirst(const QString &left, const QString &right)
{
    if (left.size() != right.size())
        return left.size() < right.size();
    return left < right;
}

// Весь файл в память: он маленький (сотни путей), а читается на каждое
// открытие проекта и на каждое сохранение дерева.
QString readAll(QString *error)
{
    const QString path = TreeState::filePath();
    QFile file(path);
    if (!file.exists())
        return {};
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = QStringLiteral("Не удалось прочитать состояние дерева %1: %2")
                         .arg(path, file.errorString());
        }
        return {};
    }
    return QString::fromUtf8(file.readAll());
}

} // namespace

QString TreeState::filePath()
{
    // CHUI_TREE_JSON — отдельный файл: тесты и смоук не должны трогать боевой
    // (и наоборот).
    const QString override = qEnvironmentVariable("CHUI_TREE_JSON");
    if (!override.isEmpty())
        return override;

    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return dir + QStringLiteral("/tree.json");
}

QString TreeState::toJson(const QHash<QString, TreeRestoreState> &projects)
{
    // Потолок по числу проектов: давние вытесняются, свежие остаются. Без этого
    // файл рос бы вместе с числом открытых за годы каталогов.
    QList<QPair<QString, TreeRestoreState>> ordered;
    ordered.reserve(projects.size());
    for (auto it = projects.constBegin(); it != projects.constEnd(); ++it) {
        if (it.key().isEmpty())
            continue;
        ordered.append({it.key(), it.value()});
    }
    std::sort(ordered.begin(), ordered.end(), [](const auto &left, const auto &right) {
        return left.second.used > right.second.used;
    });
    if (ordered.size() > kMaxProjects)
        ordered.resize(kMaxProjects);

    QJsonObject byRoot;
    for (const auto &[rootPath, state] : ordered) {
        QJsonObject item;
        // Один и тот же путь мог попасть в список дважды: раскрытие в дереве не
        // спрашивает, есть ли уже такая строка.
        QStringList expanded = state.expanded;
        expanded.removeDuplicates();
        std::sort(expanded.begin(), expanded.end(), shorterFirst);
        if (expanded.size() > kMaxExpanded)
            expanded.resize(kMaxExpanded);
        if (!expanded.isEmpty())
            item.insert(QStringLiteral("expanded"), QJsonArray::fromStringList(expanded));
        if (!state.selected.isEmpty())
            item.insert(QStringLiteral("selected"), state.selected);
        if (state.scrollRow > 0)
            item.insert(QStringLiteral("scroll"), state.scrollRow);
        if (state.used > 0)
            item.insert(QStringLiteral("used"), double(state.used));
        byRoot.insert(rootPath, item);
    }

    QJsonObject root;
    root.insert(QStringLiteral("version"), kVersion);
    root.insert(QStringLiteral("projects"), byRoot);
    // Indented, а не Compact: файл читают глазами, когда дерево открылось не
    // так, как его оставили.
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

bool TreeState::fromJson(const QString &json, QHash<QString, TreeRestoreState> *projects,
                         QString *error)
{
    if (projects)
        projects->clear();
    if (json.isEmpty()) {
        if (error)
            *error = QStringLiteral("Состояние дерева пусто");
        return false;
    }

    QJsonParseError parse{};
    const QJsonDocument document = QJsonDocument::fromJson(json.toUtf8(), &parse);
    if (document.isNull() || !document.isObject()) {
        if (error) {
            *error = QStringLiteral("Состояние дерева не разобрано: %1")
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
            *error = QStringLiteral("Состояние дерева версии %1 — ожидалась %2")
                         .arg(version)
                         .arg(kVersion);
        }
        return false;
    }

    QHash<QString, TreeRestoreState> parsed;
    const QJsonObject byRoot = root.value(QStringLiteral("projects")).toObject();
    for (auto it = byRoot.constBegin(); it != byRoot.constEnd(); ++it) {
        // Ключ — путь корня: без него состояние не к чему привязать.
        if (it.key().isEmpty())
            continue;
        const QJsonObject item = it.value().toObject();
        TreeRestoreState state;
        const QJsonArray expanded = item.value(QStringLiteral("expanded")).toArray();
        state.expanded.reserve(expanded.size());
        for (const QJsonValue &value : expanded) {
            const QString path = value.toString();
            if (!path.isEmpty() && !state.expanded.contains(path))
                state.expanded.append(path);
        }
        std::sort(state.expanded.begin(), state.expanded.end(), shorterFirst);
        if (state.expanded.size() > kMaxExpanded)
            state.expanded.resize(kMaxExpanded);
        state.selected = item.value(QStringLiteral("selected")).toString();
        state.scrollRow = qMax(0, item.value(QStringLiteral("scroll")).toInt(0));
        state.used = qint64(item.value(QStringLiteral("used")).toDouble(0));
        parsed.insert(it.key(), state);
    }

    if (projects)
        *projects = parsed;
    return true;
}

bool TreeState::write(const QString &json, QString *error)
{
    const QString path = filePath();
    const QString dir = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(dir)) {
        if (error)
            *error = QStringLiteral("Не удалось создать каталог состояния дерева: %1").arg(dir);
        return false;
    }

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) {
            *error = QStringLiteral("Не удалось записать состояние дерева %1: %2")
                         .arg(path, file.errorString());
        }
        return false;
    }
    const QByteArray bytes = json.toUtf8();
    if (file.write(bytes) != bytes.size()) {
        if (error)
            *error = QStringLiteral("Ошибка записи состояния дерева %1").arg(path);
        file.cancelWriting();
        return false;
    }
    // Атомарно: половина файла — это «испорчен», а не «дерево как раньше».
    if (!file.commit()) {
        if (error) {
            *error = QStringLiteral("Ошибка сохранения состояния дерева %1: %2")
                         .arg(path, file.errorString());
        }
        return false;
    }
    return true;
}

bool TreeState::save(const QString &root, const TreeRestoreState &state, QString *error)
{
    const QString key = QFileInfo(root).absoluteFilePath();
    if (key.isEmpty())
        return false;

    // Читаем, а не перезаписываем: в файле живут и другие проекты, и их
    // раскрытие терять из-за одного сохранения незачем. Испорченный файл
    // сохранению не мешает — иначе не сохранилось бы и это состояние.
    QHash<QString, TreeRestoreState> projects;
    fromJson(readAll(nullptr), &projects, nullptr);

    TreeRestoreState stamped = state;
    // Метка времени — здесь, а не в панели: по ней вытесняются давние проекты,
    // и часы должны быть одни.
    stamped.used = QDateTime::currentMSecsSinceEpoch();
    projects.insert(key, stamped);
    return write(toJson(projects), error);
}

bool TreeState::load(const QString &root, TreeRestoreState *state, QString *error)
{
    if (state)
        *state = TreeRestoreState();

    const QString json = readAll(error);
    if (json.isEmpty())
        return false; // файла нет — дерево откроется как раньше, это не ошибка

    QHash<QString, TreeRestoreState> projects;
    if (!fromJson(json, &projects, error))
        return false;

    const QString key = QFileInfo(root).absoluteFilePath();
    if (!projects.contains(key))
        return false;
    if (state)
        *state = projects.value(key);
    return true;
}
