#include "app/SettingsFile.h"

#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QtGlobal>

QString SettingsFile::path(const char *envName, const QString &fileName)
{
    // Значение переменной не чистим: путь из неё — это путь, который тест или
    // портативный запуск уже подставил сам.
    if (envName && *envName) {
        const QString override = qEnvironmentVariable(envName);
        if (!override.isEmpty())
            return override;
    }

    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return dir + QLatin1Char('/') + fileName;
}

bool SettingsFile::prepareDirectory(const QString &path, QString *error)
{
    const QString dir = QFileInfo(path).absolutePath();
    if (QDir().mkpath(dir))
        return true;

    if (error)
        *error = QStringLiteral("Не удалось создать каталог настроек: %1").arg(dir);
    return false;
}

bool SettingsFile::commit(QSettings &ini, const QString &path, QString *error)
{
    ini.sync();
    if (ini.status() == QSettings::NoError)
        return true;

    if (error)
        *error = QStringLiteral("Не удалось записать %1").arg(path);
    return false;
}
