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

// Программа в корне проекта, из которого запускается сервер: локальная
// установка npm кладёт бинарники в node_modules/.bin. Там лежат симлинки на .js
// с шебангом (Unix) или обёртки .cmd/.exe (Windows) — отсюда суффиксы.
QString localNodeProgram(const QString &program, const QString &root)
{
    if (root.isEmpty() || program.isEmpty())
        return QString();
    // Имя с путём — это уже выбор человека, по каталогам не ищем.
    if (program.contains(QLatin1Char('/')) || program.contains(QLatin1Char('\\')))
        return QString();
    const QString bin = QDir(root).filePath(QStringLiteral("node_modules/.bin"));
    const QStringList suffixes{QString(), QStringLiteral(".cmd"), QStringLiteral(".exe")};
    for (const QString &suffix : suffixes) {
        const QString path = QDir(bin).filePath(program + suffix);
        const QFileInfo info(path);
        // isFile важен: каталог тоже «исполняемый», если в него можно войти.
        if (info.isFile() && info.isExecutable())
            return path;
    }
    return QString();
}
} // namespace

const QVector<LspLanguageDefaults> &lspDefaultLanguages()
{
    // Тот же реестр, что был зашит в LspManager: расширение → язык → сервер.
    // Список программ — кандидаты (у clangd бывают варианты с суффиксом
    // версии, qmlls в Qt 6 ставится как qmlls6): берётся первая, которая есть.
    // Порядок в списке — это и порядок предпочтения: сначала канонические
    // имена без суффикса (их же подставляет лист настроек), потом версии от
    // новой к старой — пакеты из дистрибутива ставят только `clangd-18`
    // и симлинка `clangd` не делают.
    // Языки: cpp, qml, python, четыре JS/TS-диалекта, json, css и html. Диалект — это
    // languageId протокола, а не отдельный сервер: tsserver разбирает JSX и TSX
    // только с languageId javascriptreact/typescriptreact, с иным — ругается на
    // разметку. Поэтому одна программа typescript-language-server стоит
    // в четырёх записях. Для остальных расширений сервера нет
    // (lspLanguageForPath вернёт пустую строку).
    static const QVector<LspLanguageDefaults> entries = {
        {QStringLiteral("cpp"),
         QStringLiteral("C/C++"),
         {QStringLiteral("c"), QStringLiteral("h"), QStringLiteral("cc"), QStringLiteral("cpp"),
          QStringLiteral("cxx"), QStringLiteral("hpp"), QStringLiteral("hh"),
          QStringLiteral("hxx")},
         {QStringLiteral("clangd"), QStringLiteral("clangd-21"), QStringLiteral("clangd-20"),
          QStringLiteral("clangd-19"), QStringLiteral("clangd-18"), QStringLiteral("clangd-17"),
          QStringLiteral("clangd-16")},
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
        // JS/TS: один сервер на четыре languageId (см. комментарий выше).
        // --stdio — основной транспорт tsserver; node он берёт из PATH.
        {QStringLiteral("javascript"),
         QStringLiteral("JavaScript"),
         {QStringLiteral("js"), QStringLiteral("mjs"), QStringLiteral("cjs")},
         {QStringLiteral("typescript-language-server")},
         {QStringLiteral("--stdio")}},
        {QStringLiteral("javascriptreact"),
         QStringLiteral("JavaScript (JSX)"),
         {QStringLiteral("jsx")},
         {QStringLiteral("typescript-language-server")},
         {QStringLiteral("--stdio")}},
        {QStringLiteral("typescript"),
         QStringLiteral("TypeScript"),
         {QStringLiteral("ts"), QStringLiteral("mts"), QStringLiteral("cts")},
         {QStringLiteral("typescript-language-server")},
         {QStringLiteral("--stdio")}},
        {QStringLiteral("typescriptreact"),
         QStringLiteral("TypeScript (JSX)"),
         {QStringLiteral("tsx")},
         {QStringLiteral("typescript-language-server")},
         {QStringLiteral("--stdio")}},
        // JSON — единственный сервер в среде, который объявляет
        // diagnosticProvider и отвечает на textDocument/diagnostic (этап 2).
        // Запись в реестре делает его языком редактора: pull-диагностика
        // приходит тем же путём, что у остальных, и шаг агента `diagnostics`
        // видит свежий разбор, а не пропущенный push.
        {QStringLiteral("json"),
         QStringLiteral("JSON"),
         {QStringLiteral("json"), QStringLiteral("jsonc")},
         {QStringLiteral("vscode-json-language-server")},
         {QStringLiteral("--stdio")}},
        // CSS и HTML — из того же пакета vscode-langservers-extracted, что и
        // json, и так же объявляют diagnosticProvider. Снято зондом: css
        // отвечает на `a { color: ; }` ошибкой css-propertyvalueexpected,
        // а html саму разметку не проверяет — его диагностика про вложенные
        // <style>/<script> (source css или javascript). Обоим нужен ответ на
        // workspace/configuration с validate: с null css-сервер молчит вовсе,
        // см. configurationFor в LspClient.cpp.
        {QStringLiteral("css"),
         QStringLiteral("CSS"),
         {QStringLiteral("css")},
         {QStringLiteral("vscode-css-language-server")},
         {QStringLiteral("--stdio")}},
        {QStringLiteral("html"),
         QStringLiteral("HTML"),
         {QStringLiteral("html"), QStringLiteral("htm")},
         {QStringLiteral("vscode-html-language-server")},
         {QStringLiteral("--stdio")}},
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

bool lspProgramAvailable(const QString &program, const QString &root)
{
    if (program.isEmpty())
        return false;
    // Путь проверяем напрямую: QStandardPaths ищет только имена в PATH.
    if (program.contains(QLatin1Char('/')) || program.contains(QLatin1Char('\\'))) {
        const QFileInfo info(program);
        return info.isFile() && info.isExecutable();
    }
    if (!localNodeProgram(program, root).isEmpty())
        return true;
    return !QStandardPaths::findExecutable(program).isEmpty();
}

QString lspResolveProgram(const QString &program, const QString &root)
{
    if (program.isEmpty())
        return QString();
    if (program.contains(QLatin1Char('/')) || program.contains(QLatin1Char('\\'))) {
        const QFileInfo info(program);
        return info.isFile() && info.isExecutable() ? program : QString();
    }
    const QString local = localNodeProgram(program, root);
    if (!local.isEmpty())
        return local;
    return QStandardPaths::findExecutable(program);
}

bool lspTypeScriptInstalled(const QString &root)
{
    if (root.isEmpty())
        return false;
    // tsserver.js — точка входа сервера: наличие каталога пакета ничего не
    // значит (недописанная установка оставляет пустой node_modules/typescript).
    return QFileInfo(QDir(root).filePath(QStringLiteral("node_modules/typescript/lib/tsserver.js")))
        .isFile();
}

QString lspInstallHint(const QString &language)
{
    // Подсказка только там, где установка не сводится к пакету дистрибутива:
    // JS/TS ставятся npm, pylsp — pip.
    if (language == QLatin1String("javascript") || language == QLatin1String("javascriptreact") ||
        language == QLatin1String("typescript") || language == QLatin1String("typescriptreact")) {
        // Именно typescript@5: по умолчанию npm сегодня ставит TypeScript 7,
        // где нет lib/tsserver.js — typescript-language-server 6.1 падает на
        // initialize («provides no tsserver.js»). Проверено живьём
        // (TASKS.md, живая проверка JS/TS-сервера).
        return QStringLiteral("npm i -D typescript@5 typescript-language-server");
    }
    // json, css и html — один пакет vscode-langservers-extracted.
    if (language == QLatin1String("json") || language == QLatin1String("css") ||
        language == QLatin1String("html"))
        return QStringLiteral("npm i -D vscode-langservers-extracted");
    if (language == QLatin1String("python"))
        return QStringLiteral("pip install python-lsp-server");
    return QString();
}

QString lspInitializationHint(const QString &language)
{
    // Только то, что проверено живьём: typescript-language-server 6.1 отдаёт
    // inlayHint пустым списком, пока в initializationOptions нет preferences
    // (TASKS.md, «Живая проверка JS/TS-сервера»). clangd и pylsp настраиваются
    // своими файлами (.clangd, setup.cfg), и выдумывать им JSON не за что.
    if (language == QLatin1String("javascript") || language == QLatin1String("javascriptreact") ||
        language == QLatin1String("typescript") || language == QLatin1String("typescriptreact")) {
        return QStringLiteral("{\"preferences\":{\"includeInlayParameterNameHints\":\"all\","
                              "\"includeInlayVariableTypeHints\":true}}");
    }
    return QString();
}

QStringList lspProgramCandidates(const LspServerSettings &server)
{
    for (const LspLanguageDefaults &defaults : lspDefaultLanguages()) {
        if (defaults.language != server.language)
            continue;
        if (server.program.isEmpty() || server.program == defaults.programs.value(0))
            return defaults.programs;
        break;
    }
    // Языка нет в реестре или человек вписал своё — одна программа, как есть.
    return server.program.isEmpty() ? QStringList() : QStringList{server.program};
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
