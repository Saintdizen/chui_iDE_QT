#include "app/LayoutState.h"

#include "app/SettingsFile.h"

#include <QSettings>

QString LayoutState::filePath()
{
    return SettingsFile::path("CHUI_LAYOUT_INI", QStringLiteral("layout.ini"));
}

namespace {

// Ключ панели читается строкой: спрятано только то, что записано словом
// «false» (так его пишет QSettings). Мусор в файле — от руки или от чужой
// версии — оставляет панель на месте: пустое окно вместо рабочей области
// человек не поймёт, а лишний ключ поправит.
bool panelVisible(QSettings &ini, const QString &key)
{
    return ini.value(key, QStringLiteral("true"))
               .toString()
               .compare(QLatin1String("false"), Qt::CaseInsensitive) != 0;
}

} // namespace

LayoutState::Panels LayoutState::load()
{
    Panels panels;
    QSettings ini(filePath(), QSettings::IniFormat);
    ini.beginGroup(QStringLiteral("panels"));
    panels.explorer = panelVisible(ini, QStringLiteral("explorer"));
    panels.editor = panelVisible(ini, QStringLiteral("editor"));
    panels.chat = panelVisible(ini, QStringLiteral("chat"));
    ini.endGroup();
    return panels;
}

bool LayoutState::save(const Panels &panels, QString *error)
{
    const QString path = filePath();
    if (!SettingsFile::prepareDirectory(path, error))
        return false;

    QSettings ini(path, QSettings::IniFormat);
    ini.beginGroup(QStringLiteral("panels"));
    ini.setValue(QStringLiteral("explorer"), panels.explorer);
    ini.setValue(QStringLiteral("editor"), panels.editor);
    ini.setValue(QStringLiteral("chat"), panels.chat);
    ini.endGroup();
    return SettingsFile::commit(ini, path, error);
}
