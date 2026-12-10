#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

// Треды — разговоры с агентом, по файлу на разговор. До этого лента жила
// только в памяти контроллера: `clear()` её стирал, а перезапуск начинался с
// пустой — вернуться к вчерашнему разговору было нельзя.
//
// Каталог подменяется CHUI_HISTORY_DIR — тем же ключом, что у снимков правок
// (FileHistory::dirPath): тесты и замеры не должны писать в боевой каталог,
// а один ключ на всю историю проще двух.
//
// Файл — один JSON: шапка (заголовок, время, токены) и строки ленты. Шапку
// читает список разговоров, поэтому она маленькая и лежит первой.
namespace ChatThreads {

// Каталог разговоров (создаётся при записи).
QString dirPath();

// Путь файла разговора: <dir>/<id>.json. Пустой путь — id не годится в имя
// файла (разделитель, «..»): id приходит из QML, доверять ему нельзя.
QString path(const QString &id);

// Файлы разговоров: id от новых к старым (по времени изменения).
QStringList ids();

// Разговор целиком (шапка + строки). Пустой объект — причина в error.
QJsonObject read(const QString &id, QString *error = nullptr);

// Запись разговора атомарно (QSaveFile): сбой не оставит половину файла.
bool write(const QString &id, const QJsonObject &root, QString *error = nullptr);

// Удаление файла разговора. false — файла не было или он не удалился.
bool remove(const QString &id);

// Дата шапки для списка: «01.02 12:34» из ISO-строки (пусто — пустая строка).
QString formatStamp(const QString &iso);

} // namespace ChatThreads
