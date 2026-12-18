#pragma once

#include <QString>

class QSettings;

// Файл настроек узла: где он лежит и как его записать.
//
// Файлов девять — editor.ini, lsp.ini, python.ini, ai.ini, terminal.ini,
// layout.ini, tree.json, find.json, session.json — а правило одно: каталог
// конфигурации (AppConfigLocation), и переменная окружения перебивает путь
// целиком, чтобы тесты и портативный запуск не трогали настройки
// разработчика (и наоборот).
// Девять копий этого правила разошлись бы при первой же правке: один узел
// создавал бы каталог, другой молча терял бы запись.
namespace SettingsFile {

// Путь к файлу настроек. Переменная envName задана и непуста — её значение
// берётся как есть, без добавления имени файла: она указывает на файл целиком.
QString path(const char *envName, const QString &fileName);

// Создать каталог файла. false — каталог не создан, причина в error.
// nullptr в error годится: у кого-то (ai.ini) запись идёт молча.
bool prepareDirectory(const QString &path, QString *error);

// Дописать ini на диск и проверить, что запись не отказала. Без sync() и
// status() отказ диска выглядел бы как сохранённые настройки.
bool commit(QSettings &ini, const QString &path, QString *error);

} // namespace SettingsFile
