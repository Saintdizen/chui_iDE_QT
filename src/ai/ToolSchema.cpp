#include "ai/ToolSchema.h"

#include <QJsonObject>
#include <QStringList>

namespace {
// Свойство схемы; пустое описание не пишем вовсе — это лишние токены в каждом
// запросе шагового цикла, а имя аргумента говорит само за себя.
QJsonObject typed(const QString &type, const QString &description)
{
    QJsonObject property{{QStringLiteral("type"), type}};
    if (!description.isEmpty())
        property.insert(QStringLiteral("description"), description);
    return property;
}

// Инструменты, которые роду задачи не нужны. Род задачи называет человек
// командой композера — угадывать его по тексту запроса нечем и незачем:
// неполная схема на неверной догадке стоит дороже сэкономленных токенов.
// Пустой список (команды нет или она чужая) — вся схема, как раньше.
QStringList toolsNotForScope(const QString &scope)
{
    // /explain, /review и /plan не меняют файлы и не запускают команд:
    // запись, правка через сервер и git_diff им не нужны. Сеть остаётся —
    // объяснение часто опирается на документацию по известному адресу.
    if (scope == QLatin1String("/explain") || scope == QLatin1String("/review") ||
        scope == QLatin1String("/plan"))
        return {QStringLiteral("edit_file"),     QStringLiteral("write_file"),
                QStringLiteral("delete_file"),   QStringLiteral("move_file"),
                QStringLiteral("rename_symbol"), QStringLiteral("code_action"),
                QStringLiteral("run_command"),   QStringLiteral("test_command"),
                QStringLiteral("git_diff")};
    // /tests — по коду проекта: сеть (внешняя страница в запросе) не нужна,
    // а запись, команды и правка остаются.
    if (scope == QLatin1String("/tests"))
        return {QStringLiteral("web_fetch"), QStringLiteral("web_answer"),
                QStringLiteral("browser")};
    return {};
}

// Всё, чего не должно быть в схеме: ненужное роду задачи и выключенное
// человеком. Список один, потому что один и тот же ответ едят и схема, и
// правила — два списка разъехались бы.
QStringList droppedTools(const QString &scope, const QStringList &disabled)
{
    QStringList dropped = toolsNotForScope(scope);
    for (const QString &name : disabled) {
        const QString trimmed = name.trimmed();
        if (!trimmed.isEmpty() && !dropped.contains(trimmed))
            dropped.append(trimmed);
    }
    return dropped;
}

QJsonArray forScope(const QJsonArray &tools, const QString &scope, const QStringList &disabled)
{
    const QStringList dropped = droppedTools(scope, disabled);
    if (dropped.isEmpty())
        return tools;
    QJsonArray filtered;
    for (const QJsonValue &value : tools) {
        const QString name = value.toObject()
                                 .value(QStringLiteral("function"))
                                 .toObject()
                                 .value(QStringLiteral("name"))
                                 .toString();
        if (!dropped.contains(name))
            filtered.append(value);
    }
    return filtered;
}

} // namespace

namespace ToolSchema {

QStringList approvalTools()
{
    // Запись и перенос меняют файлы, run_command — чужой код на машине,
    // web_fetch/web_answer/browser — исходящий трафик, а браузер ещё и чужой
    // код в своей вкладке. Всё остальное (чтение, поиск, диагностика,
    // git_diff) идёт без вопроса: карточка на каждый read_file — помеха, а не
    // контроль, и в мире она ничего не меняет.
    return {QStringLiteral("edit_file"),     QStringLiteral("write_file"),
            QStringLiteral("delete_file"),   QStringLiteral("move_file"),
            QStringLiteral("rename_symbol"), QStringLiteral("code_action"),
            QStringLiteral("run_command"),   QStringLiteral("web_fetch"),
            QStringLiteral("web_answer"),    QStringLiteral("browser")};
}

QJsonArray definitions(const QString &access, const QString &scope, const QStringList &disabled)
{
    const auto makeTool = [](const QString &name, const QString &description,
                             const QJsonObject &properties, const QJsonArray &required) {
        return QJsonObject{
            {QStringLiteral("type"), QStringLiteral("function")},
            {QStringLiteral("function"),
             QJsonObject{{QStringLiteral("name"), name},
                         {QStringLiteral("description"), description},
                         {QStringLiteral("parameters"),
                          QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                                      {QStringLiteral("properties"), properties},
                                      {QStringLiteral("required"), required}}}}}};
    };

