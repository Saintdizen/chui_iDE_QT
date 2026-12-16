#pragma once

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVariantList>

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
    // ask | confirm | full: запись запрещена только при ask. Режим
    // подтверждения сюда приходит уже разрешённым на конкретный вызов —
    // разрешение спрашивает ChatController (см. startApproval).
    QString access;
    // Отпечатки последнего чтения: путь относительно корня -> sha1, который
    // модель видела. Нужен, потому что base_sha1 передаёт только модель: файл,
    // изменённый после чтения командой (run_command, git checkout, скрипт),
    // иначе правился бы молча — сверка с журналом ловит это и без отпечатка.
    // {} не для красоты: с явным инициализатором агрегат Context{root, access}
    // остаётся полным, и -Wmissing-field-initializers (const-объекты в тестах)
    // не считает журнал забытым полем.
    QHash<QString, QString> readStamps{};
    // Что модель уже прочитала в этом ходе: путь (тот же ключ, что у журнала
    // чтения) -> «sha1|first-last;first-last» (см. coverMerge). Повторное чтение
    // того же диапазона при неизменном файле — шапка «без изменений» вместо
    // текста: текст уже в шаге хода, а второй раз он стоил бы столько же.
    // Ход кончился (или вывод шага сокращён) — записи снимает контроллер.
    QHash<QString, QString> readCovers{};
};

