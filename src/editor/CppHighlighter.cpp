#include "editor/CppHighlighter.h"

#include <QHash>
#include <QSet>
#include <QTextBlock>
#include <QTextDocument>

#include <algorithm>
#include <utility>

namespace
{
QTextCharFormat makeFormat(const QColor &color, bool bold = false, bool italic = false)
{
    QTextCharFormat fmt;
    fmt.setForeground(color);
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
        {QStringLiteral("keyword"), makeFormat(QColor(QStringLiteral("#569cd6")), true)},
        {QStringLiteral("modifier"), makeFormat(QColor(QStringLiteral("#569cd6")), true)},
        {QStringLiteral("type"), makeFormat(QColor(QStringLiteral("#4ec9b0")))},
        {QStringLiteral("class"), makeFormat(QColor(QStringLiteral("#4ec9b0")))},
        {QStringLiteral("struct"), makeFormat(QColor(QStringLiteral("#4ec9b0")))},
        {QStringLiteral("enum"), makeFormat(QColor(QStringLiteral("#4ec9b0")))},
        {QStringLiteral("interface"), makeFormat(QColor(QStringLiteral("#4ec9b0")))},
        {QStringLiteral("namespace"), makeFormat(QColor(QStringLiteral("#4ec9b0")))},
        {QStringLiteral("typeParameter"), makeFormat(QColor(QStringLiteral("#4ec9b0")))},
        {QStringLiteral("function"), makeFormat(QColor(QStringLiteral("#dcdcaa")))},
        {QStringLiteral("method"), makeFormat(QColor(QStringLiteral("#dcdcaa")))},
        {QStringLiteral("variable"), makeFormat(QColor(QStringLiteral("#9cdcfe")))},
        {QStringLiteral("parameter"), makeFormat(QColor(QStringLiteral("#9cdcfe")))},
        {QStringLiteral("property"), makeFormat(QColor(QStringLiteral("#9cdcfe")))},
        {QStringLiteral("enumMember"), makeFormat(QColor(QStringLiteral("#9cdcfe")))},
        {QStringLiteral("event"), makeFormat(QColor(QStringLiteral("#9cdcfe")))},
        {QStringLiteral("number"), makeFormat(QColor(QStringLiteral("#b5cea8")))},
        {QStringLiteral("string"), makeFormat(QColor(QStringLiteral("#ce9178")))},
        {QStringLiteral("regexp"), makeFormat(QColor(QStringLiteral("#ce9178")))},
        {QStringLiteral("comment"),
         makeFormat(QColor(QStringLiteral("#6a9955")), false, true)},
        {QStringLiteral("macro"), makeFormat(QColor(QStringLiteral("#c586c0")))},
        {QStringLiteral("decorator"), makeFormat(QColor(QStringLiteral("#c586c0")))},
        {QStringLiteral("operator"), makeFormat(QColor(QStringLiteral("#d4d4d4")))},
    };
    const auto it = formats.constFind(type);
    if (it == formats.constEnd())
        return false;
    *format = it.value();
    return true;
}

// Цвет волны по важности LSP: ошибка, предупреждение, всё остальное —
// информация и подсказка. Оттенки те же, что у панели «Проблемы».
QColor diagnosticColor(int severity)
{
    switch (severity) {
    case 1:
        return QColor(QStringLiteral("#f14c4c"));
    case 2:
        return QColor(QStringLiteral("#cca700"));
    default:
        return QColor(QStringLiteral("#3794ff"));
    }
}
} // namespace

