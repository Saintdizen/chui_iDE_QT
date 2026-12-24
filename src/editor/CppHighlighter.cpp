#include "editor/CppHighlighter.h"

#include "editor/SyntaxColors.h"
#include "editor/WordChars.h"

#include <QHash>
#include <QSet>
#include <QTextBlock>
#include <QTextDocument>

#include <algorithm>
#include <utility>

namespace {
QTextCharFormat makeFormat(const QColor &color, bool bold = false, bool italic = false)
{
    QTextCharFormat fmt;
    fmt.setForeground(color);
    // Жирный тут только весом: ось wght в QTextCharFormat не положить, а
    // font.variableAxes в QML до форматов подсветки не достаёт. Значит, к
    // оси тела (FontRendering::kTextWeight) Qt добавит синтетическое
    // утолщение — для ключевых слов это и нужно, вид почти как у 700.
    if (bold)
        fmt.setFontWeight(QFont::Bold);
    if (italic)
        fmt.setFontItalic(italic);
    return fmt;
}

// Цвет по имени типа токена из легенды сервера. Палитра та же, что у правил
// подсветки: два источника цвета не должны давать разные оттенки одного и того
// же понятия. Неизвестный тип — false, такой токен просто не трогаем: сервер
// вправе знать больше, чем мы умеем раскрасить.
bool semanticFormat(const QString &type, QTextCharFormat *format)
{
    static const QHash<QString, QTextCharFormat> formats = {
        {QStringLiteral("keyword"), makeFormat(QColor(SyntaxColors::keyword), true)},
        {QStringLiteral("modifier"), makeFormat(QColor(SyntaxColors::keyword), true)},
        {QStringLiteral("type"), makeFormat(QColor(SyntaxColors::type))},
        {QStringLiteral("class"), makeFormat(QColor(SyntaxColors::type))},
        {QStringLiteral("struct"), makeFormat(QColor(SyntaxColors::type))},
        {QStringLiteral("enum"), makeFormat(QColor(SyntaxColors::type))},
        {QStringLiteral("interface"), makeFormat(QColor(SyntaxColors::type))},
        {QStringLiteral("namespace"), makeFormat(QColor(SyntaxColors::type))},
        {QStringLiteral("typeParameter"), makeFormat(QColor(SyntaxColors::type))},
        {QStringLiteral("function"), makeFormat(QColor(SyntaxColors::function))},
        {QStringLiteral("method"), makeFormat(QColor(SyntaxColors::function))},
        {QStringLiteral("variable"), makeFormat(QColor(SyntaxColors::variable))},
        {QStringLiteral("parameter"), makeFormat(QColor(SyntaxColors::variable))},
        {QStringLiteral("property"), makeFormat(QColor(SyntaxColors::variable))},
        {QStringLiteral("enumMember"), makeFormat(QColor(SyntaxColors::variable))},
        {QStringLiteral("event"), makeFormat(QColor(SyntaxColors::variable))},
        {QStringLiteral("number"), makeFormat(QColor(SyntaxColors::number))},
        {QStringLiteral("string"), makeFormat(QColor(SyntaxColors::string))},
        {QStringLiteral("regexp"), makeFormat(QColor(SyntaxColors::string))},
        {QStringLiteral("comment"), makeFormat(QColor(SyntaxColors::comment), false, true)},
        {QStringLiteral("macro"), makeFormat(QColor(SyntaxColors::preprocessor))},
        {QStringLiteral("decorator"), makeFormat(QColor(SyntaxColors::preprocessor))},
        {QStringLiteral("operator"), makeFormat(QColor(SyntaxColors::plain))},
    };
    const auto it = formats.constFind(type);
    if (it == formats.constEnd())
        return false;
    *format = it.value();
    return true;
}

// Цвет роли из дерева разбора. Палитра общая с правилами и семантическими
// токенами: три источника цвета не должны давать разные оттенки одного понятия.
const QTextCharFormat &astFormat(Ast::Kind kind)
{
    static const QTextCharFormat keyword = makeFormat(QColor(SyntaxColors::keyword), true);
    static const QTextCharFormat type = makeFormat(QColor(SyntaxColors::type));
    static const QTextCharFormat function = makeFormat(QColor(SyntaxColors::function));
    static const QTextCharFormat variable = makeFormat(QColor(SyntaxColors::variable));
    static const QTextCharFormat number = makeFormat(QColor(SyntaxColors::number));
    static const QTextCharFormat string = makeFormat(QColor(SyntaxColors::string));
    static const QTextCharFormat comment = makeFormat(QColor(SyntaxColors::comment), false, true);
    static const QTextCharFormat preprocessor = makeFormat(QColor(SyntaxColors::preprocessor));

    switch (kind) {
    case Ast::Kind::Keyword: return keyword;
    case Ast::Kind::Type: return type;
    case Ast::Kind::Function: return function;
    case Ast::Kind::Variable:
    case Ast::Kind::Property: return variable;
    case Ast::Kind::Number: return number;
    case Ast::Kind::String: return string;
    case Ast::Kind::Comment: return comment;
    case Ast::Kind::Preprocessor: return preprocessor;
    }
    return variable;
}

// Строки, вид которых изменился: только их и надо перекрашивать. Оба списка
// отсортированы, поэтому сравнение идёт слиянием, а не словарём на строку.
QSet<int> changedLines(const QVector<Ast::Token> &before, const QVector<Ast::Token> &after)
{
    QSet<int> lines;
    int i = 0;
    int j = 0;
    while (i < before.size() || j < after.size()) {
        if (i < before.size() && j < after.size() && before.at(i).line == after.at(j).line &&
            before.at(i).character == after.at(j).character &&
            before.at(i).length == after.at(j).length && before.at(i).kind == after.at(j).kind) {
            ++i;
            ++j;
            continue;
        }
        const bool takeBefore =
            j >= after.size() || (i < before.size() && before.at(i).line < after.at(j).line);
        const int line = takeBefore ? before.at(i).line : after.at(j).line;
        lines.insert(line);
        if (i < before.size() && before.at(i).line == line)
            ++i;
        if (j < after.size() && after.at(j).line == line)
            ++j;
    }
    return lines;
}

// Границы слова — те же, что у \b в прежних правилах: [A-Za-z0-9_]. Само
// правило — в WordChars: им же режет слово редактор.
using WordChars::isWordChar;

// Слово может начинаться не с цифры: токен из одних цифр — это число.
bool isWordStartChar(QChar c)
{
    const ushort u = c.unicode();
    return (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || u == '_';
}

// Цвет волны по важности LSP: ошибка, предупреждение, всё остальное —
// информация и подсказка. Оттенки те же, что у панели «Проблемы».
QColor diagnosticColor(int severity)
{
    switch (severity) {
    case 1: return QColor(SyntaxColors::diagnosticError);
    case 2: return QColor(SyntaxColors::diagnosticWarning);
    default: return QColor(SyntaxColors::diagnosticInfo);
    }
}
} // namespace

CppHighlighter::CppHighlighter(QTextDocument *parent) : QSyntaxHighlighter(parent)
{
    const QColor keywordColor(SyntaxColors::keyword);
    const QColor typeColor(SyntaxColors::type);
    const QColor stringColor(SyntaxColors::string);
    const QColor numberColor(SyntaxColors::number);
    const QColor functionColor(SyntaxColors::function);

    m_commentFormat = makeFormat(QColor(SyntaxColors::comment), false, true);
    m_preprocessorFormat = makeFormat(QColor(SyntaxColors::preprocessor));

    const QStringList keywords = {
        QStringLiteral("alignas"),       QStringLiteral("alignof"),     QStringLiteral("auto"),
        QStringLiteral("bool"),          QStringLiteral("break"),       QStringLiteral("case"),
        QStringLiteral("catch"),         QStringLiteral("char"),        QStringLiteral("class"),
        QStringLiteral("const"),         QStringLiteral("consteval"),   QStringLiteral("constexpr"),
        QStringLiteral("constinit"),     QStringLiteral("continue"),    QStringLiteral("co_await"),
        QStringLiteral("co_return"),     QStringLiteral("co_yield"),    QStringLiteral("decltype"),
        QStringLiteral("default"),       QStringLiteral("delete"),      QStringLiteral("do"),
        QStringLiteral("double"),        QStringLiteral("else"),        QStringLiteral("enum"),
        QStringLiteral("explicit"),      QStringLiteral("export"),      QStringLiteral("extern"),
        QStringLiteral("false"),         QStringLiteral("float"),       QStringLiteral("for"),
        QStringLiteral("friend"),        QStringLiteral("goto"),        QStringLiteral("if"),
        QStringLiteral("inline"),        QStringLiteral("int"),         QStringLiteral("long"),
        QStringLiteral("mutable"),       QStringLiteral("namespace"),   QStringLiteral("new"),
        QStringLiteral("noexcept"),      QStringLiteral("nullptr"),     QStringLiteral("operator"),
        QStringLiteral("private"),       QStringLiteral("protected"),   QStringLiteral("public"),
        QStringLiteral("register"),      QStringLiteral("return"),      QStringLiteral("short"),
        QStringLiteral("signed"),        QStringLiteral("sizeof"),      QStringLiteral("static"),
        QStringLiteral("static_assert"), QStringLiteral("static_cast"), QStringLiteral("struct"),
        QStringLiteral("switch"),        QStringLiteral("template"),    QStringLiteral("this"),
        QStringLiteral("thread_local"),  QStringLiteral("throw"),       QStringLiteral("true"),
        QStringLiteral("try"),           QStringLiteral("typedef"),     QStringLiteral("typeid"),
        QStringLiteral("typename"),      QStringLiteral("union"),       QStringLiteral("unsigned"),
        QStringLiteral("using"),         QStringLiteral("virtual"),     QStringLiteral("void"),
        QStringLiteral("volatile"),      QStringLiteral("wchar_t"),     QStringLiteral("while"),
    };
    const QTextCharFormat keywordFormat = makeFormat(keywordColor, true);
    m_words.reserve(keywords.size() + 16);
    for (const QString &kw : keywords)
        m_words.insert(kw, keywordFormat);

    // Типы Qt и стандартной библиотеки — эвристика по «заглавной» первой букве
    // вынесена в отдельное правило ниже, здесь явные частые типы.
    const QStringList types = {
        QStringLiteral("size_t"),   QStringLiteral("int8_t"),     QStringLiteral("int16_t"),
        QStringLiteral("int32_t"),  QStringLiteral("int64_t"),    QStringLiteral("uint8_t"),
        QStringLiteral("uint16_t"), QStringLiteral("uint32_t"),   QStringLiteral("uint64_t"),
        QStringLiteral("string"),   QStringLiteral("vector"),     QStringLiteral("map"),
        QStringLiteral("set"),      QStringLiteral("shared_ptr"), QStringLiteral("unique_ptr"),
    };
    const QTextCharFormat typeFormat = makeFormat(typeColor);
    for (const QString &t : types)
        m_words.insert(t, typeFormat);

    m_numberFormat = makeFormat(numberColor);
    m_numberRule = QRegularExpression(QStringLiteral("\\b[0-9]+(?:\\.[0-9]+)?[fFuUlL]*\\b"));
    m_functionFormat = makeFormat(functionColor);
    // Строки и символьные литералы разбирает highlightBlock целиком — иначе
    // правила не отличают кавычки внутри комментариев и наоборот.
    m_stringFormat = makeFormat(stringColor);
}

void CppHighlighter::highlightBlock(const QString &text)
{
    const int len = text.length();
    // Что уже покрашено в этом блоке — в порядке применения. QSyntaxHighlighter
    // форматы не сливает: перекрывающий setFormat заменяет цвет участка
    // целиком (последний побеждает). Диагностике нужен выигравший цвет — иначе
    // подчёркивание стёрло бы цвет букв.
    QVector<QTextLayout::FormatRange> applied;

    setCurrentBlockState(0);

    // Базовый слой: роли из дерева разбора, если для языка есть грамматика,
    // иначе — правила-регексы.
    if (m_astActive)
        applyAstTokens(len, &applied);
    else
        applyRules(text, &applied);

    // Семантический слой — последним из цветов: он уточняет то, что базовый
    // слой угадал по форме (тип переменной, объявление против использования).
    if (!m_semantic.isEmpty()) {
        const int blockNumber = currentBlock().blockNumber();
        auto token = std::lower_bound(
            m_semantic.cbegin(), m_semantic.cend(), blockNumber,
            [](const SemanticToken &value, int line) { return value.line < line; });
        for (; token != m_semantic.cend() && token->line == blockNumber; ++token) {
            const int start = qBound(0, token->character, len);
            const int count = qMin(token->length, len - start);
            QTextCharFormat format;
            if (count > 0 && semanticFormat(token->type, &format))
                putFormat(start, count, format, &applied);
        }
    }

    // Диагностика — совсем последней: цвет для неё берём из уже покрашенного,
    // чтобы волна не стёрла подсветку.
    applyDiagnostics(len, applied);
}

// Цвета строки и комментария — одни на оба слоя (правила и дерево разбора):
// astFormat и makeFormat в конструкторе берут одни и те же строки, поэтому
// сравнение по цвету видит и тот, и другой.
CppHighlighter::Lexeme CppHighlighter::lexemeAt(int position) const
{
    const QTextDocument *doc = document();
    if (!doc || position < 0)
        return Lexeme::Code;
    const QTextBlock block = doc->findBlock(position);
    if (!block.isValid() || !block.layout())
        return Lexeme::Code;
    const int column = position - block.position();
    const QColor stringColor(SyntaxColors::string);
    const QColor commentColor(SyntaxColors::comment);
    // Последний накрывающий формат побеждает — тем же порядком красит и
    // сама подсветка. Форматы без цвета букв (волна диагностики) пропускаем:
    // они не меняют, строка это или код.
    Lexeme found = Lexeme::Code;
    for (const QTextLayout::FormatRange &range : block.layout()->formats()) {
        if (column < range.start || column >= range.start + range.length)
            continue;
        const QBrush fg = range.format.foreground();
        if (fg.style() == Qt::NoBrush || !fg.color().isValid())
            continue;
        if (fg.color() == commentColor)
            found = Lexeme::Comment;
        else if (fg.color() == stringColor)
            found = Lexeme::String;
        else
            found = Lexeme::Code;
    }
    return found;
}

void CppHighlighter::putFormat(int start, int count, const QTextCharFormat &format,
                               QVector<QTextLayout::FormatRange> *applied)
{
    if (count <= 0)
        return;
    setFormat(start, count, format);
    applied->append(QTextLayout::FormatRange{start, count, format});
}

void CppHighlighter::applyAstTokens(int textLength, QVector<QTextLayout::FormatRange> *applied)
{
    const int blockNumber = currentBlock().blockNumber();
    auto token = std::lower_bound(m_ast.cbegin(), m_ast.cend(), blockNumber,
                                  [](const Ast::Token &value, int line) {
                                      return value.line < line;
                                  });
    for (; token != m_ast.cend() && token->line == blockNumber; ++token) {
        const int start = qBound(0, token->character, textLength);
        const int count = qMin(token->length, textLength - start);
        putFormat(start, count, astFormat(token->kind), applied);
    }
}

void CppHighlighter::applyRules(const QString &text, QVector<QTextLayout::FormatRange> *applied)
{
    constexpr int StateInBlockComment = 1;

    const int len = text.length();
    // Участки, занятые литералами и комментариями: правила слов к ним не применяем.
    QVector<QPair<int, int>> protectedRanges;
    const auto putFormat = [this, applied](int start, int count, const QTextCharFormat &format) {
        CppHighlighter::putFormat(start, count, format, applied);
    };
    int i = 0;

    // Продолжение блочного комментария с предыдущей строки.
    if (previousBlockState() == StateInBlockComment) {
        const int end = text.indexOf(QStringLiteral("*/"));
        if (end < 0) {
            putFormat(0, len, m_commentFormat);
            setCurrentBlockState(StateInBlockComment);
            return;
        }
        putFormat(0, end + 2, m_commentFormat);
        protectedRanges.append(qMakePair(0, end + 2));
        i = end + 2;
    }

    // Один проход слева направо: литералы, комментарии, директива препроцессора.
    while (i < len) {
        const QChar c = text.at(i);

        if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            const QChar quote = c;
            int j = i + 1;
            while (j < len) {
                const QChar ch = text.at(j);
                if (ch == QLatin1Char('\\')) {
                    j += 2;
                    continue;
                }
                ++j;
                if (ch == quote)
                    break;
            }
            if (j > len)
                j = len;
            putFormat(i, j - i, m_stringFormat);
            protectedRanges.append(qMakePair(i, j));
            i = j;
            continue;
        }

        if (c == QLatin1Char('/') && i + 1 < len) {
            if (text.at(i + 1) == QLatin1Char('/')) {
                putFormat(i, len - i, m_commentFormat);
                protectedRanges.append(qMakePair(i, len));
                break;
            }
            if (text.at(i + 1) == QLatin1Char('*')) {
                const int end = text.indexOf(QStringLiteral("*/"), i + 2);
                if (end < 0) {
                    putFormat(i, len - i, m_commentFormat);
                    protectedRanges.append(qMakePair(i, len));
                    setCurrentBlockState(StateInBlockComment);
                    break;
                }
                putFormat(i, end + 2 - i, m_commentFormat);
                protectedRanges.append(qMakePair(i, end + 2));
                i = end + 2;
                continue;
            }
        }

        if (c == QLatin1Char('#')) {
            int k = i - 1;
            while (k >= 0 && (text.at(k) == QLatin1Char(' ') || text.at(k) == QLatin1Char('\t')))
                --k;
            if (k < 0) { // директива начинается с начала строки — до конца строки
                putFormat(i, len - i, m_preprocessorFormat);
                protectedRanges.append(qMakePair(i, len));
                break;
            }
        }

        ++i;
    }

