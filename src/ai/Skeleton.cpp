#include "ai/Skeleton.h"

#include <QByteArray>
#include <QtGlobal>

#include <cstring>
#include <string_view>

#if defined(CHUI_HAVE_TREE_SITTER)
#include <tree_sitter/api.h>

extern "C" {
const TSLanguage *tree_sitter_c(void);
const TSLanguage *tree_sitter_cpp(void);
const TSLanguage *tree_sitter_javascript(void);
const TSLanguage *tree_sitter_python(void);
const TSLanguage *tree_sitter_qmljs(void);
const TSLanguage *tree_sitter_typescript(void);
const TSLanguage *tree_sitter_tsx(void);
}
#endif

namespace Skeleton {
namespace {

enum class Lang { None, Cpp, C, Qml, Js, Ts, Tsx, Py };

Lang langForExt(const QString &ext)
{
    // .h в проекте на C++ (Qt/QML) — разбираем грамматикой C++: она понимает
    // и заголовки, и объявления C.
    if (ext == QLatin1String("cpp") || ext == QLatin1String("cc")
        || ext == QLatin1String("cxx") || ext == QLatin1String("h")
        || ext == QLatin1String("hpp") || ext == QLatin1String("hxx")
        || ext == QLatin1String("hh") || ext == QLatin1String("mm"))
        return Lang::Cpp;
    if (ext == QLatin1String("c"))
        return Lang::C;
    if (ext == QLatin1String("qml"))
        return Lang::Qml;
    if (ext == QLatin1String("js") || ext == QLatin1String("mjs")
        || ext == QLatin1String("cjs") || ext == QLatin1String("jsx"))
        return Lang::Js;
    // TypeScript и TSX — разные грамматики: TSX понимает JSX-разметку.
    if (ext == QLatin1String("ts") || ext == QLatin1String("mts")
        || ext == QLatin1String("cts"))
        return Lang::Ts;
    if (ext == QLatin1String("tsx"))
        return Lang::Tsx;
    if (ext == QLatin1String("py"))
        return Lang::Py;
    return Lang::None;
}

#if defined(CHUI_HAVE_TREE_SITTER)
// JS-подобные языки: у них нет деклараторов и одинаковые имена узлов объявлений
// (function_declaration, lexical_declaration, export_statement). Только для AST:
// без tree-sitter по этой ветке не ходят, и функция стояла бы мёртвой (а
// CHUI_STRICT_WARNINGS за мёртвую функцию ругается).
bool jsLike(Lang lang)
{
    return lang == Lang::Js || lang == Lang::Ts || lang == Lang::Tsx;
}

const TSLanguage *languageFor(Lang lang)
{
    switch (lang) {
    case Lang::Cpp:
        return tree_sitter_cpp();
    case Lang::C:
        return tree_sitter_c();
    case Lang::Qml:
        return tree_sitter_qmljs();
    case Lang::Js:
        return tree_sitter_javascript();
    case Lang::Ts:
        return tree_sitter_typescript();
    case Lang::Tsx:
        return tree_sitter_tsx();
    case Lang::Py:
        return tree_sitter_python();
    case Lang::None:
        break;
    }
    return nullptr;
}

using SV = std::string_view;

bool is(SV type, const char *name)
{
    return type == name;
}

// Что делать с узлом при обходе дерева.
enum class Act {
    Skip,        // не показывать и не заглядывать внутрь (тела, импорты, биндинги)
    Descend,     // не показывать, но заглянуть внутрь
    Show,        // показать объявление целиком (тело обрежется по «{»/«;»)
    ShowHead,    // показать всё до тела и дописать «{»
    ShowDescend, // показать и заглянуть внутрь (класс, namespace, объект QML)
    Wrap,        // обёртка (export, декоратор): показать префикс и заглянуть внутрь
};

struct Rule
{
    Act act = Act::Descend;
    const char *body = nullptr;
};

// Правила по типу узла грамматики. parentType нужен там, где один и тот же
// узел значит разное: declaration в теле функции — локальная переменная,
// а на верхнем уровне — глобальная или прототип.
Rule ruleFor(Lang lang, SV type, SV parent)
{
    switch (lang) {
    case Lang::Cpp:
    case Lang::C:
        if (is(type, "namespace_definition"))
            return {Act::ShowDescend, "body"};
        if (is(type, "class_specifier") || is(type, "struct_specifier")
            || is(type, "union_specifier") || is(type, "enum_specifier"))
            return {Act::ShowDescend, "body"};
        if (is(type, "function_definition"))
            return {Act::ShowHead, "body"};
        if (is(type, "field_declaration"))
            // Поле класса или члена struct; инициализатор с лямбдой обрежется
            // по «{», тело лямбды в скелет не попадёт.
            return is(parent, "field_declaration_list") ? Rule{Act::Show, nullptr}
                                                        : Rule{Act::Descend, nullptr};
        if (is(type, "declaration")) {
            // Объявление внутри template_declaration — обычное объявление:
            // иначе шаблонная функция в теле класса пропадала бы целиком.
            const bool topLevel = is(parent, "translation_unit") || is(parent, "declaration_list")
                                  || is(parent, "linkage_specification")
                                  || is(parent, "template_declaration");
            return topLevel ? Rule{Act::Show, nullptr} : Rule{Act::Skip, nullptr};
        }
        if (is(type, "type_definition") || is(type, "alias_declaration")
            || is(type, "using_declaration"))
            return {Act::Show, nullptr};
        // Параметры шаблона и requires-условие — префикс к строке объявления
        // (склейка в visit): без них «struct Outer {» не отличить от обычного.
        if (is(type, "template_declaration"))
            return {Act::Wrap, nullptr};
        if (is(type, "linkage_specification"))
            return {Act::Descend, nullptr};
        // Макрос-объявление без точки с запятой: Q_OBJECT, QML_ELEMENT,
        // Q_PROPERTY(...). Грамматика видит выражение, читатель — объявление;
        // без этой строки скелет Qt-класса теряет свойства и сигналы.
        if (is(type, "expression_statement"))
            return {Act::Show, nullptr};
        if (is(type, "preproc_include") || is(type, "preproc_def")
            || is(type, "preproc_function_def"))
            return {Act::Skip, nullptr};
        break;

    case Lang::Qml:
        if (is(type, "ui_object_definition"))
            return {Act::ShowDescend, "initializer"};
        if (is(type, "ui_property") || is(type, "ui_signal") || is(type, "ui_pragma"))
            return {Act::Show, nullptr};
        if (is(type, "enum_declaration"))
            return {Act::ShowDescend, "body"};
        if (is(type, "function_declaration"))
            return {Act::ShowHead, "body"};
        if (is(type, "ui_import") || is(type, "ui_binding"))
            return {Act::Skip, nullptr};
        break;

    case Lang::Js:
    case Lang::Ts:
    case Lang::Tsx:
        // Общие узлы JS и TS: объявления функций и методов.
        if (is(type, "function_declaration") || is(type, "generator_function_declaration")
            || is(type, "method_definition"))
            return {Act::ShowHead, "body"};
        if (is(type, "class_declaration") || is(type, "abstract_class_declaration"))
            return {Act::ShowDescend, "body"};
        if (is(type, "export_statement"))
            return {Act::Wrap, nullptr};
        // Только TypeScript: типы, интерфейсы, перечисления, пространства имён.
        // У этих узлов нет общих имён с JS, так что проверки безопасны для обоих.
        if (is(type, "interface_declaration") || is(type, "enum_declaration")
            || is(type, "internal_module") || is(type, "module"))
            return {Act::ShowDescend, "body"};
        if (is(type, "type_alias_declaration") || is(type, "function_signature")
            || is(type, "method_signature") || is(type, "property_signature")
            || is(type, "public_field_definition"))
            return {Act::Show, nullptr};
        // declare-объявления (declare module, declare function) — внутрь.
        if (is(type, "ambient_declaration"))
            return {Act::Descend, nullptr};
        // Объявление переменной показывается, только если значение — функция
        // (проверяется в visit): иначе скелет забьётся константами.
        if (is(type, "lexical_declaration") || is(type, "variable_declaration"))
            return {Act::Show, nullptr};
        if (is(type, "import_statement") || is(type, "arrow_function")
            || is(type, "function_expression"))
            return {Act::Skip, nullptr};
        break;

    case Lang::Py:
        if (is(type, "function_definition"))
            return {Act::ShowHead, "body"};
        if (is(type, "class_definition"))
            return {Act::ShowDescend, "body"};
        if (is(type, "decorated_definition"))
            return {Act::Wrap, nullptr};
        if (is(type, "import_statement") || is(type, "import_from_statement"))
            return {Act::Skip, nullptr};
        break;

    case Lang::None:
        break;
    }
    return {};
}

// Текст из байтового диапазона в одну строку: многострочная сигнатура
// склеивается, отступы и переносы схлопываются.
QString flatten(const QByteArray &bytes, uint32_t start, uint32_t end)
{
    if (end <= start)
        return QString();
    QString text = QString::fromUtf8(bytes.constData() + start, int(end - start));
    text.replace(QLatin1Char('\r'), QLatin1Char(' '));
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    text.replace(QLatin1Char('\t'), QLatin1Char(' '));
    text = text.simplified();
    // Склейка переносов оставляет пробелы у скобок: «f( a, b )» после
    // многострочного списка параметров читается хуже, чем «f(a, b)».
    text.replace(QLatin1String("( "), QLatin1String("("));
    text.replace(QLatin1String(" )"), QLatin1String(")"));
    text.replace(QLatin1String(" ,"), QLatin1String(","));
    text.replace(QLatin1String("[ "), QLatin1String("["));
    text.replace(QLatin1String(" ]"), QLatin1String("]"));
    text.replace(QLatin1String("{ "), QLatin1String("{"));
    return text;
}

// Позиция символа вне строкового литерала: иначе «{» в строке значения
// обрезал бы сигнатуру посреди литерала.
int indexOutsideQuotes(const QString &text, QChar needle)
{
    QChar quote;
    for (int i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (!quote.isNull()) {
            if (c == QLatin1Char('\\')) {
                ++i;
                continue;
            }
            if (c == quote)
                quote = QChar();
            continue;
        }
        if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            quote = c;
            continue;
        }
        if (c == needle)
            return i;
    }
    return -1;
}

bool macroIdentStart(char c)
{
    return c >= 'A' && c <= 'Z';
}

bool macroIdentChar(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

bool horizontalSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

// Макрос-объявление без точки с запятой (Q_OBJECT, QML_ELEMENT,
// Q_DECLARE_METATYPE(QVector<int>), Q_PROPERTY(...)) ломает разбор: ERROR-узел
// тянется до первого уцелевшего объявления, и класс, в котором стоит макрос,
// пропадает из скелета целиком. Возвращаем грамматике точку с запятой —
// переводы строк не добавляются, поэтому номера строк остаются исходными.
// Трогаем только строки, начинающиеся с МАКРОСА_В_ВЕРХНЕМ_РЕГИСТРЕ: обычный
// код (и настоящая синтаксическая ошибка) остаётся как есть.
// insertedAt (если не nullptr) — куда ремонт вставил «;»: по этим смещениям
// symbols() переводит свои байтовые границы назад к исходному тексту.
QByteArray repairMacroStatements(const QByteArray &bytes, QVector<int> *insertedAt = nullptr)
{
    QByteArray out;
    out.reserve(bytes.size() + bytes.size() / 32 + 16);
    const int size = bytes.size();
    for (int i = 0; i < size;) {
        if (!macroIdentStart(bytes.at(i))) {
            out.append(bytes.at(i++));
            continue;
        }
        int ident = i;
        while (ident < size && macroIdentChar(bytes.at(ident)))
            ++ident;
        if (ident - i < 2) { // однобуквенные имена (T, U) — не макросы
            out.append(bytes.mid(i, ident - i));
            i = ident;
            continue;
        }
        int end = ident;
        while (end < size && horizontalSpace(bytes.at(end)))
            ++end;
        if (end < size && bytes.at(end) == '(') {
            // Аргументы: скобки внутри литералов не считаются.
            int depth = 0;
            char quote = 0;
            bool closed = false;
            for (int q = end; q < size; ++q) {
                const char c = bytes.at(q);
                if (quote != 0) {
                    if (c == '\\') {
                        ++q;
                        continue;
                    }
                    if (c == quote)
                        quote = 0;
                    continue;
                }
                if (c == '"' || c == '\'') {
                    quote = c;
                    continue;
                }
                if (c == '(') {
                    ++depth;
                } else if (c == ')' && --depth == 0) {
                    end = q + 1;
                    closed = true;
                    break;
                }
            }
            if (!closed) {
                out.append(bytes.mid(i, ident - i));
                i = ident;
                continue;
            }
        } else if (end < size && bytes.at(end) != '\n') {
            // «FOO bar = 1;» — макрос с параметром, а не сам по себе.
            out.append(bytes.mid(i, ident - i));
            i = ident;
            continue;
        }
        int tail = end;
        while (tail < size && horizontalSpace(bytes.at(tail)))
            ++tail;
        const bool terminated = tail < size && (bytes.at(tail) == ';' || bytes.at(tail) == '{' ||
                                                bytes.at(tail) == ':');
        out.append(bytes.mid(i, end - i));
        if (!terminated) {
            if (insertedAt != nullptr)
                insertedAt->append(out.size());
            out.append(';');
        }
        i = end;
    }
    return out;
}

struct Builder
{
    const QByteArray *bytes = nullptr;
    Lang lang = Lang::None;
    int limit = 150;
    int lineLimit = 160;
    QStringList lines;
    bool truncated = false;
    // Символы собираются тем же обходом, что строки скелета: адрес правки и
    // карта файла не могут разойтись. symbolLimit == 0 — не собирать.
    QVector<Symbol> symbols;
    int symbolLimit = 0;
    // Строки скелета нужны не всегда: symbols() собирает только имена и
    // границы, а склейка сигнатур для них — лишняя работа.
    bool collectLines = true;
};

// Символ для адресации правки: имя с контейнерами и точные границы узла.
// Вызывается там же, где строка скелета, — из правила, решившего показать узел.
void addSymbol(Builder &b, TSNode node, const Rule &rule, const QString &shownName,
               const QString &container)
{
    if (b.symbolLimit <= 0 || b.symbols.size() >= b.symbolLimit || shownName.isEmpty())
        return;
    Symbol symbol;
    symbol.name = container.isEmpty() ? shownName : container + QStringLiteral("::") + shownName;
    symbol.startByte = int(ts_node_start_byte(node));
    symbol.endByte = int(ts_node_end_byte(node));
    symbol.startLine = int(ts_node_start_point(node).row);
    symbol.endLine = int(ts_node_end_point(node).row);
    if (rule.body != nullptr) {
        const TSNode body =
            ts_node_child_by_field_name(node, rule.body, uint32_t(std::strlen(rule.body)));
        if (!ts_node_is_null(body)) {
            symbol.bodyStartByte = int(ts_node_start_byte(body));
            symbol.bodyEndByte = int(ts_node_end_byte(body));
        }
    }
    b.symbols.append(symbol);
}

void addLine(Builder &b, TSNode node, const QString &prefix, const QString &text)
{
    if (!b.collectLines)
        return;
    // Голый «;» — хвост класса или пустой оператор, а не объявление.
    if (text.isEmpty() || text == QLatin1String(";"))
        return;
    if (b.lines.size() >= b.limit) {
        b.truncated = true;
        return;
    }
    QString line = prefix + text;
    if (b.lineLimit > 0 && line.size() > b.lineLimit)
        line = line.left(b.lineLimit);
    b.lines.append(QStringLiteral("%1|%2").arg(int(ts_node_start_point(node).row) + 1).arg(line));
}

// Конец макрос-объявления «МАКРО(...)» с балансом скобок и, если есть, «;»
// после него. 0 — узел на макрос не похож.
uint32_t macroStatementEnd(const QByteArray &bytes, uint32_t start, uint32_t end)
{
    uint32_t p = start;
    while (p < end && horizontalSpace(bytes.at(int(p))))
        ++p;
    if (p >= end || !macroIdentStart(bytes.at(int(p))))
        return 0;
    const uint32_t ident = p;
    while (p < end && macroIdentChar(bytes.at(int(p))))
        ++p;
    if (p - ident < 2)
        return 0;
    while (p < end && horizontalSpace(bytes.at(int(p))))
        ++p;
    if (p >= end || bytes.at(int(p)) != '(')
        return 0;
    int depth = 0;
    char quote = 0;
    for (; p < end; ++p) {
        const char c = bytes.at(int(p));
        if (quote != 0) {
            if (c == '\\') {
                ++p;
                continue;
            }
            if (c == quote)
                quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') {
            quote = c;
            continue;
        }
        if (c == '(')
            ++depth;
        else if (c == ')' && --depth == 0) {
            ++p;
            break;
        }
    }
    if (depth != 0)
        return 0;
    while (p < end && horizontalSpace(bytes.at(int(p))))
        ++p;
    if (p < end && bytes.at(int(p)) == ';')
        ++p;
    return p;
}

// Сколько байтов текста разбор не понял: по этому весу сравниваются два
// разбора одного файла (исходный и с расставленными «;»).
uint32_t errorWeight(TSNode node)
{
    if (ts_node_is_error(node))
        return ts_node_end_byte(node) - ts_node_start_byte(node);
    uint32_t sum = ts_node_is_missing(node) ? 1 : 0;
    const uint32_t count = ts_node_child_count(node);
    for (uint32_t i = 0; i < count; ++i)
        sum += errorWeight(ts_node_child(node, i));
    return sum;
}

// Разобранный текст: дерево и байты, к которым оно относится. После ремонта
// макросов источник отличается от исходного текста на вставленные «;», и
// смещения разбора приходится возвращать назад — иначе правка по ним попала бы
// не туда.
struct Parse
{
    TSTree *tree = nullptr;
    QByteArray source;     // то, что разбиралось
    QVector<int> repairAt; // смещения в source, куда ремонт вставил «;»

    // Смещение разбора → смещение исходного текста.
    int original(int byte) const
    {
        int shift = 0;
        for (int at : repairAt) {
            if (at < byte)
                ++shift;
        }
        return byte - shift;
    }
};

// Разбор без ремонта — если он чистый; иначе — вариант с приписанными «;», но
// только если тот понял больше текста. Парсер свой на вызов: FileTools
// считается вне UI-потока, а TSParser не потокобезопасен.
Parse parseText(Lang lang, const QByteArray &bytes)
{
    Parse parse;
    // По умолчанию разбирается исходный текст: пустой source обходил бы
    // проверки границ и читал бы за концом буфера.
    parse.source = bytes;
    const TSLanguage *language = languageFor(lang);
    if (language == nullptr)
        return parse;
    TSParser *parser = ts_parser_new();
    if (parser == nullptr)
        return parse;
    if (!ts_parser_set_language(parser, language)) {
        ts_parser_delete(parser);
        return parse;
    }
    TSTree *tree =
        ts_parser_parse_string(parser, nullptr, bytes.constData(), uint32_t(bytes.size()));
    if (tree == nullptr) {
        ts_parser_delete(parser);
        return parse;
    }
    if (ts_node_has_error(ts_tree_root_node(tree))) {
        QVector<int> repairAt;
        QByteArray candidate = repairMacroStatements(bytes, &repairAt);
        if (candidate != bytes) {
            TSTree *clean = ts_parser_parse_string(parser, nullptr, candidate.constData(),
                                                   uint32_t(candidate.size()));
            if (clean != nullptr &&
                errorWeight(ts_tree_root_node(clean)) < errorWeight(ts_tree_root_node(tree))) {
                ts_tree_delete(tree);
                tree = clean;
                parse.source = std::move(candidate);
                parse.repairAt = std::move(repairAt);
            } else if (clean != nullptr) {
                ts_tree_delete(clean);
            }
        }
    }
    ts_parser_delete(parser);
    parse.tree = tree;
    return parse;
}

// Имя объявления: у большинства грамматик это поле name, у QML — type_name,
// у C/C++ имя лежит в деклараторе и бывает глубже — через указатель, ссылку,
// массив. Пустое имя — объявление без адреса (безымянный enum, лямбда):
// у такого символа адресовать нечего, и в список он не попадает.
QString declaredName(const QByteArray &bytes, TSNode node)
{
    for (const char *field : {"name", "type_name"}) {
        const TSNode named = ts_node_child_by_field_name(node, field, uint32_t(std::strlen(field)));
        if (!ts_node_is_null(named))
            return flatten(bytes, ts_node_start_byte(named), ts_node_end_byte(named));
    }
    TSNode declarator = ts_node_child_by_field_name(node, "declarator", 10);
    if (ts_node_is_null(declarator)) {
        const TSNode declarators = ts_node_child_by_field_name(node, "declarators", 11);
        if (!ts_node_is_null(declarators) && ts_node_named_child_count(declarators) > 0)
            declarator = ts_node_named_child(declarators, 0);
    }
    for (int depth = 0; depth < 8 && !ts_node_is_null(declarator); ++depth) {
        const SV type = ts_node_type(declarator);
        const bool wrapper = is(type, "function_declarator") || is(type, "pointer_declarator") ||
                             is(type, "reference_declarator") || is(type, "array_declarator") ||
                             is(type, "init_declarator") || is(type, "parenthesized_declarator");
        if (!wrapper)
            return flatten(bytes, ts_node_start_byte(declarator), ts_node_end_byte(declarator));
        declarator = ts_node_child_by_field_name(declarator, "declarator", 10);
    }
    // lexical_declaration / variable_declaration (JS/TS): имя — у
    // variable_declarator, поля declarator у самого объявления нет.
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(node, i);
        if (is(ts_node_type(child), "variable_declarator"))
            return declaredName(bytes, child);
    }
    return QString();
}

// Сигнатура узла: всё до начала поля-тела, затем нормализация и обрезка
// хвоста. hasBody говорит, что тело есть и его скобку нужно дописать.
QString signature(const QByteArray &bytes, TSNode node, const char *bodyField, Lang lang,
                  bool *hasBody)
{
    uint32_t start = ts_node_start_byte(node);
    uint32_t end = ts_node_end_byte(node);
    *hasBody = false;

    if (bodyField != nullptr) {
        const TSNode body =
            ts_node_child_by_field_name(node, bodyField, uint32_t(std::strlen(bodyField)));
        if (!ts_node_is_null(body)) {
            end = ts_node_start_byte(body);
            *hasBody = true;
        }
    }

    // Битый разбор (например, макрос Q_OBJECT в классе): у макрос-объявления
    // берём всё до закрывающей скобки (многострочный Q_PROPERTY иначе рвётся
    // посреди аргументов), у остального — первую строку, иначе она склеится
    // с соседним объявлением.
    if (ts_node_has_error(node) && end > start) {
        const uint32_t macroEnd = macroStatementEnd(bytes, start, end);
        if (macroEnd > 0) {
            end = macroEnd;
        } else {
            const int newline = bytes.indexOf('\n', int(start));
            if (newline >= 0 && uint32_t(newline) < end)
                end = uint32_t(newline);
        }
    }

    QString text = flatten(bytes, start, end);
    if (text.isEmpty())
        return text;

    // Тело найдено полем — границы узла уже точные, и резать по первому «{»
    // нельзя: в списке инициализации конструктора это инициализатор
    // (m_arr{1, 2, 3}), а не тело.
    if (*hasBody) {
        text = text.trimmed();
        if (!text.isEmpty() && lang != Lang::Py && !text.endsWith(QLatin1Char('{')))
            text += QLatin1String(" {");
        return text;
    }

    const int brace = indexOutsideQuotes(text, QLatin1Char('{'));
    const int semi = indexOutsideQuotes(text, QLatin1Char(';'));
    if (brace >= 0) {
        text = text.left(brace).trimmed();
        if (!text.isEmpty())
            text += QLatin1String(" {");
    } else if (semi >= 0) {
        text = text.left(semi + 1).trimmed();
    } else if (jsLike(lang)) {
        // В TS/JS «;» у поля и сигнатуры — отдельный токен, вне узла: без него
        // строка в скелете выглядит обрезанной («new Map<string, number>()»).
        text += QLatin1Char(';');
    }
    return text;
}

bool containsFunctionValue(TSNode node, int depth)
{
    if (depth <= 0)
        return false;
    const uint32_t count = ts_node_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_child(node, i);
        const SV type = ts_node_type(child);
        if (is(type, "arrow_function") || is(type, "function_expression") ||
            is(type, "generator_function"))
            return true;
        if (containsFunctionValue(child, depth - 1))
            return true;
    }
    return false;
}