struct Result
{
    QString output; // сырой вывод — уйдёт модели (обрезанный контроллером)
    bool ok = true;
    // Чем вызов обновил журнал чтения: read_file — что прочитано, edit_file и
    // write_file — что записано. Пустой path — обновлять нечего.
    QString stampPath;
    QString stamp;
    // Какой диапазон строк отдал read_file (после среза по файлу). -1 — вызов
    // файла не читал. По нему контроллер дописывает журнал диапазонов
    // (Context::readCovers): рабочий поток правит только свою копию снимка.
    int readFirst = -1;
    int readLast = -1;
    // Какие строки изменила запись — с нуля, по новому тексту. -1 — вызов
    // ничего не записывал или границы не считались. Нужно агенту: после
    // успешной правки он просит у сервера rangeFormatting именно по этому
    // диапазону, а не по всему файлу.
    int changeStartLine = -1;
    int changeEndLine = -1;
    // Абсолютные пути того, что вызов записал на диск. Это не для модели, а для
    // языкового сервера: агент пишет файл мимо редактора, сервер о новой версии
    // не знает, и диагностика в панели остаётся от старого текста. По этому
    // списку контроллер шлёт workspace/didChangeWatchedFiles.
    QStringList writtenPaths;
    // Все отпечатки вызова сразу: read_files отдаёт обзор по маске, то есть
    // до kGlobFileLimit файлов в одном ответе, а stampPath называет только
    // один. Ключ — путь относительно корня, значение — sha1 файла. Без этого
    // правка без base_sha1 после обзора сверялась с пустым журналом и молча
    // писала поверх файла, изменённого в обход инструментов.
    QHash<QString, QString> stamps;
    // id снимка прежнего текста (см. ai/FileHistory.h): по нему лента шага
    // предлагает «вернуть как было». Пустой — правка ничего не писала или
    // снимок не сделался.
    QString snapshotId;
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
// Чтение по маске (read_files): сколько файлов за раз и сколько строк из
// каждого. Маска «**/*.h» иначе вытянула бы весь проект в один ответ.
constexpr int kGlobFileLimit = 12;
constexpr int kGlobLinesPerFile = 40;
// Потолок файла, для которого обзор считает sha1: отпечаток верен только по
// байтам целиком, а минифицированную сборку в проекте незачем тащить в память
// обзора. Выше порога в шапке честное «sha1 нет», а не хеш огрызка.
// Тот же порог — потолок file_skeleton: скелет тоже читает файл целиком.
// Карта от сервера (formatDocumentSymbols) читает не файл, а ответ сервера,
// поэтому потолок у неё свой — по числу объявлений.
constexpr int kDocumentSymbolLimit = 400;
constexpr int kGlobHashLimit = 4 * 1024 * 1024;
// Сколько вывода инструмента уходит модели: дальше — обрезка с пометкой.
// 12 КБ ≈ 3 тыс. токенов ASCII (кириллица вдвое дороже) — цена одного шага,
// которую ещё можно платить несколько раз подряд. Считается в байтах UTF-8
// (clipToBytes), а не в символах QString: иначе кириллица выходила бы вдвое
// дороже обещанного.
constexpr int kToolClipLimit = 12000;

// Длина текста в байтах UTF-8. Бюджет вывода обещан в килобайтах, поэтому
// все замеры идут этой линейкой, а не QString::size() (UTF-16).
int utf8Bytes(const QString &text);

// Обрезка вывода по байтовому бюджету с пометкой «… ответ обрезан».
QString clipToBytes(const QString &text, int limit);

// Путь внутри корня проекта или пустая строка: агент не выходит за корень,
// даже если модель попросит «../../etc/passwd» или абсолютный путь.
QString resolveInProject(const QString &root, const QString &path, bool *ok);

// Ключ журналов чтения: путь так, как его видит модель, — относительно
// канонизированного корня. Модель может передать и абсолютный путь, и
// «./src/a.cpp»: ключ один.
QString journalKey(const QString &root, const QString &filePath);

// Журнал прочитанных диапазонов («sha1|first-last;…»): есть ли диапазон
// first-last в записи на этом же отпечатке файла, и та же запись с
// добавленным диапазоном. Файл изменился (отпечаток другой) — журнал
// начинается заново: старые диапазоны к новому тексту не относятся.
bool coverContains(const QString &cover, const QString &stamp, int first, int last);
QString coverMerge(const QString &cover, const QString &stamp, int first, int last);

// Вывод инструмента, который считается ошибкой: карточка красит шапку,
// а модель получает текст, чтобы поправить аргументы следующего вызова.
bool looksLikeError(const QString &output);

// Сколько мест отдаёт find_references и сколько символов строки-контекста.
// Тот же довод, что у kSearchHits: дальше модель всё равно не читает, а шаг
// дорожает с каждой строкой. Строка обрезается: минифицированный файл иначе
// положил бы весь вывод в одну строку.
constexpr int kReferenceLimit = 10;
constexpr int kReferenceLineLimit = 200;

// Вывод find_references по местам от языкового сервера (Location: path, line,
// character — строки с нуля): «путь:строка: строка-контекст», путь — от корня
// проекта. Строки контекста читаются с диска ровно те, что назвал сервер:
// файл мог быть не открытым, а read_file ради десяти строк звать незачем.
// Повторные места на одной строке схлопываются, лишние — честной подписью.
QString formatReferences(const QString &root, const QVariantList &locations);

// Вывод find_symbol по ответу workspace/symbol ({name, kindName, container,
// path, line, character}; строки — с нуля, line может отсутствовать): по
// строке на объявление — «container::name (вид) — путь:строка». Пустой
// ответ — честная подсказка, куда смотреть дальше (file_skeleton/search_text).
QString formatWorkspaceSymbols(const QString &root, const QString &query,
                               const QVariantList &symbols);

// Вывод file_skeleton по ответу documentSymbol ({name, kindName, container,
// detail, depth, line, endLine}; строки — с нуля): по строке на объявление —
// «12|  метод send(int)» с видом, контейнером и detail. Вложенность —
// отступом (depth): карта читается как дерево, а не как список.
QString formatDocumentSymbols(const QString &path, const QVariantList &symbols);

// Вывод call_hierarchy: шапка символа и по строке на второго участника —
// «имя — путь:строка», где строка взята из fromRanges сервера (у самого
// символа позиция — его объявление, а не место вызова). Направление берётся из
// поля direction самого ответа: incoming — кто зовёт, outgoing — кого зовёт.
// Список режется тем же kReferenceLimit: дальше модель не читает, а шаг дорожает.
QString formatCallHierarchy(const QString &root, const QVariantMap &hierarchy);

// Сколько строк диагностики отдаёт инструмент `diagnostics` и сколько символов
// сообщения. Потолки те же по смыслу, что у references: после двадцатой
// ошибки шаг дорожает, а текст ошибок компилятора бывает на полэкрана.
constexpr int kDiagnosticLimit = 20;
constexpr int kDiagnosticMessageLimit = 200;

// Вывод инструмента `diagnostics` по срезу DiagnosticsModel::allDiagnostics
// ({file, path, line, column, severity, message, source}, строки с нуля):
// шапка «ошибок N, предупреждений M» и строки «путь:строка: severity: текст».
// filterPath непустой — только этот файл (абсолютный путь); пусто — весь
// проект. Сначала ошибки, потом предупреждения: серити модели уже так
// отсортированы, но срез от чужого порядка не должен зависеть.
QString formatDiagnostics(const QString &root, const QString &filterPath,
                          const QVariantList &items);

// Файлы по маске: «src/*.cpp», «src/**/*.h», «*.qml». Возвращает абсолютные
// пути (отсортированные), каталоги сборки и зависимостей пропускаются.
// «**/» — на любую глубину от корня: у QDirIterator таких глобов нет.
QStringList globFiles(const QString &root, const QString &pattern, int limit);

// Готовая команда запуска тестов проекта: чем она опознана — в той же строке.
// Пустая строка — способ не опознан: модель пользуется run_command как раньше.
// Автоматический выбор писался для того, чтобы модель не гадала между
// ctest/pytest/npm и не теряла шаг на «сборка не там».
// suite и function — фильтр по имени (класс/файл и функция); он входит в саму
// строку в синтаксисе опознанного запускающего: ctest -R с разделителем «.*»
// (Qt Test пишет «::», gtest — «.», и регулярное выражение кроет оба), pytest —
// node id для файла и -k для имени, npm — позиция файла и -t, cargo — подстрока
// «класс::функция», go — -run. make test фильтра не принимает: строка та же,
// что без него. Пустые оба — команда целиком, как раньше.
QString testCommand(const QString &root, const QString &suite = QString(),
                    const QString &function = QString());

// Скелет файла: сигнатуры с номерами строк по расширению (C++, C, QML,
// Python, JS, Markdown). Для языков с грамматикой — AST tree-sitter
// (Skeleton), Markdown и сборка без CHUI_WITH_TREE_SITTER — эвристика ниже.
QString skeleton(const QString &path, const QString &text);

// Дифф правки для модели, карточки замены и панели «правки хода»: один блок
// «- было / + стало» по общему префиксу и суффиксу. Пустая строка — тексты
// совпадают. Полный юникс-дифф пересказывал бы весь файл там, где изменилось
// одно место.
QString changedDiff(const QString &before, const QString &after);

// Правки языкового сервера — общий путь для переименования и форматирования.
// files — [{path, edits:[{line, character, endLine, endCharacter, newText}]}],
// координаты LSP: строки и колонки с нуля, character — в единицах UTF-16.
// Правки каждого файла применяются от конца к началу (сдвиги не съезжают),
// BOM и переводы строк сохраняются. Перекрывающиеся диапазоны и диапазоны вне
// файла — отказ целиком: половина правки хуже, чем никакой.
Result applyServerEdits(const Context &context, const QVariantList &files);

// Один файловый вызов. Неизвестный инструмент — ошибка с текстом, а не пустой
// результат: модель должна увидеть, что имя не то.
Result run(const Context &context, const QString &name, const QJsonObject &arguments);

} // namespace FileTools