CppHighlighter::CppHighlighter(QTextDocument *parent)
    : QSyntaxHighlighter(parent)
{
    const QColor keywordColor(QStringLiteral("#569cd6"));
    const QColor typeColor(QStringLiteral("#4ec9b0"));
    const QColor stringColor(QStringLiteral("#ce9178"));
    const QColor numberColor(QStringLiteral("#b5cea8"));
    const QColor functionColor(QStringLiteral("#dcdcaa"));

    m_commentFormat = makeFormat(QColor(QStringLiteral("#6a9955")), false, true);
    m_preprocessorFormat = makeFormat(QColor(QStringLiteral("#c586c0")));

    const QStringList keywords = {
        QStringLiteral("alignas"), QStringLiteral("alignof"), QStringLiteral("auto"),
        QStringLiteral("bool"), QStringLiteral("break"), QStringLiteral("case"),
        QStringLiteral("catch"), QStringLiteral("char"), QStringLiteral("class"),
        QStringLiteral("const"), QStringLiteral("consteval"), QStringLiteral("constexpr"),
        QStringLiteral("constinit"), QStringLiteral("continue"), QStringLiteral("co_await"),
        QStringLiteral("co_return"), QStringLiteral("co_yield"), QStringLiteral("decltype"),
        QStringLiteral("default"), QStringLiteral("delete"), QStringLiteral("do"),
        QStringLiteral("double"), QStringLiteral("else"), QStringLiteral("enum"),
        QStringLiteral("explicit"), QStringLiteral("export"), QStringLiteral("extern"),
        QStringLiteral("false"), QStringLiteral("float"), QStringLiteral("for"),
        QStringLiteral("friend"), QStringLiteral("goto"), QStringLiteral("if"),
        QStringLiteral("inline"), QStringLiteral("int"), QStringLiteral("long"),
        QStringLiteral("mutable"), QStringLiteral("namespace"), QStringLiteral("new"),
        QStringLiteral("noexcept"), QStringLiteral("nullptr"), QStringLiteral("operator"),
        QStringLiteral("private"), QStringLiteral("protected"), QStringLiteral("public"),
        QStringLiteral("register"), QStringLiteral("return"), QStringLiteral("short"),
        QStringLiteral("signed"), QStringLiteral("sizeof"), QStringLiteral("static"),
        QStringLiteral("static_assert"), QStringLiteral("static_cast"), QStringLiteral("struct"),
        QStringLiteral("switch"), QStringLiteral("template"), QStringLiteral("this"),
        QStringLiteral("thread_local"), QStringLiteral("throw"), QStringLiteral("true"),
        QStringLiteral("try"), QStringLiteral("typedef"), QStringLiteral("typeid"),
        QStringLiteral("typename"), QStringLiteral("union"), QStringLiteral("unsigned"),
        QStringLiteral("using"), QStringLiteral("virtual"), QStringLiteral("void"),
        QStringLiteral("volatile"), QStringLiteral("wchar_t"), QStringLiteral("while"),
    };
    const QTextCharFormat keywordFormat = makeFormat(keywordColor, true);
    for (const QString &kw : keywords) {
        m_rules.append({QRegularExpression(QStringLiteral("\\b%1\\b").arg(kw)), keywordFormat});
    }

    // Типы Qt и стандартной библиотеки — эвристика по «заглавной» первой букве
    // вынесена в отдельное правило ниже, здесь явные частые типы.
    const QStringList types = {
        QStringLiteral("size_t"), QStringLiteral("int8_t"), QStringLiteral("int16_t"),
        QStringLiteral("int32_t"), QStringLiteral("int64_t"), QStringLiteral("uint8_t"),
        QStringLiteral("uint16_t"), QStringLiteral("uint32_t"), QStringLiteral("uint64_t"),
        QStringLiteral("string"), QStringLiteral("vector"), QStringLiteral("map"),
        QStringLiteral("set"), QStringLiteral("shared_ptr"), QStringLiteral("unique_ptr"),
    };
    const QTextCharFormat typeFormat = makeFormat(typeColor);
    for (const QString &t : types) {
        m_rules.append({QRegularExpression(QStringLiteral("\\b%1\\b").arg(t)), typeFormat});
    }

    m_rules.append({QRegularExpression(QStringLiteral("\\b[0-9]+(?:\\.[0-9]+)?[fFuUlL]*\\b")),
                    makeFormat(numberColor)});
    m_rules.append({QRegularExpression(QStringLiteral("\\b[A-Za-z_]\\w*(?=\\s*\\()")),
                    makeFormat(functionColor)});
    // Строки и символьные литералы разбирает highlightBlock целиком — иначе
    // правила не отличают кавычки внутри комментариев и наоборот.
    m_stringFormat = makeFormat(stringColor);
}

