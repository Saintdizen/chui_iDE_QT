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
    QString language;        // cpp, qml, python, javascript, rust
    QString title;           // подпись в листе настроек
    QStringList extensions;  // расширения без точки
    QStringList programs;    // кандидаты в PATH, первый найденный побеждает
    QStringList arguments;
};

const QVector<LspLanguageDefaults> &lspDefaultLanguages();

// Язык сервера по расширению файла ("" — сервера нет).
QString lspLanguageForPath(const QString &path);

// Есть ли такая программа: имя ищется в PATH, путь проверяется напрямую.
bool lspProgramAvailable(const QString &program);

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
