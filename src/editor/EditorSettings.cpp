#include "editor/EditorSettings.h"

#include "app/SettingsFile.h"

#include <QFile>
#include <QSettings>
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

static int boundedScrollWheelLines(int value)
{
    return qBound(EditorSettings::kMinScrollWheelLines, value,
                  EditorSettings::kMaxScrollWheelLines);
}

QString EditorSettings::autocloseModeName(AutocloseMode mode)
{
    switch (mode) {
    case AutocloseMode::BeforeWhitespace: return QStringLiteral("beforeWhitespace");
    case AutocloseMode::LanguageDefined: return QStringLiteral("languageDefined");
    case AutocloseMode::Off: break;
    }
    return QStringLiteral("off");
}

EditorSettings::AutocloseMode EditorSettings::autocloseModeFromName(const QString &name)
{
    // Старое bool-значение из ini: true — как было, то есть пары ставить.
    if (name.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0)
        return AutocloseMode::LanguageDefined;
    if (name == QLatin1String("beforeWhitespace"))
        return AutocloseMode::BeforeWhitespace;
    if (name == QLatin1String("languageDefined") || name == QLatin1String("always"))
        return AutocloseMode::LanguageDefined;
    // «off», «false» и любое чужое имя — выключено: пары не ставить лучше,
    // чем ставить по неизвестно какому правилу.
    return AutocloseMode::Off;
}

QString EditorSettings::autosaveModeName(AutosaveMode mode)
{
    switch (mode) {
    case AutosaveMode::AfterDelay: return QStringLiteral("afterDelay");
    case AutosaveMode::OnFocusChange: return QStringLiteral("onFocusChange");
    case AutosaveMode::OnWindowChange: return QStringLiteral("onWindowChange");
    case AutosaveMode::Off: break;
    }
    return QStringLiteral("off");
}

EditorSettings::AutosaveMode EditorSettings::autosaveModeFromName(const QString &name)
{
    if (name == QLatin1String("afterDelay"))
        return AutosaveMode::AfterDelay;
    if (name == QLatin1String("onFocusChange"))
        return AutosaveMode::OnFocusChange;
    if (name == QLatin1String("onWindowChange"))
        return AutosaveMode::OnWindowChange;
    // И «off», и чужое имя: незнакомого режима не бывает, а писать файлы по
    // неизвестно какому событию — хуже, чем не писать вовсе.
    return AutosaveMode::Off;
}

bool EditorSettings::autosaveOn(const QString &event) const
{
    switch (autosaveMode) {
    case AutosaveMode::AfterDelay:
        // Таймер без периода не тикает: «afterDelay» без секунд — всё равно off.
        return event == QLatin1String("afterDelay") && autosaveSeconds > 0;
    case AutosaveMode::OnFocusChange: return event == QLatin1String("focusChange");
    case AutosaveMode::OnWindowChange: return event == QLatin1String("windowChange");
    case AutosaveMode::Off: break;
    }
    return false;
}