    const auto stringProperty = [](const QString &description) {
        return typed(QStringLiteral("string"), description);
    };
    const auto intProperty = [](const QString &description) {
        return typed(QStringLiteral("integer"), description);
    };
    const auto boolProperty = [](const QString &description) {
        return typed(QStringLiteral("boolean"), description);
    };

    // «путь от корня» — в каждом втором инструменте: хвост «проекта» стоил бы
    // десяток токенов на каждом шаге цикла и ничего не уточнял.
    const QJsonObject pathProperty = stringProperty(QStringLiteral("путь от корня"));

    QJsonArray tools;
    tools.append(makeTool(QStringLiteral("list_dir"),
                          QStringLiteral("Файлы и каталоги проекта (без рекурсии)."),
                          QJsonObject{{QStringLiteral("path"), pathProperty}}, QJsonArray{}));
    tools.append(makeTool(
        QStringLiteral("read_file"), QStringLiteral("Диапазон строк файла."),
        QJsonObject{
            {QStringLiteral("path"), pathProperty},
            {QStringLiteral("start_line"), intProperty(QStringLiteral("с какой строки (с 1)"))},
            {QStringLiteral("end_line"), intProperty(QStringLiteral("по какую строку"))}},
        QJsonArray{QStringLiteral("path")}));
    tools.append(makeTool(QStringLiteral("file_skeleton"),
                          QStringLiteral("Карта файла: объявления с номерами строк "
                                         "(C++, QML, Python, JS, MD)."),
                          QJsonObject{{QStringLiteral("path"), pathProperty}},
                          QJsonArray{QStringLiteral("path")}));
    tools.append(makeTool(QStringLiteral("search_text"),
                          QStringLiteral("Подстрока в файлах проекта, без учёта регистра."),
                          QJsonObject{{QStringLiteral("query"), stringProperty(QString())},
                                      {QStringLiteral("path"), pathProperty}},
                          QJsonArray{QStringLiteral("query")}));
    // Чтение, а не правка: доступно и в режиме «Спрашивать», как search_text.
    // Если сервера для файла нет, инструмент честно скажет об этом в выводе.
    tools.append(makeTool(
        QStringLiteral("find_references"),
        QStringLiteral("Кто использует символ в позиции: путь, строка."),
        QJsonObject{{QStringLiteral("path"), pathProperty},
                    {QStringLiteral("line"), intProperty(QStringLiteral("строка с 1"))},
                    {QStringLiteral("character"), intProperty(QStringLiteral("колонка с 1"))}},
        QJsonArray{QStringLiteral("path"), QStringLiteral("line")}));
    // Где объявлен символ: сервер отвечает по своему индексу проекта, поэтому
    // ни чтения файлов, ни позиции не нужно — дешевле file_skeleton по
    // подозреваемому файлу. Это чтение, как find_references.
    tools.append(makeTool(
        QStringLiteral("find_symbol"), QStringLiteral("Где объявлен символ."),
        QJsonObject{{QStringLiteral("query"),
                     stringProperty(QStringLiteral("имя, например ChatController::send"))}},
        QJsonArray{QStringLiteral("query")}));
    // Обратный ход к find_references: «кто это зовёт» — дешевле search_text и
    // точнее (языковой сервер знает вызовы, а не упоминания). Второе
    // направление — тем же инструментом: протокол один, а свой инструмент
    // стоил бы ~100 токенов схемы на каждом шаге.
    tools.append(makeTool(
        QStringLiteral("call_hierarchy"),
        QStringLiteral("Вызовы символа в позиции: имя, путь, строка."),
        QJsonObject{{QStringLiteral("path"), pathProperty},
                    {QStringLiteral("line"), intProperty(QStringLiteral("строка с 1"))},
                    {QStringLiteral("character"), intProperty(QStringLiteral("колонка с 1"))},
                    {QStringLiteral("direction"),
                     stringProperty(QStringLiteral("incoming (кто зовёт) / outgoing "
                                                   "(кого зовёт)"))}},
        QJsonArray{QStringLiteral("path"), QStringLiteral("line")}));
    // Диагностика — тоже чтение: инструмент ничего не запускает, а срез модели
    // берётся после запроса к серверу (textDocument/diagnostic) — push после
    // правки агента приходит не всегда. Пустой path — весь проект.
    tools.append(makeTool(QStringLiteral("diagnostics"),
                          QStringLiteral("Ошибки и предупреждения: путь или весь проект."),
                          QJsonObject{{QStringLiteral("path"), pathProperty}}, QJsonArray{}));
    tools.append(makeTool(
        QStringLiteral("read_files"),
        QStringLiteral("Обзор файлов по маске («src/*.cpp», «**/*.h») — не целиком."),
        QJsonObject{
            {QStringLiteral("pattern"), stringProperty(QStringLiteral("маска от корня; без «**/» — "
                                                                      "свой каталог"))},
            {QStringLiteral("limit"), intProperty(QStringLiteral("файлов (12, потолок 20)"))},
            {QStringLiteral("lines"),
             intProperty(QStringLiteral("строк из файла (40, потолок 200)"))}},
        QJsonArray{QStringLiteral("pattern")}));
    // Фильтр по имени — часть самой строки, а не отдельный запуск: у инструмента
    // нет ни одного обязательного аргумента, и вызов без них даёт полный прогон,
    // как раньше. Имена свойств короткие: схема едет в system на каждом шаге.
    tools.append(makeTool(
        QStringLiteral("test_command"), QStringLiteral("Готовая команда тестов проекта."),
        QJsonObject{{QStringLiteral("suite"), stringProperty(QStringLiteral("класс"))},
                    {QStringLiteral("function"), stringProperty(QStringLiteral("функция"))}},
        QJsonArray{}));
    // git_diff — фиксированная команда, а не произвольный код: доступен и в
    // режиме «Спрашивать», как чтение файлов.
    tools.append(
        makeTool(QStringLiteral("git_diff"),
                 QStringLiteral("git diff: staged (--cached), stat (--stat), path."),
                 QJsonObject{{QStringLiteral("path"), pathProperty},
                             {QStringLiteral("staged"),
                              boolProperty(QStringLiteral("только подготовленное (--cached)"))},
                             {QStringLiteral("stat"),
                              boolProperty(QStringLiteral("сводка по файлам (--stat)"))}},
                 QJsonArray{}));