    // Участок под литералом или комментарием правилами не красится.
    const auto overlapsProtected = [&protectedRanges](int start, int end) {
        for (const auto &range : protectedRanges) {
            if (start < range.second && range.first < end)
                return true;
        }
        return false;
    };

    // ── слова ─────────────────────────────────────────────────────────────────
    // Один проход по строке: ключевое слово или тип — точное совпадение со
    // словарём, вызов функции — следующая за словом '('. Приоритет задан явно:
    // слово из словаря важнее формы (прежний порядок правил отдавал «if (»
    // цвет вызова, потому что правило функции шло последним).
    for (int i = 0; i < len;) {
        if (!isWordChar(text.at(i))) {
            ++i;
            continue;
        }
        int end = i;
        while (end < len && isWordChar(text.at(end)))
            ++end;
        const int start = i;
        i = end;
        // Токен с цифры — число, его разбирает правило ниже.
        if (!isWordStartChar(text.at(start)))
            continue;
        if (overlapsProtected(start, end))
            continue;

        const QString word = text.mid(start, end - start);
        const auto known = m_words.constFind(word);
        if (known != m_words.constEnd()) {
            putFormat(start, end - start, known.value());
            continue;
        }
        int next = end;
        while (next < len
               && (text.at(next) == QLatin1Char(' ') || text.at(next) == QLatin1Char('\t'))) {
            ++next;
        }
        if (next < len && text.at(next) == QLatin1Char('('))
            putFormat(start, end - start, m_functionFormat);
    }