// container — имена объемлющих объявлений через «::»: по ним правка
// адресуется «ChatController::send», а не одиноким «send».
void visit(Builder &b, TSNode node, const char *parentType, const QString &prefix,
           const QString &container)
{
    QString shownName;
    if (b.collectLines && b.lines.size() >= b.limit) {
        b.truncated = true;
        return;
    }

    // Ключевые слова и пунктуация — листья, но их имена совпадают с именами
    // узлов («module» в TS): без этой проверки объявление выводилось дважды.
    if (!ts_node_is_named(node))
        return;

    const SV type = ts_node_type(node);
    Rule rule = ruleFor(b.lang, type, SV(parentType != nullptr ? parentType : ""));

    // Макрос-объявление, которое грамматика разобрала как локальную переменную
    // (Q_PROPERTY(...), Q_ENUM(State) в теле класса): правило Skip спрятало бы
    // его целиком, а читателю это объявление нужно.
    if (rule.act == Act::Skip &&
        macroStatementEnd(*b.bytes, ts_node_start_byte(node), ts_node_end_byte(node)) > 0)
        rule = Rule{Act::Show, nullptr};

    switch (rule.act) {
    case Act::Skip: return;

    case Act::Wrap: {
        if (is(type, "template_declaration")) {
            // Поле у объявления в грамматике C++ не помечено: объявление — это
            // последний именованный ребёнок, после параметров и requires.
            const uint32_t named = ts_node_named_child_count(node);
            if (named > 0) {
                const TSNode declaration = ts_node_named_child(node, named - 1);
                const QString head =
                    flatten(*b.bytes, ts_node_start_byte(node), ts_node_start_byte(declaration));
                if (!head.isEmpty()) {
                    visit(b, declaration, ts_node_type(node), prefix + head + QLatin1Char(' '),
                          container);
                    return;
                }
            }
        }
        if (is(type, "export_statement")) {
            const TSNode declaration = ts_node_child_by_field_name(node, "declaration", 11);
            if (!ts_node_is_null(declaration)) {
                visit(b, declaration, ts_node_type(node), prefix + QLatin1String("export "),
                      container);
                return;
            }
        } else {
            // Декораторы Python: строка «@app.route(...)», затем само определение.
            const uint32_t named = ts_node_named_child_count(node);
            if (named > 0) {
                const TSNode last = ts_node_named_child(node, named - 1);
                const uint32_t lastStart = ts_node_start_byte(last);
                const uint32_t selfStart = ts_node_start_byte(node);
                if (lastStart > selfStart) {
                    addLine(b, node, prefix, flatten(*b.bytes, selfStart, lastStart));
                    visit(b, last, ts_node_type(node), prefix, container);
                    return;
                }
            }
        }
        break;
    }

    case Act::Descend: break;

    case Act::Show:
    case Act::ShowHead:
    case Act::ShowDescend: {
        if (jsLike(b.lang) &&
            (is(type, "lexical_declaration") || is(type, "variable_declaration")) &&
            !containsFunctionValue(node, 5))
            return;
        bool hasBody = false;
        const QString text = signature(*b.bytes, node, rule.body, b.lang, &hasBody);
        addLine(b, node, prefix, text);
        // Имя нужно и символу, и вложенным объявлениям: у класса оно становится
        // контейнером его методов.
        shownName = declaredName(*b.bytes, node);
        addSymbol(b, node, rule, shownName, container);
        if (rule.act != Act::ShowDescend)
            return;
        break;
    }
    }

    // Вложенные объявления: тела показанных функций уже отрезаны, поэтому
    // внутрь идём только у контейнеров (класс, namespace, объект QML) и у
    // узлов, которые ничего не показывали.
    const QString nested =
        shownName.isEmpty()
            ? container
            : (container.isEmpty() ? shownName : container + QStringLiteral("::") + shownName);
    const uint32_t count = ts_node_child_count(node);
    for (uint32_t i = 0; i < count; ++i)
        visit(b, ts_node_child(node, i), ts_node_type(node), QString(), nested);
}