void CppHighlighter::highlightBlock(const QString &text)
{
    constexpr int StateInBlockComment = 1;

    setCurrentBlockState(0);

    const int len = text.length();
    // Участки, занятые литералами и комментариями: правила слов к ним не применяем.
    QVector<QPair<int, int>> protectedRanges;
    // Что уже покрашено в этом блоке — в порядке применения. QSyntaxHighlighter
    // форматы не сливает: перекрывающий setFormat заменяет цвет участка
    // целиком (последний побеждает). Диагностике нужен выигравший цвет — иначе
    // подчёркивание стёрло бы цвет букв.
    QVector<QTextLayout::FormatRange> applied;
    const auto putFormat = [this, &applied](int start, int count, const QTextCharFormat &format) {
        if (count <= 0)
            return;
        setFormat(start, count, format);
        applied.append(QTextLayout::FormatRange{start, count, format});
    };
    int i = 0;

    // Продолжение блочного комментария с предыдущей строки.
    if (previousBlockState() == StateInBlockComment) {
        const int end = text.indexOf(QStringLiteral("*/"));
        if (end < 0) {
            putFormat(0, len, m_commentFormat);
            setCurrentBlockState(StateInBlockComment);
            applyDiagnostics(len, applied);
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

    for (const Rule &rule : m_rules) {
        auto it = rule.pattern.globalMatch(text);
        while (it.hasNext()) {
            const auto match = it.next();
            const int start = match.capturedStart();
            const int end = start + match.capturedLength();
            bool overlaps = false;
            for (const auto &range : protectedRanges) {
                if (start < range.second && range.first < end) {
                    overlaps = true;
                    break;
                }
            }
            if (!overlaps)
                putFormat(start, end - start, rule.format);
        }
    }

    // Семантический слой — последним из цветов: он уточняет то, что правила
    // угадали по форме (тип переменной, объявление против использования).
    if (!m_semantic.isEmpty()) {
        const int blockNumber = currentBlock().blockNumber();
        auto token = std::lower_bound(m_semantic.cbegin(), m_semantic.cend(), blockNumber,
                                      [](const SemanticToken &value, int line) {
                                          return value.line < line;
                                      });
        for (; token != m_semantic.cend() && token->line == blockNumber; ++token) {
            const int start = qBound(0, token->character, len);
            const int count = qMin(token->length, len - start);
            if (count <= 0)
                continue;
            QTextCharFormat format;
            if (semanticFormat(token->type, &format))
                putFormat(start, count, format);
        }
    }

    // Диагностика — совсем последней: цвет для неё берём из уже покрашенного,
    // чтобы волна не стёрла подсветку.
    applyDiagnostics(len, applied);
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

void CppHighlighter::applyDiagnostics(int textLength,
                                      const QVector<QTextLayout::FormatRange> &applied)
{
    if (m_diagnostics.isEmpty())
        return;
    const int blockNumber = currentBlock().blockNumber();
    // Все диагностики кончились выше — дальше по документу делать нечего.
    if (blockNumber > m_diagnosticLastLine)
        return;

    for (const DiagnosticSpan &span : std::as_const(m_diagnostics)) {
        // Записи отсортированы по началу: дошли до следующей строки — выходим.
        if (span.line > blockNumber)
            break;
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
    for (const DiagnosticSpan &span : std::as_const(m_diagnostics))
        m_diagnosticLastLine = qMax(m_diagnosticLastLine, qMax(span.line, span.endLine));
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
