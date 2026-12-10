#include "ai/FileHistory.h"

#include "project/ProjectPath.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

namespace FileHistory {
namespace {

// Потолок снимка: снимок многомегабайтной сборки — это мегабайт на диске ради
// отката одной правки. Выше — снимка нет, и об этом сказано в выводе вызова,
// а не молча.
constexpr int kSnapLimit = 4 * 1024 * 1024;

// Отпечаток ровно тех байтов, что лежат на диске. Тот же вид, что у
// FileTools::fingerprint: значение уходит в журнал чтения и в ленту шага.
QString fingerprint(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

// Ключ проекта и файла — отпечаток, а не путь: имя снимка не должно упираться
// в предел длины имени файла и не должно зависеть от кириллицы в пути.
QString projectKey(const QString &canonicalRoot)
{
    return fingerprint(canonicalRoot.toUtf8()).left(16);
}

QString snapPath(const QString &canonicalRoot, const QString &relativePath)
{
    return dirPath() + QLatin1Char('/') + projectKey(canonicalRoot) + QLatin1Char('/')
           + fingerprint(relativePath.toUtf8()) + QStringLiteral(".snap");
}

// Снимок — одна строка шапки и байты как есть. Байты сохраняются в том виде,
// в каком лежали на диске (BOM, CRLF): откат обязан вернуть файл побайтово,
// иначе «как было» отличается от исходного файла в diff.
struct Snapshot
{
    QString path; // относительно корня проекта
    QString id;
    QString sha1; // отпечаток сохранённых байтов
    bool absent = false;
    // Непусто — снимок сделан перемещением: файл лежит по этому пути (от корня),
    // и откат — обратный mv, а не запись байтов на старое место.
    QString movedTo;
    QByteArray bytes;
};

QByteArray encode(const Snapshot &snapshot)
{
    const QJsonObject header{
        {QStringLiteral("v"), 1},
        {QStringLiteral("path"), snapshot.path},
        {QStringLiteral("id"), snapshot.id},
        {QStringLiteral("sha1"), snapshot.sha1},
        {QStringLiteral("absent"), snapshot.absent},
        {QStringLiteral("moveTo"), snapshot.movedTo},
        {QStringLiteral("at"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
    };
    const QByteArray line = QJsonDocument(header).toJson(QJsonDocument::Compact);
    QByteArray out = line;
    out.append('\n');
    out.append(snapshot.bytes);
    return out;
}

bool decode(const QByteArray &raw, Snapshot *snapshot, QString *error)
{
    const int eol = raw.indexOf('\n');
    if (eol <= 0) {
        *error = QStringLiteral("снимок испорчен: нет шапки");
        return false;
    }
    const QJsonObject header = QJsonDocument::fromJson(raw.left(eol)).object();
    if (header.isEmpty()) {
        *error = QStringLiteral("снимок испорчен: шапка не читается");
        return false;
    }
    snapshot->path = header.value(QStringLiteral("path")).toString();
    snapshot->id = header.value(QStringLiteral("id")).toString();
    snapshot->sha1 = header.value(QStringLiteral("sha1")).toString();
    snapshot->absent = header.value(QStringLiteral("absent")).toBool();
    snapshot->movedTo = header.value(QStringLiteral("moveTo")).toString();
    snapshot->bytes = raw.mid(eol + 1);
    return true;
}

// Чтение файла целиком без флагов: отпечаток считается по байтам на диске.
bool readAll(const QString &path, QByteArray *bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    *bytes = file.readAll();
    return true;
}

// Общая часть снимка: правка (movedTo пустой) и перемещение (movedTo — новый
// путь). Разница только в шапке: откат перемещения — обратный mv, и новому
// пути надо знать, откуда возвращать файл.
QString store(const QString &root, const QString &filePath, const QByteArray &before, bool absent,
              const QString &movedTo, QString *error)
{
    const QString cleanRoot = ProjectPath::canonical(QDir(root).absolutePath());
    const QString clean = ProjectPath::canonical(filePath);
    if (!ProjectPath::insideCanonical(cleanRoot, clean)) {
        if (error)
            *error = QStringLiteral("путь вне проекта: %1").arg(filePath);
        return {};
    }
    if (before.size() > kSnapLimit) {
        if (error)
            *error = QStringLiteral("файл больше %1 КБ: снимок не делается")
                         .arg(kSnapLimit / 1024);
        return {};
    }

    Snapshot snapshot;
    snapshot.path = QDir(cleanRoot).relativeFilePath(clean);
    snapshot.sha1 = fingerprint(before);
    snapshot.absent = absent;
    snapshot.bytes = absent ? QByteArray() : before;
    if (!movedTo.isEmpty()) {
        const QString cleanTo = ProjectPath::canonical(movedTo);
        if (!ProjectPath::insideCanonical(cleanRoot, cleanTo)) {
            if (error)
                *error = QStringLiteral("путь вне проекта: %1").arg(movedTo);
            return {};
        }
        snapshot.movedTo = QDir(cleanRoot).relativeFilePath(cleanTo);
    }
    // id уникален для каждой правки: по нему карточка вызова узнаёт, её ли
    // снимок лежит на диске. Совпадение id у двух правок одного файла и того
    // же текста — не ошибка: вернуть в обоих случаях надо одно и то же.
    snapshot.id = fingerprint(QStringLiteral("%1|%2|%3|%4|%5")
                                  .arg(snapshot.path, snapshot.sha1)
                                  .arg(QDateTime::currentMSecsSinceEpoch())
                                  .arg(int(absent))
                                  .arg(snapshot.movedTo)
                                  .toUtf8())
                      .left(16);

    const QString path = snapPath(cleanRoot, snapshot.path);
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        if (error)
            *error = QStringLiteral("не создался каталог снимков %1")
                         .arg(QFileInfo(path).absolutePath());
        return {};
    }
    const QByteArray raw = encode(snapshot);
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QStringLiteral("снимок не записался: %1").arg(out.errorString());
        return {};
    }
    if (out.write(raw) != raw.size() || !out.commit()) {
        if (error)
            *error = QStringLiteral("снимок не записался: %1").arg(out.errorString());
        return {};
    }
    return snapshot.id;
}

} // namespace

QString dirPath()
{
    // CHUI_HISTORY_DIR — подмена каталога снимков для тестов и замеров,
    // как CHUI_INDEX_CACHE у индекса: ctest не должен трогать боевую историю.
    const QString override = qEnvironmentVariable("CHUI_HISTORY_DIR");
    if (!override.isEmpty())
        return override;
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
           + QStringLiteral("/history");
}

QString save(const QString &root, const QString &filePath, const QByteArray &before, bool absent,
             QString *error)
{
    return store(root, filePath, before, absent, QString(), error);
}

QString saveMove(const QString &root, const QString &fromPath, const QString &toPath,
                 const QByteArray &before, QString *error)
{
    return store(root, fromPath, before, false, toPath, error);
}

QString restore(const QString &root, const QString &relativePath, const QString &snapshotId,
                const QString &writtenSha1, QString *absolute, QString *sha1,
                QStringList *alsoChanged)
{
    const QString cleanRoot = ProjectPath::canonical(QDir(root).absolutePath());
    const QString path = ProjectPath::canonical(QDir(cleanRoot).absoluteFilePath(relativePath));
    if (!ProjectPath::insideCanonical(cleanRoot, path))
        return QStringLiteral("путь вне проекта: %1").arg(relativePath);

    QByteArray raw;
    const QString snap = snapPath(cleanRoot, relativePath);
    if (!QFile::exists(snap))
        return QStringLiteral("снимка %1 нет: файл не правился агентом").arg(relativePath);
    if (!readAll(snap, &raw))
        return QStringLiteral("снимок %1 не читается").arg(snap);

    Snapshot snapshot;
    QString error;
    if (!decode(raw, &snapshot, &error))
        return error;

    // Снимок один на файл: правка после этой перезаписала его, и вернуть
    // версию, которую сделала именно эта карточка, уже нельзя.
    if (snapshot.id != snapshotId) {
        return QStringLiteral("снимок %1 устарел: файл правился ещё раз после этого "
                              "вызова — возвращать нечего")
            .arg(relativePath);
    }

    // Перемещение откатывается обратным mv: файл тот же, изменился только путь.
    // Сверка идёт по новому адресу — старого файла уже нет, и общий блок ниже
    // (где отпечаток диска сравнивается с записанным) отказал бы всегда.
    if (!snapshot.movedTo.isEmpty()) {
        const QString to =
            ProjectPath::canonical(QDir(cleanRoot).absoluteFilePath(snapshot.movedTo));
        if (!ProjectPath::insideCanonical(cleanRoot, to))
            return QStringLiteral("снимок перемещения ведёт вне проекта: %1")
                .arg(snapshot.movedTo);
        QByteArray moved;
        if (!QFile::exists(to))
            return QStringLiteral("%1 больше нет по новому пути — вернуть нечего")
                .arg(snapshot.movedTo);
        if (!readAll(to, &moved))
            return QStringLiteral("%1 не читается: откат не начат").arg(snapshot.movedTo);
        const QString onDisk = fingerprint(moved);
        if (onDisk.compare(writtenSha1, Qt::CaseInsensitive) != 0) {
            return QStringLiteral("%1 изменён после перемещения (на диске %2, после перемещения "
                                  "%3) — вернуть как было нельзя: в файле есть более новые "
                                  "правки")
                .arg(snapshot.movedTo, onDisk, writtenSha1);
        }
        // На старом месте кто-то успел создать файл: обратный mv затёр бы его.
        if (QFile::exists(path))
            return QStringLiteral("%1 уже существует — перемещение не откатить, не затерев его")
                .arg(relativePath);
        if (!QDir().mkpath(QFileInfo(path).absolutePath()))
            return QStringLiteral("не создался каталог для %1").arg(relativePath);
        if (!QFile::rename(to, path))
            return QStringLiteral("%1 не вернулся на старое место").arg(relativePath);
        if (absolute)
            *absolute = path;
        if (sha1)
            *sha1 = snapshot.sha1.isEmpty() ? fingerprint(moved) : snapshot.sha1;
        // Убранный новый путь — тоже событие для языкового сервера.
        if (alsoChanged)
            alsoChanged->append(to);
        return {};
    }

    // Что сейчас на диске. Отпечаток сверяется с тем, что записал вызов:
    // файл, изменённый после правки, не затирается — там может быть работа
    // человека, которой в снимке нет.
    QByteArray current;
    const bool exists = QFile::exists(path);
    if (exists && !readAll(path, &current))
        return QStringLiteral("%1 не читается: откат не начат").arg(relativePath);
    const QString disk = exists ? fingerprint(current) : QString();
    if (disk.compare(writtenSha1, Qt::CaseInsensitive) != 0) {
        return QStringLiteral("%1 изменён после правки (на диске %2, после правки %3) — "
                              "вернуть как было нельзя: в файле есть более новые правки")
            .arg(relativePath, exists ? disk : QStringLiteral("нет файла"), writtenSha1);
    }

    if (snapshot.absent) {
        // Файл был создан этой правкой — откат его убирает.
        if (exists && !QFile::remove(path))
            return QStringLiteral("%1 не удалился").arg(relativePath);
        if (absolute)
            *absolute = path;
        if (sha1)
            sha1->clear();
        return {};
    }

    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return QStringLiteral("не создался каталог для %1").arg(relativePath);
    // Тот же QSaveFile, что у правки: при сбое на диске остаётся целый файл,
    // а не половина.
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly))
        return QStringLiteral("%1 не записался: %2").arg(relativePath, out.errorString());
    if (out.write(snapshot.bytes) != snapshot.bytes.size())
        return QStringLiteral("запись %1 прервалась").arg(relativePath);
    if (!out.commit())
        return QStringLiteral("%1 не записался: %2").arg(relativePath, out.errorString());
    if (absolute)
        *absolute = path;
    if (sha1)
        *sha1 = snapshot.sha1.isEmpty() ? fingerprint(snapshot.bytes) : snapshot.sha1;
    return {};
}

