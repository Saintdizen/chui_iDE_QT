#include "editor/EditorSettings.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QtGlobal>

// Всё, что пришло из файла или из окна настроек, проходит через эти границы:
// в ini может оказаться что угодно (правили руками), а зум в редакторе считает
// шагами и легко уходит за край.
static int boundedFontSize(int value)
{
    return qBound(EditorSettings::kMinFontSize, value, EditorSettings::kMaxFontSize);
}

static int boundedIndent(int value)
{
    return qBound(EditorSettings::kMinIndent, value, EditorSettings::kMaxIndent);
}

static int boundedAutosave(int value)
{
    return qBound(0, value, EditorSettings::kMaxAutosaveSeconds);
}

QString EditorSettings::filePath()
{
    // CHUI_EDITOR_INI — отдельный файл: тесты и портативный запуск не должны
    // трогать настройки разработчика.
    const QString override = qEnvironmentVariable("CHUI_EDITOR_INI");
    if (!override.isEmpty())
        return override;

    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return dir + QStringLiteral("/editor.ini");
}

EditorSettings EditorSettings::load()
{
    EditorSettings settings;
    const QString path = filePath();
    if (!QFile::exists(path))
        return settings;

    QSettings ini(path, QSettings::IniFormat);
    ini.beginGroup(QStringLiteral("editor"));
    settings.fontSize =
        boundedFontSize(ini.value(QStringLiteral("fontSize"), settings.fontSize).toInt());
    settings.wrapLines = ini.value(QStringLiteral("wrapLines"), settings.wrapLines).toBool();
    settings.indentWidth =
        boundedIndent(ini.value(QStringLiteral("indentWidth"), settings.indentWidth).toInt());
    settings.autoClosingBrackets =
        ini.value(QStringLiteral("autoClosingBrackets"), settings.autoClosingBrackets).toBool();
    settings.trimTrailingWhitespace =
        ini.value(QStringLiteral("trimTrailingWhitespace"), settings.trimTrailingWhitespace)
            .toBool();
    settings.insertFinalNewline =
        ini.value(QStringLiteral("insertFinalNewline"), settings.insertFinalNewline).toBool();
    settings.formatOnSave =
        ini.value(QStringLiteral("formatOnSave"), settings.formatOnSave).toBool();
    settings.autosaveSeconds = boundedAutosave(
        ini.value(QStringLiteral("autosaveSeconds"), settings.autosaveSeconds).toInt());
    ini.endGroup();
    return settings;
}

bool EditorSettings::save(QString *error) const
{
    const QString path = filePath();
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        if (error)
            *error = QStringLiteral("Не удалось создать каталог настроек: %1")
                         .arg(QFileInfo(path).absolutePath());
        return false;
    }

    QSettings ini(path, QSettings::IniFormat);
    ini.beginGroup(QStringLiteral("editor"));
    ini.setValue(QStringLiteral("fontSize"), boundedFontSize(fontSize));
    ini.setValue(QStringLiteral("wrapLines"), wrapLines);
    ini.setValue(QStringLiteral("indentWidth"), boundedIndent(indentWidth));
    ini.setValue(QStringLiteral("autoClosingBrackets"), autoClosingBrackets);
    ini.setValue(QStringLiteral("trimTrailingWhitespace"), trimTrailingWhitespace);
    ini.setValue(QStringLiteral("insertFinalNewline"), insertFinalNewline);
    ini.setValue(QStringLiteral("formatOnSave"), formatOnSave);
    ini.setValue(QStringLiteral("autosaveSeconds"), boundedAutosave(autosaveSeconds));
    ini.endGroup();
    ini.sync();
    if (ini.status() != QSettings::NoError) {
        if (error)
            *error = QStringLiteral("Не удалось записать %1").arg(path);
        return false;
    }
    return true;
}