    // ── числа ─────────────────────────────────────────────────────────────────
    // Единственное регулярное правило: граница слова, дробная часть и суффикс
    // [fFuUlL] — три условия, которые проще оставить движку, а не проверять
    // вручную в общем проходе.
    auto numbers = m_numberRule.globalMatch(text);
    while (numbers.hasNext()) {
        const auto match = numbers.next();
        const int start = match.capturedStart();
        const int end = start + match.capturedLength();
        if (!overlapsProtected(start, end))
            putFormat(start, end - start, m_numberFormat);
    }
}

void CppHighlighter::setSemanticTokens(const QVector<SemanticToken> &tokens)
{
    // Строки, которые были подсвечены раньше и могли остаться: их надо
    // пересчитать, даже если новых токенов для них уже нет.
    QSet<int> lines;
    for (const SemanticToken &token : m_semantic)
        lines.insert(token.line);

    m_semantic = tokens;
    std::stable_sort(m_semantic.begin(), m_semantic.end(),
                     [](const SemanticToken &left, const SemanticToken &right) {
                         if (left.line != right.line)
                             return left.line < right.line;
                         return left.character < right.character;
                     });
    for (const SemanticToken &token : std::as_const(m_semantic))
        lines.insert(token.line);

    QTextDocument *doc = document();
    if (!doc)
        return;
    for (const int line : std::as_const(lines)) {
        const QTextBlock block = doc->findBlockByNumber(line);
        if (block.isValid())
            rehighlightBlock(block);
    }
}