QString preview(const QString &root, const QString &relativePath, const QString &snapshotId,
                bool *absent, QString *error)
{
    if (absent)
        *absent = false;
    const QString cleanRoot = ProjectPath::canonical(QDir(root).absolutePath());
    const QString path = ProjectPath::canonical(QDir(cleanRoot).absoluteFilePath(relativePath));
    if (!ProjectPath::insideCanonical(cleanRoot, path)) {
        if (error)
            *error = QStringLiteral("путь вне проекта: %1").arg(relativePath);
        return {};
    }

    QByteArray raw;
    const QString snap = snapPath(cleanRoot, relativePath);
    if (!QFile::exists(snap)) {
        if (error) {
            *error = QStringLiteral("снимка %1 нет: файл не правился агентом").arg(relativePath);
        }
        return {};
    }
    if (!readAll(snap, &raw)) {
        if (error)
            *error = QStringLiteral("снимок %1 не читается").arg(relativePath);
        return {};
    }

    Snapshot snapshot;
    QString decodeError;
    if (!decode(raw, &snapshot, &decodeError)) {
        if (error)
            *error = decodeError;
        return {};
    }
    // Снимок один на файл: если id не совпал, сравнение показало бы чужую
    // версию — честнее сказать, что сравнивать не с чем.
    if (snapshot.id != snapshotId) {
        if (error) {
            *error = QStringLiteral("%1 правился ещё раз после этого вызова: снимок "
                                    "перезаписан, диффа против него нет")
                         .arg(relativePath);
        }
        return {};
    }
    if (absent)
        *absent = snapshot.absent;
    if (snapshot.absent)
        return {};
    return QString::fromUtf8(snapshot.bytes);
}

} // namespace FileHistory
