#include "python/PythonSettings.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QProcess>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>

namespace {
// Каталоги venv по предпочтению: .venv — uv и VS Code, venv — python -m venv,
// env/.env — старые проекты и docker-compose.
const char *const kVenvNames[] = {".venv", "venv", "env", ".env"};

// Имена интерпретатора в venv: POSIX и Windows.
const char *const kVenvBinaries[] = {"bin/python3", "bin/python",
                                     "Scripts/python.exe", "Scripts/python3.exe"};

// Версия процесса `python -c ...` — кэш на сеанс: список интерпретаторов
// показывается в листе настроек при каждом открытии, а запуск процесса на
// каждый показ стоил бы десятки миллисекунд.
QHash<QString, QString> &versionCache()
{
    static QHash<QString, QString> cache;
    return cache;
}

// «Есть ли модуль» — тоже запуск процесса, и тоже с кэшем по файлу
// интерпретатора и имени модуля.
QHash<QString, bool> &moduleCache()
{
    static QHash<QString, bool> cache;
    return cache;
}

// Кэши выше читает и UI-поток (LspManager), и рабочий поток проверки
// интерпретаторов (ApplicationController::checkPythonInterpreters), поэтому
// сам QHash закрыт замком. Замок держится только на самом обращении: запуск
// процесса идёт без него, иначе открытие настроек ждало бы pylsp-проверку
// языкового сервера.
QMutex &cacheMutex()
{
    static QMutex mutex;
    return mutex;
}

// Один и тот же интерпретатор виден дважды: как venv/bin/python (симлинк на
// системный) и как python3 из PATH. Сравниваем канонические пути, а имя без
// пути — через QStandardPaths.
QString identity(const QString &path)
{
    if (!path.contains(QLatin1Char('/')) && !path.contains(QLatin1Char('\\'))) {
        const QString found = QStandardPaths::findExecutable(path);
        if (!found.isEmpty())
            return QFileInfo(found).canonicalFilePath();
        return path;
    }
    const QString canonical = QFileInfo(path).canonicalFilePath();
    return canonical.isEmpty() ? QFileInfo(path).absoluteFilePath() : canonical;
}

} // namespace

QStringList pythonVenvDirectories(const QString &projectRoot)
{
    QStringList dirs;
    if (projectRoot.isEmpty())
        return dirs;
    for (const char *name : kVenvNames) {
        const QString dir = QDir(projectRoot).filePath(QString::fromLatin1(name));
        if (QFileInfo(dir).isDir())
            dirs.append(dir);
    }
    return dirs;
}

QString pythonInVenv(const QString &venvDir)
{
    if (venvDir.isEmpty())
        return QString();
    for (const char *binary : kVenvBinaries) {
        const QString path = QDir(venvDir).filePath(QString::fromLatin1(binary));
        if (QFileInfo(path).isExecutable())
            return QFileInfo(path).absoluteFilePath();
    }
    return QString();
}

bool pythonInterpreterUsable(const QString &path)
{
    if (path.isEmpty())
        return false;
    if (path.contains(QLatin1Char('/')) || path.contains(QLatin1Char('\\')))
        return QFileInfo(path).isExecutable();
    return !QStandardPaths::findExecutable(path).isEmpty();
}

QString pythonVersion(const QString &interpreter)
{
    if (interpreter.isEmpty() || !pythonInterpreterUsable(interpreter))
        return QString();

    const QString key = QFileInfo(interpreter).absoluteFilePath() + QLatin1Char('|')
                        + QString::number(QFileInfo(interpreter).size()) + QLatin1Char('|')
                        + QString::number(QFileInfo(interpreter).lastModified().toSecsSinceEpoch());
    {
        const QMutexLocker lock(&cacheMutex());
        const auto cached = versionCache().constFind(key);
        if (cached != versionCache().constEnd())
            return cached.value();
    }

    QProcess process;
    process.setProgram(interpreter);
    // Печатаем только три числа: полный sys.version содержит сборку и дату,
    // а в списке нужно «3.12.3».
    process.setArguments({QStringLiteral("-c"),
                          QStringLiteral("import sys;print('%d.%d.%d' % sys.version_info[:3])")});
    process.start();
    if (!process.waitForStarted(2000)) {
        {
            const QMutexLocker lock(&cacheMutex());
            versionCache().insert(key, QString());
        }
        return QString();
    }
    QString version;
    if (process.waitForFinished(3000) && process.exitStatus() == QProcess::NormalExit
        && process.exitCode() == 0) {
        version = QString::fromLocal8Bit(process.readAllStandardOutput()).trimmed();
    }
    process.kill();
    {
        const QMutexLocker lock(&cacheMutex());
        versionCache().insert(key, version);
    }
    return version;
}

bool pythonHasModule(const QString &interpreter, const QString &module)
{
    if (interpreter.isEmpty() || module.isEmpty() || !pythonInterpreterUsable(interpreter))
        return false;

    const QFileInfo info(interpreter);
    const QString key = info.absoluteFilePath() + QLatin1Char('|') + module + QLatin1Char('|') +
                        QString::number(info.lastModified().toSecsSinceEpoch());
    {
        const QMutexLocker lock(&cacheMutex());
        const auto cached = moduleCache().constFind(key);
        if (cached != moduleCache().constEnd())
            return cached.value();
    }

    QProcess process;
    process.setProgram(interpreter);
    // Спрашиваем именно импорт: консольного скрипта pylsp в venv может не
    // быть, а `python -m pylsp` работает — проверка файла сказала бы «нет».
    process.setArguments({QStringLiteral("-c"), QStringLiteral("import %1").arg(module)});
    process.start();
    bool present = false;
    if (process.waitForStarted(2000))
        present = process.waitForFinished(5000) && process.exitStatus() == QProcess::NormalExit &&
                  process.exitCode() == 0;
    process.kill();
    {
        const QMutexLocker lock(&cacheMutex());
        moduleCache().insert(key, present);
    }
    return present;
}