void CppHighlighter::clearSemanticTokens()
{
    if (m_semantic.isEmpty())
        return;
    setSemanticTokens({});
}

void CppHighlighter::setAstTokens(const QVector<Ast::Token> &tokens)
{
    QVector<Ast::Token> next = tokens;
    std::stable_sort(next.begin(), next.end(),
                     [](const Ast::Token &left, const Ast::Token &right) {
                         if (left.line != right.line)
                             return left.line < right.line;
                         return left.character < right.character;
                     });

    // Включение слоя меняет вид всего документа: без AST строку красили
    // правила, с AST — только роли из дерева. Выключение — такая же смена
    // режима, поэтому в обоих случаях пересчитывается весь документ.
    const bool modeChanged = !m_astActive;
    const QSet<int> lines = modeChanged ? QSet<int>() : changedLines(m_ast, next);
    m_ast = std::move(next);
    m_astActive = true;

    QTextDocument *doc = document();
    if (!doc)
        return;
    if (modeChanged) {
        rehighlight();
        return;
    }
    // Токены те же — перекрашивать нечего. Иначе правим только те строки, где
    // роли поехали: набор идёт после каждой паузы, а файл чаще всего
    // меняется в одном месте.
    for (const int line : lines) {
        const QTextBlock block = doc->findBlockByNumber(line);
        if (block.isValid())
            rehighlightBlock(block);
    }
}

