// AstTokens — роли слов по дереву разбора tree-sitter, для подсветки.
//
// QSyntaxHighlighter из регексов угадывает роль по форме слова: имя типа в
// объявлении и в выражении красится одинаково, CALL и identifier не отличить,
// а список ключевых слов приходится держать руками. Дерево разбора знает роли
// точно, поэтому слой раскраски берётся из него, а правила-регексы остаются
// запасным вариантом для языков без грамматики (Markdown, TypeScript,
// «Безымянный» документ).
//
// Зависимость необязательная, как у Skeleton: без CHUI_WITH_TREE_SITTER
// compiledIn() и supports() возвращают false, а tokens() — пустой список.
#pragma once

#include <QString>
#include <QVector>

#include <memory>

namespace Ast {

// Цветовые роли. Палитра одна на весь редактор — см. CppHighlighter.
enum class Kind {
    Keyword,      // if, return, const, int (примитивные типы — тоже ключевые)
    Type,         // имена типов: QString, Point, namespace
    Function,     // имена функций: объявление, определение, вызов
    Variable,     // остальные identifier'ы: переменные, параметры
    Property,     // поля и свойства: obj.field, QML property
    Number,
    String,
    Comment,
    Preprocessor, // #include, #define, имя макроса
};

struct Token
{
    int line = 0;      // строка документа с нуля, как в LSP
    int character = 0; // смещение в строке в единицах UTF-16
    int length = 0;
    Kind kind = Kind::Variable;
};

// Язык по расширению без точки: C++, C, QML, JS, Python — ровно те грамматики,
// что скачаны в проект (Skeleton::supports знает тот же список).
bool supports(const QString &ext);

// Собрана ли сборка с tree-sitter (иначе supports() всегда false).
bool compiledIn();

// Токены всего текста, по порядку строк и колонок. Разбор полный, поэтому
// вызывать его нужно после паузы в наборе, а не на каждый символ. Многострочные
// узлы (блочный комментарий, сырая строка) разрезаны по строкам: формат в
// QTextDocument живёт в пределах блока.
//
// Для повторных разборов одного документа есть Session: он держит прошлое
// дерево и текст, к которому оно относится.
QVector<Token> tokens(const QString &ext, const QString &text);

// Состояние разбора одного документа: парсер, прошлое дерево и байты, к
// которым оно относится.
//
// Полный разбор файла в 22 тыс. строк — 378 мс, а дерево от правки
// (ts_tree_edit + разбор) — около 1 мс: tree-sitter пересобирает только
// затронутые поддеревья. Подсветка ходит по дереву целиком (там 44 мс), но
// всё равно это в разы дешевле разбора с нуля, а файл в десятки тысяч строк
// иначе отставал бы от набора.
//
// Один Session — один документ и один поток: TSParser не потокобезопасен.
// Язык берётся из ext на каждом вызове, так что переименование файла в
// другой язык начинает разбор с нуля само.
class Session
{
public:
    Session();
    ~Session();
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

    // Токены текста. Первый вызов (или вызов с другим языком) — полный разбор,
    // следующие — от прошлого дерева.
    QVector<Token> tokens(const QString &ext, const QString &text);

    // Забыть прошлое дерево (например, перед разбором чужого текста).
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace Ast
