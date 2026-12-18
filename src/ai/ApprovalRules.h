#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

// Правила подтверждений (TASKS.md, P6 «Доступ и подтверждения»): по ним вызов
// агента в режиме «По одному вызову» проходит без вопроса.
//
// Правило — это инструмент, вид совпадения и значение. Виды четыре с половиной:
//   exact  — цель вызова совпадает целиком («команда ровно такая»);
//   prefix — цель начинается со значения и на этом слове кончается («ctest»
//            покрывает «ctest -R test», но не «ctest2» и не «cmake --build»);
//   regex  — регулярка по всей строке целиком: «^ctest$» — «только без
//            аргументов», как matchCommandLine в доке VS Code;
//   host   — хост адреса у сетевых инструментов (example.com без пути);
//   path   — файл или папка для правки (папка покрывает всё внутри);
//   tool   — любой вызов инструмента (у браузера и web_answer цели у вызова
//            нет: адрес, страница и запрос меняются от шага к шагу).
//
// Цель (target) у каждого инструмента своя: у run_command — командная строка,
// у web_fetch — адрес, у правок — путь, у browser — действие. Это то, что
// человек и так видит в шапке карточки подтверждения.
//
// «В этой сессии» живёт в памяти ChatController, «всегда» — в ai.ini рядом с
// ключом и профилями (отдельный файл завёл бы девятый файл настроек и второе
// правило записи ini): группа [approvals], массив rules.
//
// Чистый юнит: ни сети, ни контроллера, ни QML — проверяется без окна.
namespace ApprovalRules {

struct Rule
{
    QString tool;  // имя из ToolSchema::approvalTools()
    QString kind;  // exact | prefix | regex | host | path | tool
    QString value; // чего ждём; у kind=tool пусто
};

// Виды правил для интерфейса: [{ key, title }] — одни и те же слова в списке
// одобрений и в проверке правила.
QStringList kinds();
// Человеческая подпись вида: «точно», «префикс», «регулярка», «хост»,
// «файл или папка», «любой вызов».
QString kindTitle(const QString &kind);

// Что именно сверяет правило: командная строка, адрес, путь, действие.
// Пустая строка — у вызова нет цели (нет аргумента) — правило не совпадёт
// ни с exact, ни с prefix, ни с regex.
QString target(const QString &tool, const QJsonObject &arguments);

// Хост адреса (пусто — не адрес).
QString hostOf(const QString &url);
// Путь к одному виду: «./src//a.cpp», «src\a.cpp» и «src/../a.cpp» — один
// путь: «..» сворачиваются лексически, чтобы правило «src» не покрывало
// «src/../.env» (P1.11).
QString normalizePath(const QString &path);

// Подпись правила для списка: «run_command · префикс «ctest»».
QString describe(const Rule &rule);

// Пусто — правило годно; иначе причина, которую можно показать человеку.
QString validate(const Rule &rule);
// Тот же вид, но приведённый к каноническому (обрезка, регистр хоста, путь).
Rule canonical(const Rule &rule);

// Правило по самому вызову — то, что добавляет «В этой сессии» и «Всегда»:
// run_command — ровно эта команда, web_fetch — этот хост, правки — этот путь,
// остальные (браузер, web_answer) — «любой вызов» инструмента: у них цель
// меняется от шага к шагу, и правило по одной странице не значило бы ничего.
Rule fromCall(const QString &tool, const QJsonObject &arguments);

// Проходит ли вызов по правилу (одному) и по списку правил. Неизвестный вид
// правила и негодная регулярка — «нет»: правило с опечаткой не разрешает
// ничего молча, а спрашивает как раньше.
//
// root — корень проекта: по нему раскрываются пути правила path (симлинк
// наружу из одобренной папки не выводит); пусто — сверка только лексическая.
// run_command сверяется без метасимволов shell: «ctest» не покрывает
// «ctest; rm -rf» и «ctest $(id)» (P1.10).
bool matches(const Rule &rule, const QString &tool, const QJsonObject &arguments,
             const QString &root = QString());
bool allows(const QVector<Rule> &rules, const QString &tool, const QJsonObject &arguments,
            const QString &root = QString());

// Совпадение двух правил с точностью до канонического вида: по нему дубли в
// списке не плодятся.
bool same(const Rule &left, const Rule &right);

// Файл правил — тот же ai.ini, что у AiSettings (CHUI_AI_INI подменяет путь).
QString filePath();
// Правила «всегда» с диска. Негодные строки (правили руками) пропускаются.
QVector<Rule> loadAlways();
// Записать «всегда» на диск целиком. false — причина в error.
bool saveAlways(const QVector<Rule> &rules, QString *error = nullptr);

} // namespace ApprovalRules