void CppHighlighter::clearAstTokens()
{
    if (!m_astActive)
        return;
    m_ast.clear();
    m_astActive = false;
    rehighlight();
}

void CppHighlighter::applyDiagnostics(int textLength,
                                      const QVector<QTextLayout::FormatRange> &applied)
{
    if (m_diagnostics.isEmpty())
        return;
    const int blockNumber = currentBlock().blockNumber();
    // Все диагностики кончились выше — дальше по документу делать нечего.
    if (blockNumber > m_diagnosticLastLine)
        return;

    // Последняя запись с началом не ниже строки блока: дальше диапазонов,
    // которые ещё могут её накрывать, быть не может.
    int low = 0;
    int high = int(m_diagnostics.size());
    while (low < high) {
        const int mid = (low + high) / 2;
        if (m_diagnostics.at(mid).line <= blockNumber)
            low = mid + 1;
        else
            high = mid;
    }
    // Назад — пока префикс-максимум endLine не упадёт выше строки блока.
    int first = low;
    while (first > 0 && m_diagnosticMaxEnd.at(first - 1) >= blockNumber)
        --first;
    // Вперёд: порядок наложения подчёркиваний прежний (последний побеждает).
    for (int index = first; index < low; ++index) {
        const DiagnosticSpan &span = m_diagnostics.at(index);
        if (span.endLine < blockNumber)
            continue;
        // Хвост строки-начала и голова строки-конца обрезаются по колонкам,
        // средние строки диапазона подчёркиваются целиком.
        int start = (span.line == blockNumber) ? span.character : 0;
        int end = (span.endLine == blockNumber) ? span.endCharacter : textLength;
        start = qBound(0, start, textLength);
        end = qBound(0, end, textLength);
        if (end <= start) {
            // Пустой диапазон (сервер указал точку, а не слово) — подчёркиваем
            // соседний символ, иначе ошибка была бы невидимой.
            if (textLength == 0)
                continue;
            start = qBound(0, start, textLength - 1);
            end = start + 1;
        }

        // Режем диапазон по краям уже покрашенных участков: между соседними
        // границами набор накрывающих форматов не меняется, значит и цвет
        // постоянен — его достаточно вычислить один раз на кусок.
        QVector<int> cuts;
        cuts.reserve(2 + applied.size() * 2);
        cuts.append(start);
        cuts.append(end);
        for (const QTextLayout::FormatRange &range : applied) {
            const int rangeEnd = range.start + range.length;
            if (range.start > start && range.start < end)
                cuts.append(range.start);
            if (rangeEnd > start && rangeEnd < end)
                cuts.append(rangeEnd);
        }
        std::sort(cuts.begin(), cuts.end());
        cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());

        for (int c = 0; c + 1 < cuts.size(); ++c) {
            const int from = cuts.at(c);
            const int to = cuts.at(c + 1);
            if (to <= from)
                continue;
            // Цвет — как его нарисует QTextLayout: свойства более позднего
            // диапазона перекрывают ранние (иначе подчёркивание убьёт цвет
            // букв, так как перекрывающий setFormat заменяет, а не сливает).
            QTextCharFormat format;
            for (const QTextLayout::FormatRange &range : applied) {
                if (range.start <= from && from < range.start + range.length)
                    format.merge(range.format);
            }
            format.setUnderlineStyle(QTextCharFormat::WaveUnderline);
            format.setUnderlineColor(diagnosticColor(span.severity));
            setFormat(from, to - from, format);
        }
    }
}

