#include "ast/AstTokens.h"

#include <QByteArray>
#include <QChar>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string_view>

#if defined(CHUI_HAVE_TREE_SITTER)
#include "ast/TsLanguages.h"
#endif

namespace Ast {
namespace {

enum class Lang { None, Cpp, C, Js, Ts, Tsx, Py, Qml };

Lang langForExt(const QString &ext)
{
    // Список расширений тот же, что у Skeleton::signatures: новый язык
    // заводится в двух местах сразу (грамматика + правила обхода).
    // .h в проекте на C++ (Qt/QML) — разбираем грамматикой C++.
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
    // .tsx — отдельная грамматика: в plain TypeScript JSX-узлов нет.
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

// Байтовые смещения tree-sitter → строки и колонки в UTF-16, как их понимает
// QTextDocument. На ASCII-строках (обычный случай) пересчёт нулевой: байт и
// единица UTF-16 совпадают; для остальных колонка считается по префиксу строки.
// Карта «байт → символ» на каждый байт была бы вчетверо больше самого файла.
class Locator
{
public:
    Locator(const QString &text, const QByteArray &bytes) : m_bytes(bytes)
    {
        m_lineStartByte.append(0);
        m_lineStartChar.append(0);
        uint32_t byte = 0;
        int i = 0;
        while (i < text.size()) {
            const QChar ch = text.at(i);
            uint code = ch.unicode();
            int units = 1;
            if (ch.isHighSurrogate() && i + 1 < text.size() && text.at(i + 1).isLowSurrogate()) {
                units = 2;
                code = QChar::surrogateToUcs4(ch, text.at(i + 1));
            }
            const int utf8 = code < 0x80 ? 1 : (code < 0x800 ? 2 : (code < 0x10000 ? 3 : 4));
            byte += uint32_t(utf8);
            i += units;
            if (code == '\n') {
                m_lineStartByte.append(byte);
                m_lineStartChar.append(i);
            }
        }
        // Сентинел — конец текста: длина последней строки считается как разность
        // соседних начал, без отдельной ветки на последнюю строку.
        m_lineStartByte.append(uint32_t(bytes.size()));
        m_lineStartChar.append(text.size());
        // Если подсчёт разошёлся с QString::toUtf8 (битый суррогат), колонки
        // считать нечем — тогда байт равен символу.
        m_byteEqualsChar = byte != uint32_t(bytes.size());
    }

    void locate(uint32_t offset, int *line, int *character) const
    {
        const auto it = std::upper_bound(m_lineStartByte.cbegin(), m_lineStartByte.cend(), offset);
        const int last = int(m_lineStartByte.size()) - 2;
        const int index = qBound(0, int(it - m_lineStartByte.cbegin()) - 1, last);
        *line = index;
        const uint32_t inLine = offset - m_lineStartByte.at(index);
        if (m_byteEqualsChar || isAscii(index))
            *character = int(inLine);
        else
            *character =
                QString::fromUtf8(m_bytes.constData() + m_lineStartByte.at(index), int(inLine))
                    .size();
    }

    // Начало строки в байтах: по ним Session вырезает окно пересборки.
    // Индекс клампится к последней строке — сентинел конца текста остаётся
    // сентинелом.
    uint32_t lineStartByte(int line) const
    {
        return m_lineStartByte.at(qBound(0, line, int(m_lineStartByte.size()) - 2));
    }

    // Последняя строка документа (нумерация с нуля, как у токенов).
    int lastLine() const { return int(m_lineStartByte.size()) - 2; }

private:
    bool isAscii(int index) const
    {
        const uint32_t byteLen = m_lineStartByte.at(index + 1) - m_lineStartByte.at(index);
        const int charLen = m_lineStartChar.at(index + 1) - m_lineStartChar.at(index);
        return int(byteLen) == charLen;
    }

    const QByteArray &m_bytes;
    QVector<uint32_t> m_lineStartByte;
    QVector<int> m_lineStartChar;
    bool m_byteEqualsChar = false;
};

// Узлы, которые красятся целиком и внутрь которых заглядывать незачем:
// литералы и комментарии. Внутри шаблонных и f-строк есть подстановки, но цвет
// у них один — так же поступает большинство редакторов.
bool wholeNodeKind(SV type, Kind *kind)
{
    if (is(type, "comment")) {
        *kind = Kind::Comment;
        return true;
    }
    if (is(type, "string") || is(type, "string_literal") || is(type, "string_content")
        || is(type, "string_start") || is(type, "string_end")
        || is(type, "raw_string_literal") || is(type, "char_literal")
        || is(type, "system_lib_string") || is(type, "template_string")
        || is(type, "heredoc_body")) {
        *kind = Kind::String;
        return true;
    }
    // C/C++ зовут число number_literal, JS — number, Python — integer/float.
    if (is(type, "number_literal") || is(type, "number") || is(type, "integer")
        || is(type, "float")) {
        *kind = Kind::Number;
        return true;
    }
    return false;
}

bool ancestorIs(TSNode node, const char *type, int levels)
{
    TSNode current = ts_node_parent(node);
    for (int i = 0; i < levels; ++i) {
        if (ts_node_is_null(current))
            return false;
        if (is(SV(ts_node_type(current)), type))
            return true;
        current = ts_node_parent(current);
    }
    return false;
}

// Роль узла без детей. Один и тот же identifier значит разное в зависимости от
// родителя и поля: вызов, объявление функции, поле структуры, переменная.
bool contextKind(TSNode node, SV parent, SV field, Kind *kind)
{
    const SV type = ts_node_type(node);

    // Примитивные типы (int, unsigned char) — синие, как их красили правила.
    if (is(type, "primitive_type")) {
        *kind = Kind::Keyword;
        return true;
    }
    if (is(type, "type_identifier") || is(type, "namespace_identifier")) {
        *kind = Kind::Type;
        return true;
    }
    if (is(type, "property_identifier") || is(type, "field_identifier")) {
        *kind = Kind::Property;
        return true;
    }
    if (!is(type, "identifier"))
        return false;

    // Имя вызова: f(...) и obj.f(...).
    if (is(field, "function") && (is(parent, "call_expression") || is(parent, "call"))) {
        *kind = Kind::Function;
        return true;
    }
    // Имя объявления или определения функции: int f(...), а также int *f(...),
    // где между function_declarator и именем стоит pointer_declarator.
    if (is(field, "declarator") && ancestorIs(node, "function_declarator", 2)) {
        *kind = Kind::Function;
        return true;
    }
    // Имя метода вне класса: void Foo::bar(...) — имя стоит в qualified_identifier.
    if (is(parent, "qualified_identifier") && ancestorIs(node, "function_declarator", 2)) {
        *kind = Kind::Function;
        return true;
    }
    if (is(field, "name")) {
        // Языки без деклараторов (Python, JS) называют функцию полем name.
        if (is(parent, "function_definition") || is(parent, "function_declaration")
            || is(parent, "generator_function_declaration")
            || is(parent, "method_definition") || is(parent, "function_item")) {
            *kind = Kind::Function;
            return true;
        }
        if (is(parent, "class_definition") || is(parent, "class_declaration")) {
            *kind = Kind::Type;
            return true;
        }
        // Имя макроса в #define — фиолетовое, как и сама директива.
        if (is(parent, "preproc_def") || is(parent, "preproc_function_def")) {
            *kind = Kind::Preprocessor;
            return true;
        }
    }
    // Атрибут Python: obj.field.
    if (is(field, "attribute")) {
        *kind = Kind::Property;
        return true;
    }
    *kind = Kind::Variable;
    return true;
}

// Обход дерева: узлы, которые красятся целиком, разрезаются по строкам — формат
// в QTextDocument не выходит за пределы блока.
//
// Окно [from, to) и диапазон строк [lowLine, highLine] — та часть нового
// текста, которую надо пересобрать; токены вне окна остаются из прошлого
// разбора (см. Session::tokens). У полного разбора окно — весь документ.
class Writer
{
public:
    Writer(const QByteArray &bytes, const Locator &locator, uint32_t from, uint32_t to,
           int lowLine, int highLine)
        : m_bytes(bytes), m_locator(locator), m_from(from), m_to(to), m_lowLine(lowLine),
          m_highLine(highLine)
    {
    }

    // Узел целиком вне окна: его поддерево обходить незачем.
    bool outside(uint32_t start, uint32_t end) const { return end <= m_from || start >= m_to; }

    // Ребёнок начинается за окном — следующий тоже, перебор можно кончать.
    bool pastEnd(uint32_t start) const { return start >= m_to; }

    uint32_t windowFrom() const { return m_from; }

    void addRange(uint32_t start, uint32_t end, Kind kind)
    {
        if (end <= start)
            return;
        const char *base = m_bytes.constData();
        uint32_t from = start;
        while (from < end) {
            const char *newline =
                static_cast<const char *>(std::memchr(base + from, '\n', size_t(end - from)));
            const uint32_t stop = newline ? uint32_t(newline - base) : end;
            if (stop > from) {
                int line = 0;
                int first = 0;
                int lastLine = 0;
                int last = 0;
                m_locator.locate(from, &line, &first);
                m_locator.locate(stop, &lastLine, &last);
                // Многострочный узел (блок комментария, сырая строка) может
                // начаться выше окна: его строки вне окна уже есть в прошлых
                // токенах, второй раз их не пишем.
                if (lastLine == line && last > first && line >= m_lowLine && line <= m_highLine) {
                    Token token;
                    token.line = line;
                    token.character = first;
                    token.length = last - first;
                    token.kind = kind;
                    m_tokens.append(token);
                }
            }
            from = newline ? stop + 1 : end;
        }
    }

    QVector<Token> taken() { return std::move(m_tokens); }

private:
    const QByteArray &m_bytes;
    const Locator &m_locator;
    uint32_t m_from = 0;
    uint32_t m_to = 0;
    int m_lowLine = 0;
    int m_highLine = 0;
    QVector<Token> m_tokens;
};

// Обход идёт курсором, а не ts_node_child(node, i): нумерованный доступ
// к ребёнку широкого узла (translation_unit на двадцать тысяч объявлений)
// перебирает детей с начала, и обход становится квадратичным — на файле
// в 20 тыс. строк это 77 мс вместо единиц. У курсора и переход к ребёнку,
// и переход к соседу — шаг по дереву.
//
// Окно пересборки обходится без перебора соседей с начала: узел, начавшийся
// выше окна, спускается сразу к ребёнку, который окно накрывает
// (ts_tree_cursor_goto_first_child_for_byte), а перебор кончается на первом
// ребёнке за окном. Поэтому цена правки не зависит от глубины вложенности
// и числа соседей.
void visit(TSTreeCursor *cursor, SV parentType, Writer *out)
{
    const TSNode node = ts_tree_cursor_current_node(cursor);
    // Роль слова зависит только от него самого и его предков, поэтому
    // поддерево вне окна можно пропустить целиком — даже не заходя внутрь.
    if (out->outside(ts_node_start_byte(node), ts_node_end_byte(node)))
        return;

    const SV type = ts_node_type(node);
    const char *fieldName = ts_tree_cursor_current_field_name(cursor);
    const SV field = fieldName ? SV(fieldName) : SV();
    const uint32_t childCount = ts_node_child_count(node);

    if (!ts_node_is_named(node)) {
        // Анонимные узлы — сами ключевые слова и знаки препинания. Список
        // ключевых слов берётся у грамматики, а не переписывается руками;
        // пунктуацию не красим совсем — её цвет совпал бы с обычным текстом.
        if (childCount == 0 && !type.empty()) {
            const char first = type.front();
            if ((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z') || first == '_')
                out->addRange(ts_node_start_byte(node), ts_node_end_byte(node), Kind::Keyword);
            else if (first == '#')
                out->addRange(ts_node_start_byte(node), ts_node_end_byte(node), Kind::Preprocessor);
        }
    } else {
        Kind kind = Kind::Variable;
        if (wholeNodeKind(type, &kind)) {
            out->addRange(ts_node_start_byte(node), ts_node_end_byte(node), kind);
            return;
        }
        if (childCount == 0 && contextKind(node, parentType, field, &kind)) {
            out->addRange(ts_node_start_byte(node), ts_node_end_byte(node), kind);
            return;
        }
    }

    // Ребёнок, накрывающий начало окна, ищется сразу: спуск от первого значил
    // бы перебрать всех соседей над окном — ту же цену, что и весь обход.
    const bool entered = ts_node_start_byte(node) < out->windowFrom()
        ? ts_tree_cursor_goto_first_child_for_byte(cursor, out->windowFrom())
        : ts_tree_cursor_goto_first_child(cursor);
    if (!entered)
        return;
    do {
        if (out->pastEnd(ts_node_start_byte(ts_tree_cursor_current_node(cursor))))
            break;
        visit(cursor, type, out);
    } while (ts_tree_cursor_goto_next_sibling(cursor));
    ts_tree_cursor_goto_parent(cursor);
}

// Проход по всему дереву от корня: курсор создаётся и удаляется здесь же.
void collect(TSNode root, Writer *out)
{
    TSTreeCursor cursor = ts_tree_cursor_new(root);
    visit(&cursor, SV(), out);
    ts_tree_cursor_delete(&cursor);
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

QVector<Token> tokens(const QString &ext, const QString &text)
{
    // Разовый разбор: тот же путь, что у Session, но без прошлого дерева
    // (тесты, file_skeleton, любой вызов без своего состояния).
    Session session;
    return session.tokens(ext, text);
}

struct Session::Impl
{
#if defined(CHUI_HAVE_TREE_SITTER)
    TSParser *parser = nullptr;
    TSTree *tree = nullptr; // прошлое дерево
    QByteArray bytes;       // текст, к которому относится tree
    QVector<Token> tokens;  // токены того же текста: их и пересобирает правка
    Lang lang = Lang::None;

    ~Impl()
    {
        if (tree)
            ts_tree_delete(tree);
        if (parser)
            ts_parser_delete(parser);
    }

    // Забыть дерево и текст, но оставить парсер: у него та же грамматика, что
    // у документа, а ts_parser_new + set_language на каждый разбор — лишняя
    // работа.
    void clear()
    {
        if (tree)
            ts_tree_delete(tree);
        tree = nullptr;
        bytes.clear();
        tokens.clear();
    }
#endif
};

Session::Session() : m_impl(std::make_unique<Impl>()) {}

Session::~Session() = default;

void Session::reset()
{
#if defined(CHUI_HAVE_TREE_SITTER)
    m_impl->clear();
    if (m_impl->parser) {
        ts_parser_delete(m_impl->parser);
        m_impl->parser = nullptr;
    }
    m_impl->lang = Lang::None;
#endif
}

#if defined(CHUI_HAVE_TREE_SITTER)
namespace {

// Начало ли это символа UTF-8: у продолжения старшие биты — 10.
bool atCharStart(const QByteArray &bytes, int offset)
{
    return offset >= bytes.size() || (bytes.at(offset) & 0xC0) != 0x80;
}

// Точка (строка, колонка в БАЙТАХ) на смещении — так их ждёт tree-sitter.
TSPoint pointAt(const QByteArray &bytes, int offset)
{
    TSPoint point{0, 0};
    const int limit = qMin(offset, int(bytes.size()));
    for (int i = 0; i < limit; ++i) {
        if (bytes.at(i) == '\n') {
            ++point.row;
            point.column = 0;
        } else {
            ++point.column;
        }
    }
    return point;
}

// Правка между двумя версиями текста: общий префикс и общий хвост. Одна
// сплошная правка покрывает и вставку символа, и замену строки, и вставку
// блока — набранный текст меняется именно так.
//
// Границы возвращаются строками: по ним Session решает, какие токены
// пересобирать, а какие переносить из прошлого разбора.
struct Edit
{
    bool changed = false;
    int firstLine = 0;   // где правка началась (у старого и нового текста одна строка)
    int oldLastLine = 0; // последняя затронутая строка старого текста
    int newLastLine = 0; // то же у нового
};

Edit applyEdit(TSTree *tree, const QByteArray &before, const QByteArray &after)
{
    const int oldSize = int(before.size());
    const int newSize = int(after.size());
    const int limit = qMin(oldSize, newSize);
    int prefix = 0;
    while (prefix < limit && before.at(prefix) == after.at(prefix))
        ++prefix;
    // Границы правки — по границам символов UTF-8: смещение внутри
    // многобайтного символа tree-sitter не переживёт.
    while (!atCharStart(before, prefix))
        --prefix;
    int suffix = 0;
    while (suffix < limit - prefix
           && before.at(oldSize - 1 - suffix) == after.at(newSize - 1 - suffix))
        ++suffix;
    while (!atCharStart(before, oldSize - suffix))
        --suffix;

    if (prefix == oldSize && prefix == newSize)
        return {}; // текст тот же — править нечего

    TSInputEdit edit;
    edit.start_byte = uint32_t(prefix);
    edit.old_end_byte = uint32_t(oldSize - suffix);
    edit.new_end_byte = uint32_t(newSize - suffix);
    edit.start_point = pointAt(before, prefix);
    edit.old_end_point = pointAt(before, oldSize - suffix);
    edit.new_end_point = pointAt(after, newSize - suffix);
    ts_tree_edit(tree, &edit);

    Edit result;
    result.changed = true;
    result.firstLine = int(edit.start_point.row);
    result.oldLastLine = int(edit.old_end_point.row);
    result.newLastLine = int(edit.new_end_point.row);
    return result;
}

// Строки, где разошлась структура дерева, а не только текст: удалённый «*/»
// делает комментарием весь хвост файла, и строки правки об этом ничего не
// знают. Координаты — нового дерева, потому что старое уже отредактировано
// ts_tree_edit. Диапазон правки и эти строки только расширяются: правка в
// комментарии той же длины структуру не меняет, и её покрывает сама правка.
void extendByChangedRanges(TSTree *oldTree, TSTree *newTree, int *lowLine, int *highLine)
{
    uint32_t count = 0;
    TSRange *ranges = ts_tree_get_changed_ranges(oldTree, newTree, &count);
    for (uint32_t i = 0; i < count; ++i) {
        *lowLine = qMin(*lowLine, int(ranges[i].start_point.row));
        *highLine = qMax(*highLine, int(ranges[i].end_point.row));
    }
    // Массив выделен malloc внутри tree-sitter, а не new.
    std::free(ranges);
}

} // namespace
#endif

QVector<Token> Session::tokens(const QString &ext, const QString &text)
{
    const Lang lang = langForExt(ext);
    if (lang == Lang::None) {
        reset();
        return {};
    }

#if !defined(CHUI_HAVE_TREE_SITTER)
    Q_UNUSED(text)
    return {};
#else
    const TSLanguage *language = languageFor(lang);
    if (language == nullptr)
        return {};

    if (m_impl->parser == nullptr || m_impl->lang != lang) {
        // Другая грамматика (или первая): прошлое дерево к новому языку не
        // относится, парсер подменяется целиком.
        m_impl->clear();
        if (m_impl->parser) {
            ts_parser_delete(m_impl->parser);
            m_impl->parser = nullptr;
        }
        m_impl->parser = ts_parser_new();
        if (m_impl->parser == nullptr)
            return {};
        if (!ts_parser_set_language(m_impl->parser, language)) {
            ts_parser_delete(m_impl->parser);
            m_impl->parser = nullptr;
            return {};
        }
        m_impl->lang = lang;
    }

    QByteArray bytes = text.toUtf8();
    TSTree *previous = m_impl->tree;
    Edit edit;
    if (previous)
        edit = applyEdit(previous, m_impl->bytes, bytes);
    // Тот же текст (например, перерисовка без правки): прошлые токены
    // годятся как есть, разбирать и обходить нечего.
    if (previous && !edit.changed)
        return m_impl->tokens;

    TSTree *tree = ts_parser_parse_string(m_impl->parser, previous, bytes.constData(),
                                          uint32_t(bytes.size()));
    if (tree == nullptr) {
        // Разбор сорвался: прошлое дерево больше не продолжение этого текста.
        m_impl->clear();
        return {};
    }

    const Locator locator(text, bytes);
    QVector<Token> tokens;
    if (previous) {
        // Пересобирается не весь файл, а только строки правки и те, где
        // разошлась структура; токены выше и ниже переезжают из прошлого
        // разбора (ниже — со сдвигом на разницу строк).
        int lowLine = edit.firstLine;
        int highLine = edit.newLastLine;
        extendByChangedRanges(previous, tree, &lowLine, &highLine);
        const int lastLine = locator.lastLine();
        lowLine = qBound(0, lowLine, lastLine);
        highLine = qBound(lowLine, highLine, lastLine);

        const uint32_t from = locator.lineStartByte(lowLine);
        const uint32_t to = highLine >= lastLine ? uint32_t(bytes.size())
                                                 : locator.lineStartByte(highLine + 1);
        Writer writer(bytes, locator, from, to, lowLine, highLine);
        collect(ts_tree_root_node(tree), &writer);

        const int shift = edit.newLastLine - edit.oldLastLine;
        const int oldHighLine = highLine - shift;
        tokens.reserve(m_impl->tokens.size() + 64);
        for (const Token &token : std::as_const(m_impl->tokens)) {
            if (token.line < lowLine)
                tokens.append(token);
        }
        tokens += writer.taken();
        for (const Token &token : std::as_const(m_impl->tokens)) {
            if (token.line <= oldHighLine)
                continue;
            Token moved = token;
            moved.line += shift;
            tokens.append(moved);
        }
    } else {
        Writer writer(bytes, locator, 0, uint32_t(bytes.size()), 0, locator.lastLine());
        collect(ts_tree_root_node(tree), &writer);
        tokens = writer.taken();
    }

    // Прошлое дерево живёт до конца разбора: parse вернул новое, а это
    // поддеревьями уже не делится.
    if (m_impl->tree)
        ts_tree_delete(m_impl->tree);
    m_impl->tree = tree;
    m_impl->bytes = std::move(bytes);
    m_impl->tokens = tokens;
    return m_impl->tokens;
#endif
}

} // namespace Ast
