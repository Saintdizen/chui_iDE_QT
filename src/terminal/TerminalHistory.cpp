#include "TerminalHistory.h"

#include <QtCore/QByteArray>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonValue>
#include <QtCore/QSettings>
#include <QtCore/QStandardPaths>
#include <QtCore/QVariant>
#include <QtCore/QtGlobal>

#include <algorithm>

// Формат файла — ini, но с двумя предосторожностями. Обе выяснились на живом
// QSettings, а не из документации:
//  * имя ключа — hex, а не процентная кодировка пути: «%2F» QSettings
//    раскодирует и заведёт вложенные группы («projects/home/…»), после чего
//    childKeys() в группе пуст и история не читается;
//  * значение — base64 от JSON-массива: значение с запятыми QSettings читает
//    обратно как QStringList, и команда «echo 1, 2» разваливается на куски.
namespace {
const char kProjectsGroup[] = "projects";

QString encodeScope(const QString &workingDirectory)
{
    QString path = workingDirectory.trimmed();
    if (path.isEmpty())
        return QStringLiteral("default");
    path = QDir::cleanPath(QDir(path).absolutePath());
    return QString::fromLatin1(path.toUtf8().toHex());
}

QString encodeCommands(const QStringList &commands)
{
    QJsonArray array;
    for (const QString &command : commands)
        array.append(command);
    return QString::fromLatin1(QJsonDocument(array).toJson(QJsonDocument::Compact).toBase64());
}

QStringList decodeCommands(const QString &value)
{
    const QByteArray json = QByteArray::fromBase64(value.toLatin1());
    const QJsonDocument document = QJsonDocument::fromJson(json);
    if (!document.isArray())
        return {};
    QStringList commands;
    const QJsonArray array = document.array();
    commands.reserve(array.size());
    for (const QJsonValue &item : array) {
        const QString command = item.toString().trimmed();
        if (!command.isEmpty())
            commands.append(command);
    }
    return commands;
}
} // namespace

QString TerminalHistory::filePath()
{
    // CHUI_TERMINAL_INI — отдельный файл: тесты не должны трогать историю
    // разработчика.
    const QString override = qEnvironmentVariable("CHUI_TERMINAL_INI");
    if (!override.isEmpty())
        return override;

    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return dir + QStringLiteral("/terminal.ini");
}

QString TerminalHistory::scopeKey(const QString &workingDirectory)
{
    return encodeScope(workingDirectory);
}

QStringList TerminalHistory::commands(const QString &scope) const
{
    return m_commands.value(scopeKey(scope));
}

QStringList TerminalHistory::recent(const QString &scope) const
{
    QStringList result = commands(scope);
    std::reverse(result.begin(), result.end());
    return result;
}

bool TerminalHistory::add(const QString &scope, const QString &command)
{
    // Перевод строки в команде значил бы, что записали сразу несколько:
    // накопитель такое не отдаёт, но QML зовёт rememberCommand и напрямую.
    const QString value = command.trimmed();
    if (value.isEmpty() || value.contains(QLatin1Char('\n')))
        return false;

    QStringList &list = m_commands[scopeKey(scope)];
    if (!list.isEmpty() && list.last() == value)
        return false; // повтор последней команды не меняет историю
    list.removeAll(value);
    list.append(value);
    while (list.size() > kMaxCommands)
        list.removeFirst();
    return true;
}

bool TerminalHistory::remove(const QString &scope, const QString &command)
{
    const auto it = m_commands.find(scopeKey(scope));
    if (it == m_commands.end())
        return false;
    if (it.value().removeAll(command.trimmed()) == 0)
        return false;
    if (it.value().isEmpty())
        m_commands.erase(it);
    return true;
}

void TerminalHistory::clear(const QString &scope)
{
    m_commands.remove(scopeKey(scope));
}

bool TerminalHistory::load(QString *error)
{
    m_commands.clear();

    const QString path = filePath();
    if (!QFile::exists(path))
        return true;

    QSettings ini(path, QSettings::IniFormat);
    ini.beginGroup(QLatin1String(kProjectsGroup));
    const QStringList keys = ini.childKeys();
    for (const QString &key : keys) {
        QStringList commands = decodeCommands(ini.value(key).toString());
        while (commands.size() > kMaxCommands)
            commands.removeFirst();
        if (!commands.isEmpty())
            m_commands.insert(key, commands);
    }
    ini.endGroup();

    if (ini.status() != QSettings::NoError) {
        if (error)
            *error = QStringLiteral("Не удалось прочитать %1").arg(path);
        return false;
    }
    return true;
}

bool TerminalHistory::save(QString *error) const
{
    const QString path = filePath();
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        if (error)
            *error = QStringLiteral("Не удалось создать каталог настроек: %1")
                         .arg(QFileInfo(path).absolutePath());
        return false;
    }

    QSettings ini(path, QSettings::IniFormat);
    // Группа пишется целиком: удалённые проекты не должны оставаться в файле.
    ini.remove(QLatin1String(kProjectsGroup));
    ini.beginGroup(QLatin1String(kProjectsGroup));
    for (auto it = m_commands.cbegin(); it != m_commands.cend(); ++it) {
        if (it.value().isEmpty())
            continue;
        ini.setValue(it.key(), encodeCommands(it.value()));
    }
    ini.endGroup();
    ini.sync();

    if (ini.status() != QSettings::NoError) {
        if (error)
            *error = QStringLiteral("Не удалось записать %1").arg(path);
        return false;
    }
    return true;
}
