#pragma once

#include <QString>
#include <QStringList>

// FindHistory — строки, которые искали в файле, и на что заменяли: панель
// поиска начинается с прошлого запроса, а поле «Заменить на…» — с прошлой
// замены, а не с пустоты (TASKS.md, P8: в VS Code история общая у поиска и
// замены).
//
// Отдельный юнит рядом с TreeState и SessionSnapshot, потому что:
//   * это один файл на всё приложение (find.json), а не свойство панели:
//     строки переживают и смену вкладки, и перезапуск;
//   * формат и потолки видно тесту без окна — правки в панели QML так не
//     проверишь;
//   * пишется из QML через ApplicationController — тем же путём, что и
//     состояние дерева.
class FindHistory
{
public:
    // Версия формата: чужой файл не разбирается. История поиска — удобство, и
    // знакомиться с незнакомым форматом ради него незачем. Версия 2 добавила
    // второй список (замены); файл версии 1 читается — это прошлое формата, а
    // не чужой формат, и терять из-за него запросы незачем.
    static constexpr int kVersion = 2;
    static constexpr int kOldestVersion = 1;
    // Потолок на каждый список: двадцать последних строк. Больше — это уже не
    // «недавнее», а свалка, в которой нужного не найти.
    static constexpr int kMaxEntries = 20;
    // Длинная строка — это вставленный кусок файла, а не запрос: в историю он
    // не идёт, иначе одна вставка вытеснила бы десять настоящих.
    static constexpr int kMaxLength = 200;

    // Две истории одного файла. Именно два списка, а не пары «искал → заменил»:
    // замена не всегда идёт вместе с поиском (её правят перед нажатием, а то и
    // вставляют из буфера), и связь между строками только путала бы.
    struct Lists
    {
        QStringList searches;
        QStringList replacements;
        bool isEmpty() const { return searches.isEmpty() && replacements.isEmpty(); }
        bool operator==(const Lists &other) const
        {
            return searches == other.searches && replacements == other.replacements;
        }
        bool operator!=(const Lists &other) const { return !(*this == other); }
    };

    // find.json рядом с session.json, tree.json и ai.ini; CHUI_FIND_JSON
    // подменяет путь — тесты и смоук не трогают боевой файл (и наоборот).
    static QString filePath();

    // Новый запрос встаёт первым, прежнее вхождение поднимается наверх, пустые
    // и слишком длинные отбрасываются, хвост за потолком срезается. Чистая
    // функция: порядок и потолки проверяются без файла.
    static Lists remember(const Lists &lists, const QString &needle);

    // То же для замены. Отличие одно, и оно по делу: строка из одних пробелов
    // остаётся — заменить найденное на пробел это настоящая правка, а искать
    // по строке из пробелов бессмысленно. Полностью пустая по-прежнему
    // отбрасывается: подставлять в пустое поле нечего.
    static Lists rememberReplace(const Lists &lists, const QString &replacement);

    static QString toJson(const Lists &lists);
    static bool fromJson(const QString &json, Lists *lists, QString *error = nullptr);
    // Атомарная запись (QSaveFile): половина файла хуже, чем его отсутствие.
    // Права — только владельцу (PrivateFiles): в строке поиска бывает кусок
    // чужого кода, и читать его соседям по машине незачем.
    static bool write(const QString &json, QString *error = nullptr);
    // false — истории ещё нет (это не ошибка: панель откроется с пустым полем);
    // error заполняется, только когда файл испорчен.
    static bool load(Lists *lists, QString *error = nullptr);
    static bool save(const Lists &lists, QString *error = nullptr);
};