QVector<PythonInterpreter> pythonInterpreters(const QString &projectRoot)
{
    QVector<PythonInterpreter> result;
    QSet<QString> seen;

    auto add = [&result, &seen](const QString &path, const QString &source, bool exists) {
        const QString id = identity(path);
        if (seen.contains(id))
            return;
        seen.insert(id);
        PythonInterpreter entry;
        entry.path = path;
        entry.source = source;
        entry.exists = exists;
        // Версию не спрашиваем: это запуск процесса на каждого кандидата, а
        // список нужен в листе настроек сразу. Версии добирает фоновая
        // проверка (pythonCheckInterpreter), и в списке они появляются,
        // когда готовы.
        entry.version = QString();
        result.append(entry);
    };

    for (const QString &venv : pythonVenvDirectories(projectRoot)) {
        const QString binary = pythonInVenv(venv);
        if (!binary.isEmpty())
            add(binary, QFileInfo(venv).fileName() + QStringLiteral(" проекта"), true);
    }

    // PATH: python3 первым (на дистрибутивах python может быть вторым),
    // затем python — на Windows python3 может отсутствовать.
    for (const char *name : {"python3", "python"}) {
        const QString path = QStandardPaths::findExecutable(QString::fromLatin1(name));
        if (!path.isEmpty())
            add(path, QStringLiteral("PATH"), true);
    }
    return result;
}

PythonInterpreterCheck pythonCheckInterpreter(const QString &path)
{
    PythonInterpreterCheck check;
    check.path = path;
    // Не запустившийся интерпретатор — это пустая проверка, а не ошибка: в
    // списке он может быть выбранным, и «версии нет» честнее догадки.
    if (!pythonInterpreterUsable(path))
        return check;
    check.version = pythonVersion(path);
    // Именно эти три модуля решают, что из Python-инструментов вообще
    // заработает: без pylsp нет диагностики, без pyflakes — линта, без
    // pytest — тестов. ruff не спрашиваем: форматирование подсказывает свою
    // установку само, а четвёртый процесс на кандидата — уже заметная пауза.
    check.pylsp = pythonHasModule(path, QStringLiteral("pylsp"));
    check.pyflakes = pythonHasModule(path, QStringLiteral("pyflakes"));
    check.pytest = pythonHasModule(path, QStringLiteral("pytest"));
    return check;
}

QVector<PythonInterpreterCheck> pythonCheckInterpreters(const QStringList &paths)
{
    QVector<PythonInterpreterCheck> checks;
    checks.reserve(paths.size());
    for (const QString &path : paths)
        checks.append(pythonCheckInterpreter(path));
    return checks;
}

QString pythonPreferredInterpreter(const PythonSettings &settings, const QString &projectRoot)
{
    // Выбранное значение важнее автоопределения — даже если файла уже нет:
    // подставлять другой интерпретатор молча значит запускать не тот код.
    if (!settings.interpreter.trimmed().isEmpty())
        return settings.interpreter.trimmed();

    // Без pythonVersion(): эту функцию зовёт LspManager на каждую проверку
    // подписи запуска, а запуск процесса там стоил бы дороже самого LSP.
    for (const QString &venv : pythonVenvDirectories(projectRoot)) {
        const QString binary = pythonInVenv(venv);
        if (!binary.isEmpty())
            return binary;
    }
    for (const char *name : {"python3", "python"}) {
        const QString path = QStandardPaths::findExecutable(QString::fromLatin1(name));
        if (!path.isEmpty())
            return path;
    }
    return QStringLiteral("python3");
}

QString pythonResolveInterpreter(const PythonSettings &settings, const QString &projectRoot)
{
    return pythonPreferredInterpreter(settings, projectRoot);
}

QString PythonSettings::filePath()
{
    // CHUI_PYTHON_INI — отдельный файл: тесты и портативный запуск не должны
    // трогать настройки разработчика.
    const QString override = qEnvironmentVariable("CHUI_PYTHON_INI");
    if (!override.isEmpty())
        return override;

    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return dir + QStringLiteral("/python.ini");
}

PythonSettings PythonSettings::load()
{
    PythonSettings settings;
    const QString path = filePath();
    if (!QFile::exists(path))
        return settings;

    QSettings ini(path, QSettings::IniFormat);
    ini.beginGroup(QStringLiteral("python"));
    settings.interpreter = ini.value(QStringLiteral("interpreter")).toString().trimmed();
    settings.testArguments =
        ini.value(QStringLiteral("testArguments"), settings.testArguments).toString().trimmed();
    ini.endGroup();
    return settings;
}

bool PythonSettings::save(QString *error) const
{
    const QString path = filePath();
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        if (error)
            *error = QStringLiteral("Не удалось создать каталог настроек: %1")
                         .arg(QFileInfo(path).absolutePath());
        return false;
    }

    QSettings ini(path, QSettings::IniFormat);
    ini.beginGroup(QStringLiteral("python"));
    ini.setValue(QStringLiteral("interpreter"), interpreter);
    ini.setValue(QStringLiteral("testArguments"), testArguments);
    ini.endGroup();
    ini.sync();
    if (ini.status() != QSettings::NoError) {
        if (error)
            *error = QStringLiteral("Не удалось записать %1").arg(path);
        return false;
    }
    return true;
}
