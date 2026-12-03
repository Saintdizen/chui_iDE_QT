#include "editor/CppHighlighter.h"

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
    int i = 0;

    // Продолжение блочного комментария с предыдущей строки.
    if (previousBlockState() == StateInBlockComment) {
        const int end = text.indexOf(QStringLiteral("*/"));
        if (end < 0) {
            setFormat(0, len, m_commentFormat);
            setCurrentBlockState(StateInBlockComment);
            return;
        }
        setFormat(0, end + 2, m_commentFormat);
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
            setFormat(i, j - i, m_stringFormat);
            protectedRanges.append(qMakePair(i, j));
            i = j;
            continue;
        }

        if (c == QLatin1Char('/') && i + 1 < len) {
            if (text.at(i + 1) == QLatin1Char('/')) {
                setFormat(i, len - i, m_commentFormat);
                protectedRanges.append(qMakePair(i, len));
                break;
            }
            if (text.at(i + 1) == QLatin1Char('*')) {
                const int end = text.indexOf(QStringLiteral("*/"), i + 2);
                if (end < 0) {
                    setFormat(i, len - i, m_commentFormat);
                    protectedRanges.append(qMakePair(i, len));
                    setCurrentBlockState(StateInBlockComment);
                    break;
                }
                setFormat(i, end + 2 - i, m_commentFormat);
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
                setFormat(i, len - i, m_preprocessorFormat);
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
                setFormat(start, end - start, rule.format);
        }
    }
}
