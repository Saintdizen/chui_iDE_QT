#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

// Файловые инструменты агента (list_dir, read_file, file_skeleton,
// search_text, edit_file, write_file) без сети, QProcess и QObject: чистые
// функции над файловой системой. Отдельный юнит намеренно — правила чтения
// диапазонами, однозначности find, CRLF/BOM и скелета файла проверяются
// тестами без модели и без UI.
//
// run_command сюда не входит: у него свой асинхронный путь с QProcess
// (см. ChatController::runNextCall).
namespace FileTools {

// Снимок состояния контроллера для рабочего потока: сама задача не имеет
// права читать поля контроллера, пока UI-поток их меняет.
struct Context
{
    QString root;   // корень проекта; пустой — инструменты запрещены
    QString access; // ask | full: запись только при full
};

struct Result
{
    QString output; // сырой вывод — уйдёт модели (обрезанный контроллером)
    bool ok = true;
};

// Частичное чтение — правило, а не пожелание: без start_line/end_line файл
// читается целиком только до этого порога, иначе инструмент просит диапазон.
constexpr int kReadWholeFileLimit = 600;
// Сколько строк максимум отдаёт один read_file (даже если диапазон шире).
constexpr int kReadRangeLimit = 400;
// Скелет файла: сколько сигнатур максимум уходит модели и какой длины строка.
constexpr int kSkeletonMaxLines = 150;
constexpr int kSkeletonLineLimit = 160;
// Сколько вывода инструмента уходит модели: дальше — обрезка с пометкой.
constexpr int kToolClipLimit = 12000;

// Путь внутри корня проекта или пустая строка: агент не выходит за корень,
// даже если модель попросит «../../etc/passwd» или абсолютный путь.
QString resolveInProject(const QString &root, const QString &path, bool *ok);

// Вывод инструмента, который считается ошибкой: карточка красит шапку,
// а модель получает текст, чтобы поправить аргументы следующего вызова.
bool looksLikeError(const QString &output);

// Скелет файла: сигнатуры с номерами строк по расширению (C++, QML, Python,
// JS/TS, Markdown). Эвристика, а не AST — см. TASKS.md.
QString skeleton(const QString &path, const QString &text);

// Один файловый вызов. Неизвестный инструмент — ошибка с текстом, а не пустой
// результат: модель должна увидеть, что имя не то.
Result run(const Context &context, const QString &name, const QJsonObject &arguments);

} // namespace FileTools
