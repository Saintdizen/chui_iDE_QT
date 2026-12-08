#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

// Скелет файла по AST tree-sitter: сигнатуры с номерами строк для
// file_skeleton. Эвристика по отступам (FileTools) ошибалась на многострочных
// сигнатурах, лямбдах и инициализаторах полей — разбор даёт точные границы
// узлов, поэтому сигнатура склеивается из нескольких строк, а тело отрезается
// по узлу, а не по первому «{».
//
// Зависимость необязательная: если проект собран без tree-sitter
// (CHUI_WITH_TREE_SITTER=OFF), supports() возвращает false и FileTools берёт
// прежнюю эвристику.
namespace Skeleton {

struct Result
{
    // Язык разобран: lines — полный ответ, даже если он пуст (в файле нет
    // объявлений). false — грамматики нет или парсер не справился, и тогда
    // решает эвристика.
    bool ok = false;
    QStringList lines;      // готовые строки «12|void f(int a, int b) const {»
    bool truncated = false; // сигнатур было больше, чем разрешено
};

// Язык по расширению без точки: C++, C, QML, JS/TSX, Python. Markdown сюда
// не входит — для него грамматики в проекте нет, остаётся эвристика.
bool supports(const QString &ext);

// Собрана ли сборка с tree-sitter (иначе supports() всегда false).
bool compiledIn();

// Сигнатуры в порядке появления, не больше maxLines; строка не длиннее
// lineLimit символов.
Result signatures(const QString &ext, const QString &text, int maxLines, int lineLimit);

// Символ файла: имя и границы узла разбора. Адресация правки деревом, а не
// текстом: дословный find ломается от чужой правки выше, а узел знает свои
// границы сам, и «файл + символ + новое тело» — это то, ради чего в IDE есть
// рефакторинги. Имена и границы берутся тем же обходом, что строки
// file_skeleton: карта файла и адрес правки не расходятся.
struct Symbol
{
    QString name; // «ChatController::send» — контейнеры через «::»
    int startByte = 0; // смещения в байтах UTF-8 того текста, что разбирался
    int endByte = 0;
    // Тело узла: содержимое фигурных скобок (C++, QML, JS) или блок (Python).
    // -1 — тела нет (прототип, поле, перечисление): замена тела невозможна.
    int bodyStartByte = -1;
    int bodyEndByte = -1;
    int startLine = 0; // строки с нуля — как в LSP
    int endLine = 0;
};

struct Symbols
{
    // Разбор удался: грамматика есть и парсер справился. false — языка нет
    // (Markdown) или сборка без tree-sitter, и тогда правка адресуется
    // текстом (find) или номерами строк.
    bool ok = false;
    QVector<Symbol> items;
};

// Символы в порядке появления, не больше maxSymbols. Смещения — в байтах
// UTF-8 переданного текста; битый разбор (макросы Qt) чинится тем же
// приписыванием «;», что у signatures, а смещения при этом переводятся назад
// к исходному тексту: правка по смещению ремонта испортила бы файл.
Symbols symbols(const QString &ext, const QString &text, int maxSymbols);

} // namespace Skeleton
