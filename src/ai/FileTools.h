#pragma once

#include <QHash>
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
    // Отпечатки последнего чтения: путь относительно корня -> sha1, который
    // модель видела. Нужен, потому что base_sha1 передаёт только модель: файл,
    // изменённый после чтения командой (run_command, git checkout, скрипт),
    // иначе правился бы молча — сверка с журналом ловит это и без отпечатка.
    QHash<QString, QString> readStamps;
};

struct Result
{
    QString output; // сырой вывод — уйдёт модели (обрезанный контроллером)
    bool ok = true;
    // Чем вызов обновил журнал чтения: read_file — что прочитано, edit_file и
    // write_file — что записано. Пустой path — обновлять нечего.
    QString stampPath;
    QString stamp;
};

// Частичное чтение — правило, а не пожелание: без start_line/end_line файл
// читается целиком только до этого порога (и только если влезает в бюджет
// вывода), иначе инструмент просит диапазон. Порог — по замеру проекта:
// медиана 47 байт на строку, 200 строк — это ≈9 КБ, а бывшие 600 давали
// 28 КБ и ≈7 тыс. токенов — вдвое дороже всего бюджета одного вывода.
constexpr int kReadWholeFileLimit = 200;
// Сколько строк максимум отдаёт один read_file даже при широком диапазоне.
// Предохранитель от «прочитай весь файл»; реальный срез делает бюджет вывода:
// в kToolClipLimit влезает ≈250 строк медианного файла и ≈160 плотного.
constexpr int kReadRangeLimit = 400;
// Скелет файла: сколько сигнатур максимум уходит модели и какой длины строка.
// Замер: 150 сигнатур по 60-75 байт — 9-11 КБ, в рамках бюджета вывода.
constexpr int kSkeletonMaxLines = 150;
constexpr int kSkeletonLineLimit = 160;
// Сколько вывода инструмента уходит модели: дальше — обрезка с пометкой.
// 12 КБ ≈ 3 тыс. токенов ASCII (кириллица вдвое дороже) — цена одного шага,
// которую ещё можно платить несколько раз подряд.
constexpr int kToolClipLimit = 12000;

// Путь внутри корня проекта или пустая строка: агент не выходит за корень,
// даже если модель попросит «../../etc/passwd» или абсолютный путь.
QString resolveInProject(const QString &root, const QString &path, bool *ok);

// Вывод инструмента, который считается ошибкой: карточка красит шапку,
// а модель получает текст, чтобы поправить аргументы следующего вызова.
bool looksLikeError(const QString &output);

// Скелет файла: сигнатуры с номерами строк по расширению (C++, C, QML,
// Python, JS, Markdown). Для языков с грамматикой — AST tree-sitter
// (Skeleton), Markdown и сборка без CHUI_WITH_TREE_SITTER — эвристика ниже.
QString skeleton(const QString &path, const QString &text);

// Один файловый вызов. Неизвестный инструмент — ошибка с текстом, а не пустой
// результат: модель должна увидеть, что имя не то.
Result run(const Context &context, const QString &name, const QJsonObject &arguments);

} // namespace FileTools
