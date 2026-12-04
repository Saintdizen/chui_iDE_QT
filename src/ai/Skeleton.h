#pragma once

#include <QString>
#include <QStringList>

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

// Язык по расширению без точки: C++, C, QML, JS, Python. Markdown и TS сюда
// не входят — для них грамматики в проект не тянутся, остаётся эвристика.
bool supports(const QString &ext);

// Собрана ли сборка с tree-sitter (иначе supports() всегда false).
bool compiledIn();

// Сигнатуры в порядке появления, не больше maxLines; строка не длиннее
// lineLimit символов.
Result signatures(const QString &ext, const QString &text, int maxLines, int lineLimit);

} // namespace Skeleton
