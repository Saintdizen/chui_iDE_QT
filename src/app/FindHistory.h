#pragma once

#include <QString>
#include <QStringList>

// FindHistory — строки, которые искали в файле: панель поиска начинается с
// прошлого запроса, а не с пустого поля.
//
// Отдельный юнит рядом с TreeState и SessionSnapshot, потому что:
//   * это один файл на всё приложение (find.json), а не свойство панели:
//     строка поиска переживает и смену вкладки, и перезапуск;
//   * формат и потолки видно тесту без окна — правки в панели QML так не
//     проверишь;
//   * пишется из QML через ApplicationController — тем же путём, что и
//     состояние дерева.
class FindHistory
{
public:
    // Версия формата: чужой файл не разбирается. История поиска — удобство, и
    // знакомиться с незнакомым форматом ради него незачем.
    static constexpr int kVersion = 1;
    // Потолок: двадцать последних запросов. Больше — это уже не «недавнее», а
    // свалка, в которой нужного не найти.
    static constexpr int kMaxEntries = 20;
    // Длинная строка — это вставленный кусок файла, а не запрос: в историю он
    // не идёт, иначе одна вставка вытеснила бы десять настоящих запросов.
    static constexpr int kMaxLength = 200;

    // find.json рядом с session.json, tree.json и ai.ini; CHUI_FIND_JSON
    // подменяет путь — тесты и смоук не трогают боевой файл (и наоборот).
    static QString filePath();

    // Новый запрос встаёт первым, прежнее вхождение поднимается наверх, пустые
    // и слишком длинные отбрасываются, хвост за потолком срезается. Чистая
    // функция: порядок и потолки проверяются без файла.
    static QStringList remember(const QStringList &entries, const QString &needle);

    static QString toJson(const QStringList &entries);
    static bool fromJson(const QString &json, QStringList *entries, QString *error = nullptr);
    // Атомарная запись (QSaveFile): половина файла хуже, чем его отсутствие.
    // Права — только владельцу (PrivateFiles): в строке поиска бывает кусок
    // чужого кода, и читать его соседям по машине незачем.
    static bool write(const QString &json, QString *error = nullptr);
    // false — истории ещё нет (это не ошибка: панель откроется с пустым полем);
    // error заполняется, только когда файл испорчен.
    static bool load(QStringList *entries, QString *error = nullptr);
    static bool save(const QStringList &entries, QString *error = nullptr);
};