void CppHighlighter::setDiagnostics(const QVector<DiagnosticSpan> &spans)
{
    // Строки, подсвеченные раньше и не попавшие в новый набор, тоже нужно
    // пересчитать: иначе волна от старой ошибки останется на экране.
    QSet<int> lines;
    const auto collect = [&lines](const QVector<DiagnosticSpan> &list) {
        for (const DiagnosticSpan &span : list) {
            const int last = qMax(span.line, span.endLine);
            for (int line = span.line; line <= last; ++line)
                lines.insert(line);
        }
    };
    collect(m_diagnostics);

    m_diagnostics = spans;
    std::stable_sort(m_diagnostics.begin(), m_diagnostics.end(),
                     [](const DiagnosticSpan &left, const DiagnosticSpan &right) {
                         if (left.line != right.line)
                             return left.line < right.line;
                         return left.character < right.character;
                     });
    m_diagnosticLastLine = -1;
    m_diagnosticMaxEnd.resize(m_diagnostics.size());
    int maxEnd = -1;
    for (int i = 0; i < m_diagnostics.size(); ++i) {
        const DiagnosticSpan &span = m_diagnostics.at(i);
        m_diagnosticLastLine = qMax(m_diagnosticLastLine, qMax(span.line, span.endLine));
        maxEnd = qMax(maxEnd, span.endLine);
        m_diagnosticMaxEnd[i] = maxEnd;
    }
    collect(m_diagnostics);

    QTextDocument *doc = document();
    if (!doc)
        return;
    // Диагностика на пол-файла: звать rehighlightBlock на каждую строку дороже,
    // чем пересчитать документ один раз.
    if (lines.size() > doc->blockCount()) {
        rehighlight();
        return;
    }
    for (const int line : std::as_const(lines)) {
        const QTextBlock block = doc->findBlockByNumber(line);
        if (block.isValid())
            rehighlightBlock(block);
    }
}

void CppHighlighter::clearDiagnostics()
{
    if (m_diagnostics.isEmpty())
        return;
    setDiagnostics({});
}
