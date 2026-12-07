// LspSettings — какие языковые серверы запускать. Лежат в отдельном ini рядом
// с ai.ini (QStandardPaths::AppConfigLocation/lsp.ini); CHUI_LSP_INI подменяет
// путь — тесты и портативный запуск не трогают боевой файл.
//
// Реестр по умолчанию (расширения, язык, кандидаты программ в PATH, аргументы)
// живёт здесь один раз: его читают и менеджер, и лист настроек — иначе UI
// показывал бы не то, что запускается. Настройки важнее реестра, а окружение
// (CHUI_LSP_<ЯЗЫК>) важнее настроек: им подсовывают заглушку тесты и
// отлаживают сервер руками.
#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

// Что известно про язык без настроек.
struct LspLanguageDefaults
{
    QString language;        // cpp, qml, python, javascript, typescript, …
    QString title;           // подпись в листе настроек
    QStringList extensions;  // расширения без точки
    QStringList programs;    // кандидаты в PATH, первый найденный побеждает
    QStringList arguments;
};

const QVector<LspLanguageDefaults> &lspDefaultLanguages();

// Язык сервера по расширению файла ("" — сервера нет).
QString lspLanguageForPath(const QString &path);

// Есть ли такая программа. Путь проверяется напрямую, имя ищется сначала
// в <root>/node_modules/.bin (npm-пакет проекта в PATH не попадает — его
// запускают только через npx), потом в PATH.
bool lspProgramAvailable(const QString &program, const QString &root = QString());

// Полный путь программы для запуска ("" — не найдена): правила те же, что
// у lspProgramAvailable. Нужен менеджеру: локальный сервер из node_modules/.bin
// запускается путём — именем его не найти.
QString lspResolveProgram(const QString &program, const QString &root = QString());

// Лежит ли в проекте пакет typescript (node_modules/typescript). tsserver живёт
// в нём: typescript-language-server без пакета поднимается, но на первый же
// запрос отвечает «Cannot find module 'typescript'».
bool lspTypeScriptInstalled(const QString &root);

// Что вписать в терминале, если сервера нет ("" — подсказки нет): у части
// языков установка неочевидна, и лист настроек показывает команду.
QString lspInstallHint(const QString &language);

// Готовая строка initialize.initializationOptions для серверов, которым без
// неё не включить нужное ("" — подсказки нет). Сейчас это preferences у
// typescript-language-server: пока их нет, inlayHint отвечает пустым списком,
// и подсказки в коде не появляются (проверено живьём, см. TASKS.md).
QString lspInitializationHint(const QString &language);

// Настройки одного языка. Пустая программа — «искать кандидатов из реестра»,
// пустой корень — «корень проекта».
struct LspServerSettings
{
    QString language;
    bool enabled = true;
    QString program;
    QStringList arguments;
    // Текст JSON для initialize.initializationOptions: у части серверов без
    // него не включается нужное (проверки clangd, настройки pylsp).
    QString initializationOptions;
    QString root;
};

// Что пробовать по порядку для этой записи настроек. load() подставляет в
// program первого кандидата реестра, так что «в поле стоит clangd» ещё не
// значит «человек выбрал именно clangd»: пока значение совпадает с реестром
// (или поле пустое), пробуются все кандидаты — иначе clangd-18 из
// дистрибутива не нашёлся бы никогда. Своё значение — ровно одна программа.
QStringList lspProgramCandidates(const LspServerSettings &server);

struct LspSettings
{
    // По записи на каждый язык из реестра; значения по умолчанию подставлены,
    // поэтому лист настроек всегда показывает полную картину.
    QVector<LspServerSettings> servers;

    static QString filePath();
    static LspSettings load();
    bool save(QString *error = nullptr) const;

    const LspServerSettings *serverFor(const QString &language) const;
};