QString EditorSettings::filePath()
{
    // CHUI_EDITOR_INI — отдельный файл: тесты и портативный запуск не должны
    // трогать настройки разработчика.
    return SettingsFile::path("CHUI_EDITOR_INI", QStringLiteral("editor.ini"));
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
    // Три значения (off/beforeWhitespace/languageDefined); в старом ini лежал
    // bool — «true» читается как languageDefined, «false» как off.
    if (ini.contains(QStringLiteral("autoClosingBrackets"))) {
        const QVariant value = ini.value(QStringLiteral("autoClosingBrackets"));
        if (value.typeId() == QMetaType::Bool)
            settings.autoClosingBrackets = value.toBool()
                                               ? EditorSettings::AutocloseMode::LanguageDefined
                                               : EditorSettings::AutocloseMode::Off;
        else
            settings.autoClosingBrackets = autocloseModeFromName(value.toString());
    }
    settings.autoClosingDelete =
        ini.value(QStringLiteral("autoClosingDelete"), settings.autoClosingDelete).toBool();
    settings.autoSurround =
        ini.value(QStringLiteral("autoSurround"), settings.autoSurround).toBool();
    settings.trimTrailingWhitespace =
        ini.value(QStringLiteral("trimTrailingWhitespace"), settings.trimTrailingWhitespace)
            .toBool();
    settings.insertFinalNewline =
        ini.value(QStringLiteral("insertFinalNewline"), settings.insertFinalNewline).toBool();
    settings.formatOnSave =
        ini.value(QStringLiteral("formatOnSave"), settings.formatOnSave).toBool();
    settings.autosaveSeconds = boundedAutosave(
        ini.value(QStringLiteral("autosaveSeconds"), settings.autosaveSeconds).toInt());
    // Режим пишется с появлением onFocusChange/onWindowChange; в старом ini его
    // нет, и тогда работает прежнее правило: есть период — есть таймер.
    if (ini.contains(QStringLiteral("autosaveMode")))
        settings.autosaveMode =
            autosaveModeFromName(ini.value(QStringLiteral("autosaveMode")).toString());
    else if (settings.autosaveSeconds > 0)
        settings.autosaveMode = EditorSettings::AutosaveMode::AfterDelay;
    settings.ghostText = ini.value(QStringLiteral("ghostText"), settings.ghostText).toBool();
    ini.endGroup();
    // Проводник: своя группа — ключ так и называется в VS Code
    // (explorer.autoOpenDroppedFile).
    ini.beginGroup(QStringLiteral("explorer"));
    settings.autoOpenDroppedFile =
        ini.value(QStringLiteral("autoOpenDroppedFile"), settings.autoOpenDroppedFile).toBool();
    ini.endGroup();
    ini.beginGroup(QStringLiteral("window"));
    settings.scrollWheelLines = boundedScrollWheelLines(
        ini.value(QStringLiteral("scrollWheelLines"), settings.scrollWheelLines).toInt());
    ini.endGroup();
    return settings;
}

bool EditorSettings::save(QString *error) const
{
    const QString path = filePath();
    if (!SettingsFile::prepareDirectory(path, error))
        return false;

    QSettings ini(path, QSettings::IniFormat);
    ini.beginGroup(QStringLiteral("editor"));
    ini.setValue(QStringLiteral("fontSize"), boundedFontSize(fontSize));
    ini.setValue(QStringLiteral("wrapLines"), wrapLines);
    ini.setValue(QStringLiteral("indentWidth"), boundedIndent(indentWidth));
    ini.setValue(QStringLiteral("autoClosingBrackets"), autocloseModeName(autoClosingBrackets));
    ini.setValue(QStringLiteral("autoClosingDelete"), autoClosingDelete);
    ini.setValue(QStringLiteral("autoSurround"), autoSurround);
    ini.setValue(QStringLiteral("trimTrailingWhitespace"), trimTrailingWhitespace);
    ini.setValue(QStringLiteral("insertFinalNewline"), insertFinalNewline);
    ini.setValue(QStringLiteral("formatOnSave"), formatOnSave);
    ini.setValue(QStringLiteral("autosaveSeconds"), boundedAutosave(autosaveSeconds));
    ini.setValue(QStringLiteral("autosaveMode"), autosaveModeName(autosaveMode));
    ini.setValue(QStringLiteral("ghostText"), ghostText);
    ini.endGroup();
    ini.beginGroup(QStringLiteral("explorer"));
    ini.setValue(QStringLiteral("autoOpenDroppedFile"), autoOpenDroppedFile);
    ini.endGroup();
    ini.beginGroup(QStringLiteral("window"));
    ini.setValue(QStringLiteral("scrollWheelLines"), boundedScrollWheelLines(scrollWheelLines));
    ini.endGroup();
    return SettingsFile::commit(ini, path, error);
}
