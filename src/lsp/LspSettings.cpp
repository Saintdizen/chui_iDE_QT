#include "lsp/LspSettings.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>

#include <utility>

namespace {
// Аргументы — обратно в строку для ini: QProcess::splitCommand должен вернуть
// тот же список, поэтому кавычки ставятся только там, где без них не разобрать.
QString commandLine(const QStringList &arguments)
{
    QStringList parts;
    parts.reserve(arguments.size());
    for (const QString &argument : arguments) {
        if (argument.isEmpty() || argument.contains(QLatin1Char(' '))
            || argument.contains(QLatin1Char('"'))) {
            QString quoted = argument;
            quoted.replace(QLatin1Char('"'), QStringLiteral("\\\""));
            parts.append(QLatin1Char('"') + quoted + QLatin1Char('"'));
        } else {
            parts.append(argument);
        }
    }
    return parts.join(QLatin1Char(' '));
}
} // namespace

const QVector<LspLanguageDefaults> &lspDefaultLanguages()
{
    // Тот же реестр, что был зашит в LspManager: расширение → язык → сервер.
    // Список программ — кандидаты (у clangd бывают варианты с суффиксом
    // версии, qmlls в Qt 6 ставится как qmlls6): берётся первая, которая есть.
    static const QVector<LspLanguageDefaults> entries = {
        {QStringLiteral("cpp"),
         QStringLiteral("C/C++"),
         {QStringLiteral("c"), QStringLiteral("h"), QStringLiteral("cc"), QStringLiteral("cpp"),
          QStringLiteral("cxx"), QStringLiteral("hpp"), QStringLiteral("hh"),
          QStringLiteral("hxx")},
         {QStringLiteral("clangd")},
         {}},
        {QStringLiteral("qml"),
         QStringLiteral("QML"),
         {QStringLiteral("qml")},
         {QStringLiteral("qmlls6"), QStringLiteral("qmlls")},
         // Автоматические вызовы CMake из qmlls — это сборка проекта на каждую
         // правку QML: инструменты проекта и так собираются отдельно.
         {QStringLiteral("--no-cmake-calls")}},
        {QStringLiteral("python"),
         QStringLiteral("Python"),
         {QStringLiteral("py"), QStringLiteral("pyw")},
         {QStringLiteral("pylsp")},
         {}},
        {QStringLiteral("javascript"),
         QStringLiteral("JavaScript/TypeScript"),
         {QStringLiteral("js"), QStringLiteral("mjs"), QStringLiteral("cjs"),
          QStringLiteral("ts"), QStringLiteral("tsx")},
         {QStringLiteral("typescript-language-server")},
         {QStringLiteral("--stdio")}},
        {QStringLiteral("rust"),
         QStringLiteral("Rust"),
         {QStringLiteral("rs")},
         {QStringLiteral("rust-analyzer")},
         {}},
    };
    return entries;
}

QString lspLanguageForPath(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix.isEmpty())
        return QString();
    for (const LspLanguageDefaults &entry : lspDefaultLanguages()) {
        if (entry.extensions.contains(suffix))
            return entry.language;
    }
    return QString();
}

bool lspProgramAvailable(const QString &program)
{
    if (program.isEmpty())
        return false;
    // Путь проверяем напрямую: QStandardPaths ищет только имена в PATH.
    if (program.contains(QLatin1Char('/')) || program.contains(QLatin1Char('\\')))
        return QFileInfo(program).isExecutable();
    return !QStandardPaths::findExecutable(program).isEmpty();
}

QString LspSettings::filePath()
{
    // CHUI_LSP_INI — отдельный файл: тесты и портативный запуск не должны
    // трогать настройки разработчика.
    const QString override = qEnvironmentVariable("CHUI_LSP_INI");
    if (!override.isEmpty())
        return override;

    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return dir + QStringLiteral("/lsp.ini");
}

LspSettings LspSettings::load()
{
    LspSettings settings;
    for (const LspLanguageDefaults &defaults : lspDefaultLanguages()) {
        LspServerSettings server;
        server.language = defaults.language;
        server.program = defaults.programs.value(0);
        server.arguments = defaults.arguments;
        settings.servers.append(server);
    }

    const QString path = filePath();
    if (!QFile::exists(path))
        return settings;

    QSettings ini(path, QSettings::IniFormat);
    const QStringList groups = ini.childGroups();
    for (LspServerSettings &server : settings.servers) {
        if (!groups.contains(server.language))
            continue;
        ini.beginGroup(server.language);
        server.enabled = ini.value(QStringLiteral("enabled"), server.enabled).toBool();
        // Пустая программа — не ошибка: «искать по реестру».
        if (ini.contains(QStringLiteral("program")))
            server.program = ini.value(QStringLiteral("program")).toString().trimmed();
        // Аргументы — одной строкой, как в командной строке: кавычки
        // понимаются (QProcess::splitCommand), пустое значение — без аргументов.
        if (ini.contains(QStringLiteral("arguments")))
            server.arguments =
                QProcess::splitCommand(ini.value(QStringLiteral("arguments")).toString());
        server.initializationOptions =
            ini.value(QStringLiteral("initializationOptions")).toString().trimmed();
        server.root = ini.value(QStringLiteral("root")).toString().trimmed();
        ini.endGroup();
    }
    return settings;
}

bool LspSettings::save(QString *error) const
{
    const QString path = filePath();
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        if (error)
            *error = QStringLiteral("Не удалось создать каталог настроек: %1")
                         .arg(QFileInfo(path).absolutePath());
        return false;
    }

    QSettings ini(path, QSettings::IniFormat);
    for (const LspServerSettings &server : std::as_const(servers)) {
        // Группа пишется целиком: лист настроек всегда показывает и сохраняет
        // все значения, поэтому «пусто» значит «пусто», а не «как в реестре».
        ini.beginGroup(server.language);
        ini.setValue(QStringLiteral("enabled"), server.enabled);
        ini.setValue(QStringLiteral("program"), server.program);
        ini.setValue(QStringLiteral("arguments"), commandLine(server.arguments));
        ini.setValue(QStringLiteral("initializationOptions"), server.initializationOptions);
        ini.setValue(QStringLiteral("root"), server.root);
        ini.endGroup();
    }
    ini.sync();
    if (ini.status() != QSettings::NoError) {
        if (error)
            *error = QStringLiteral("Не удалось записать %1").arg(path);
        return false;
    }
    return true;
}

const LspServerSettings *LspSettings::serverFor(const QString &language) const
{
    for (const LspServerSettings &server : servers) {
        if (server.language == language)
            return &server;
    }
    return nullptr;
}