#endif // CHUI_HAVE_TREE_SITTER

} // namespace

bool supports(const QString &ext)
{
    return langForExt(ext) != Lang::None && compiledIn();
}

bool compiledIn()
{
#if defined(CHUI_HAVE_TREE_SITTER)
    return true;
#else
    return false;
#endif
}

Result signatures(const QString &ext, const QString &text, int maxLines, int lineLimit)
{
    Result result;
    const Lang lang = langForExt(ext);
    if (lang == Lang::None)
        return result;

#if !defined(CHUI_HAVE_TREE_SITTER)
    Q_UNUSED(text);
    Q_UNUSED(maxLines);
    Q_UNUSED(lineLimit);
    return result;
#else
    Parse parse = parseText(lang, text.toUtf8());
    if (parse.tree == nullptr)
        return result;

    Builder builder;
    builder.bytes = &parse.source;
    builder.lang = lang;
    builder.limit = qMax(1, maxLines);
    builder.lineLimit = lineLimit;
    visit(builder, ts_tree_root_node(parse.tree), "", QString(), QString());
    ts_tree_delete(parse.tree);

    result.ok = true;
    result.lines = builder.lines;
    result.truncated = builder.truncated;
    return result;
#endif
}

Symbols symbols(const QString &ext, const QString &text, int maxSymbols)
{
    Symbols result;
    const Lang lang = langForExt(ext);
    if (lang == Lang::None)
        return result;

#if !defined(CHUI_HAVE_TREE_SITTER)
    Q_UNUSED(text);
    Q_UNUSED(maxSymbols);
    return result;
#else
    Parse parse = parseText(lang, text.toUtf8());
    if (parse.tree == nullptr)
        return result;

    Builder builder;
    builder.bytes = &parse.source;
    builder.lang = lang;
    // Обход тот же, что у скелета (показ объявления не зависит от того, что
    // собираем), а строки не нужны: стоп по числу ставит symbolLimit.
    builder.collectLines = false;
    builder.symbolLimit = qMax(1, maxSymbols);
    visit(builder, ts_tree_root_node(parse.tree), "", QString(), QString());
    ts_tree_delete(parse.tree);

    result.ok = true;
    result.items.reserve(builder.symbols.size());
    for (const Symbol &symbol : builder.symbols) {
        Symbol mapped = symbol;
        mapped.startByte = parse.original(symbol.startByte);
        mapped.endByte = parse.original(symbol.endByte);
        if (symbol.bodyStartByte >= 0) {
            mapped.bodyStartByte = parse.original(symbol.bodyStartByte);
            mapped.bodyEndByte = parse.original(symbol.bodyEndByte);
        }
        result.items.append(mapped);
    }
    return result;
#endif
}

} // namespace Skeleton