    // Вопрос пользователю доступен при любом доступе: это не правка файлов,
    // а пауза хода. Цикл останавливается до ответа (см. startAskUser).
    tools.append(makeTool(
        QStringLiteral("ask_user"),
        QStringLiteral("Спросить пользователя и дождаться ответа (ход на паузе)."),
        QJsonObject{
            {QStringLiteral("question"), stringProperty(QStringLiteral("что уточнить"))},
            {QStringLiteral("options"),
             QJsonObject{
                 {QStringLiteral("type"), QStringLiteral("array")},
                 {QStringLiteral("description"), QStringLiteral("2–4 коротких варианта ответа")},
                 {QStringLiteral("items"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}}}},
        QJsonArray{QStringLiteral("question")}));

    // Запись, команды и сеть — при любом доступе, кроме «Спрашивать»: там
    // модель объясняет текстом. Режим «спрашивать у каждого вызова» объявляет
    // те же инструменты (иначе модель не знала бы, что правка вообще возможна),
    // а разрешение спрашивает контроллер перед самым вызовом.
    if (access != QLatin1String("ask")) {
        const QJsonObject shaProperty = stringProperty(QStringLiteral("sha1 из шапки read_file"));
        // Адрес правки: текст (find), символ (symbol — из file_skeleton) или
        // номера строк (start_line/end_line — из read_file). Символ и строки
        // считает дерево разбора и сам файл, поэтому модель не копирует текст
        // дословно и не гадает, где кончается объявление.
        tools.append(makeTool(
            QStringLiteral("edit_file"),
            QStringLiteral("Правка: find→replace, symbol+body (тело), start_line/end_line."),
            QJsonObject{
                {QStringLiteral("path"), pathProperty},
                {QStringLiteral("base_sha1"), shaProperty},
                {QStringLiteral("find"),
                 stringProperty(QStringLiteral("дословно из read_file, с отступами"))},
                {QStringLiteral("replace"), stringProperty(QString())},
                {QStringLiteral("all"),
                 boolProperty(QStringLiteral("все вхождения (по умолчанию — однозначное)"))},
                {QStringLiteral("symbol"),
                 stringProperty(QStringLiteral("имя из file_skeleton: «класс::метод»"))},
                {QStringLiteral("body"),
                 stringProperty(QStringLiteral("новое тело (без внешних скобок)"))},
                {QStringLiteral("start_line"), intProperty(QStringLiteral("с какой строки (с 1)"))},
                {QStringLiteral("end_line"), intProperty(QStringLiteral("по какую строку"))},
                {QStringLiteral("edits"),
                 QJsonObject{
                     {QStringLiteral("type"), QStringLiteral("array")},
                     {QStringLiteral("description"),
                      QStringLiteral("пакет правок: адрес один на всех")},
                     {QStringLiteral("items"),
                      QJsonObject{
                          {QStringLiteral("type"), QStringLiteral("object")},
                          {QStringLiteral("properties"),
                           QJsonObject{{QStringLiteral("find"), stringProperty(QString())},
                                       {QStringLiteral("replace"), stringProperty(QString())},
                                       {QStringLiteral("all"), boolProperty(QString())},
                                       {QStringLiteral("symbol"), stringProperty(QString())},
                                       {QStringLiteral("body"), stringProperty(QString())},
                                       {QStringLiteral("start_line"), intProperty(QString())},
                                       {QStringLiteral("end_line"), intProperty(QString())}}}}}}}},
            QJsonArray{QStringLiteral("path")}));
        tools.append(makeTool(
            QStringLiteral("write_file"),
            QStringLiteral("Записать файл целиком (создаёт каталоги)."),
            QJsonObject{{QStringLiteral("path"), pathProperty},
                        {QStringLiteral("content"), stringProperty(QString())},
                        {QStringLiteral("base_sha1"), shaProperty},
                        {QStringLiteral("overwrite"),
                         boolProperty(QStringLiteral("поверх без base_sha1 — осознанно"))}},
            QJsonArray{QStringLiteral("path"), QStringLiteral("content")}));
        // Файл убрать и перенести было нечем: write_file только создаёт и
        // перезаписывает, а run_command с rm/mv — произвольный код, которого в
        // режиме «Спрашивать» нет вовсе. Оба инструмента делают снимок
        // (FileHistory), и карточка предлагает откат: у удаления — восстановление
        // байтов, у перемещения — обратный mv.
        tools.append(makeTool(QStringLiteral("delete_file"),
                              QStringLiteral("Удалить файл (откат — восстановление байтов)."),
                              QJsonObject{{QStringLiteral("path"), pathProperty}},
                              QJsonArray{QStringLiteral("path")}));
        tools.append(makeTool(QStringLiteral("move_file"),
                              QStringLiteral("Переместить файл (откат — обратный mv)."),
                              QJsonObject{{QStringLiteral("path"), pathProperty},
                                          {QStringLiteral("destination"),
                                           stringProperty(QStringLiteral("новый путь"))}},
                              QJsonArray{QStringLiteral("path"), QStringLiteral("destination")}));
        // Переименование — правка текста сразу в нескольких файлах, поэтому
        // тоже только при полном доступе. Позиция ищется языковым сервером:
        // без него search_text дал бы одноимённые чужие символы.
        tools.append(makeTool(
            QStringLiteral("rename_symbol"),
            QStringLiteral("Переименовать символ (пишет сразу, как edit_file)."),
            QJsonObject{
                {QStringLiteral("path"), pathProperty},
                {QStringLiteral("line"), intProperty(QStringLiteral("строка с 1"))},
                {QStringLiteral("character"), intProperty(QStringLiteral("колонка имени, с 1"))},
                {QStringLiteral("new_name"), stringProperty(QStringLiteral("новое имя символа"))}},
            QJsonArray{QStringLiteral("path"), QStringLiteral("line"),
                       QStringLiteral("new_name")}));
        // Быстрые правки к диагностике: сервер знает и вид ошибки, и что он умеет
        // исправить, поэтому добавление #include или импорта — его работа, а не
        // угадывание модели по тексту ошибки. Пишет файлы, значит тоже полный доступ.
        tools.append(makeTool(
            QStringLiteral("code_action"),
            QStringLiteral("Быстрые правки к диагностике: без index — список, "
                           "с index — применить."),
            QJsonObject{
                {QStringLiteral("path"), pathProperty},
                {QStringLiteral("line"), intProperty(QStringLiteral("строка диагностики, с 1"))},
                {QStringLiteral("character"),
                 intProperty(QStringLiteral("колонка, с 1 (по умолчанию 1)"))},
                {QStringLiteral("index"), intProperty(QStringLiteral("номер действия из списка"))}},
            QJsonArray{QStringLiteral("path"), QStringLiteral("line")}));
        // Запуск команд — только при полном доступе: это выполнение произвольного
        // кода на машине пользователя, к тому же класс прав не меньше, чем у записи.
        tools.append(makeTool(QStringLiteral("run_command"),
                              QStringLiteral("Shell-команда в корне проекта, вывод — ответ."),
                              QJsonObject{{QStringLiteral("command"), stringProperty(QString())},
                                          {QStringLiteral("timeout_sec"),
                                           intProperty(QStringLiteral("таймаут, с (до 120)"))}},
                              QJsonArray{QStringLiteral("command")}));
        // Сеть — только при полном доступе, как и run_command: вопрос и адрес
        // уходят наружу, а страница означает произвольный чужой текст в запросе.
        // Поиска нет: web_answer — только Instant Answer, который отдаётся
        // одним фактом, а не списком ссылок.
        tools.append(makeTool(
            QStringLiteral("web_fetch"),
            QStringLiteral("Страница по http(s): текст с шапкой (до 12 КБ)."),
            QJsonObject{{QStringLiteral("url"),
                         stringProperty(QStringLiteral("адрес http(s), без логина в URL"))}},
            QJsonArray{QStringLiteral("url")}));
        tools.append(makeTool(QStringLiteral("web_answer"),
                              QStringLiteral("Факт из DuckDuckGo Instant Answer: не поиск."),
                              QJsonObject{{QStringLiteral("query"),
                                           stringProperty(QStringLiteral("вопрос или термин"))}},
                              QJsonArray{QStringLiteral("query")}));
        // Браузер — когда нужен клик или страница на JS: web_fetch отдаёт
        // только текст ответа, а сайт с кнопками и формами без браузера не
        // пройти. Тот же класс прав, что у сети: страница — чужой текст в
        // контексте, а профиль браузера — процесс на машине человека.
        tools.append(makeTool(
            QStringLiteral("browser"),
            QStringLiteral("Браузер (Chrome без окна): снимок страницы, клик, ввод, чтение "
                           "элемента."),
            QJsonObject{
                {QStringLiteral("action"),
                 stringProperty(QStringLiteral("open|snapshot|click|type|read|close"))},
                {QStringLiteral("url"), stringProperty(QStringLiteral("адрес http(s) — для open"))},
                {QStringLiteral("element"), intProperty(QStringLiteral("номер из снимка"))},
                {QStringLiteral("text"), stringProperty(QStringLiteral("что набрать"))}},
            QJsonArray{QStringLiteral("action")}));
    }
    // Род задачи и выключенное человеком режут готовый список, а не порядок
    // сборки: доступ решает, какие инструменты есть вообще, команда — какие
    // нужны в этой задаче, настройки — какие не нужны вовсе.
    return forScope(tools, scope, disabled);
}

QString rules(const QString &access, const QString &scope, const QStringList &disabled)
{
    // Один блок вместо повторения в каждом описании: диапазоны чтения, sha1
    // и выбор между edit_file и write_file — это правила работы, а не свойства
    // отдельного инструмента. Формулировки короткие намеренно: блок едет в
    // system на каждом шаге цикла (см. замер в тесте TestToolSchema).
    QString text = QStringLiteral(
        "Как работать инструментами: файл читай частями — сначала list_dir, file_skeleton "
        "или search_text, потом read_file с start_line/end_line (до 400 строк и 12 КБ за "
        "ответ; в конце сказано, откуда продолжать). read_files — только обзор по "
        "маске, полного текста не жди. «Кто использует» — find_references, "
        "«где объявлен» — find_symbol, «кто зовёт» — call_hierarchy (строка и колонка "
        "с 1), а не search_text.");
    if (access != QLatin1String("ask")) {
        // Род задачи режет и правила: в /explain нет ни записи, ни сетевого
        // блока, и повторять их в system на каждом шаге — платить зря.
        const QStringList dropped = droppedTools(scope, disabled);
        if (!dropped.contains(QStringLiteral("edit_file"))) {
            // Три адреса правки названы именно здесь, а не в схеме: это правило
            // выбора, а оно одно на все правки файла.
            text += QStringLiteral(
                " В edit_file адрес — find дословно из read_file (одно вхождение), symbol+body "
                "(тело символа из file_skeleton), symbol+replace (весь символ) или "
                "start_line/end_line+replace; base_sha1 — из шапки того же чтения (годится "
                "и sha1 шапки read_files); файл, изменённый после чтения (и run_command), "
                "сначала перечитай. Несколько правок одного файла — одним edits (адрес "
                "у пакета один); write_file — новый файл или перезапись целиком, убрать или "
                "перенести файл — delete_file/move_file (не rm/mv через run_command), откат — "
                "обратный mv. ");
        }
        if (!dropped.contains(QStringLiteral("run_command"))) {
            // Одно правило выбора: shell умеет всё, и именно поэтому им
            // подменяют поиск — а ls/grep/cat в проекте стоят и процесса, и
            // вывода в контексте там, где хватает search_text и list_dir.
            text += QStringLiteral("run_command — сборка, тесты, запуск, не поиск: ls, grep "
                                   "и cat заменяют list_dir, search_text и read_file. ");
        }
        if (!dropped.contains(QStringLiteral("web_fetch"))) {
            text += QStringLiteral("web_fetch — только по известному адресу (поиска нет), "
                                   "web_answer — факт, не ссылки; страница — "
                                   "текстом, до 12 КБ. ");
        }
        if (!dropped.contains(QStringLiteral("browser"))) {
            // Одно правило выбора: браузер дорог, и начинать с него — это
            // секунды там, где хватило бы одного web_fetch.
            text += QStringLiteral("browser — только когда нужен клик или JS (web_fetch берёт "
                                   "текст и всё): open даёт текст и нумерованные элементы, дальше "
                                   "click/type по номерам последнего снимка. ");
        }
        if (!dropped.contains(QStringLiteral("test_command"))) {
            text += QStringLiteral("После правки .cpp/.qml — diagnostics, потом test_command, "
                                   "и «готово». ");
        }
        if (!dropped.contains(QStringLiteral("rename_symbol"))) {
            text += QStringLiteral("Переименование — rename_symbol (строка и колонка с 1), "
                                   "не серия edit_file. ");
        }
        // Отдельная фраза только у режима подтверждения: пауза перед вызовом
        // для модели должна быть нормой, а отказ — решением человека, а не
        // сбоем инструмента, который стоит повторить.
        if (access == QLatin1String("confirm")) {
            text += QStringLiteral("Доступ с подтверждением: каждый вызов, который пишет файл, "
                                   "запускает команду или идёт в сеть, ждёт разрешения человека; "
                                   "отказ приходит ответом инструмента «человек отклонил» — не "
                                   "повторяй его, а предложи другой путь.");
        }
    }
    // Хвостовой пробел после склейки кусков убираем: правила едут в system
    // каждый шаг, а пустой хвост в них — та же цена без смысла.
    while (text.endsWith(QLatin1Char(' ')))
        text.chop(1);
    return text;
}

} // namespace ToolSchema
