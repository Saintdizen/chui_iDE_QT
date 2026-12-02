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
    // Строки и символьные литералы.
    m_rules.append({QRegularExpression(QStringLiteral("\"(?:[^\"\\\\]|\\\\.)*\"")),
                    makeFormat(stringColor)});
    m_rules.append({QRegularExpression(QStringLiteral("'(?:[^'\\\\]|\\\\.)*'")),
                    makeFormat(stringColor)});
}

void CppHighlighter::highlightBlock(const QString &text)
{
    for (const Rule &rule : m_rules) {
        auto it = rule.pattern.globalMatch(text);
        while (it.hasNext()) {
            const auto match = it.next();
            setFormat(match.capturedStart(), match.capturedLength(), rule.format);
        }
    }

    // Директивы препроцессора — до конца строки (с учётом переноса).
    static const QRegularExpression preproc(QStringLiteral("^\\s*#\\s*\\w+"));
    auto pit = preproc.globalMatch(text);
    while (pit.hasNext()) {
        const auto m = pit.next();
        setFormat(m.capturedStart(), text.length() - m.capturedStart(), m_preprocessorFormat);
    }

    // Блочные комментарии /* ... */ с сохранением состояния между блоками.
    setCurrentBlockState(0);
    int startIndex = 0;
    if (previousBlockState() != 1)
        startIndex = text.indexOf(QStringLiteral("/*"));

    while (startIndex >= 0) {
        int endIndex = text.indexOf(QStringLiteral("*/"), startIndex);
        int commentLength = 0;
        if (endIndex < 0) {
            setCurrentBlockState(1);
            commentLength = text.length() - startIndex;
        } else {
            commentLength = endIndex - startIndex + 2;
        }
        setFormat(startIndex, commentLength, m_commentFormat);
        startIndex = text.indexOf(QStringLiteral("/*"), startIndex + commentLength);
    }

    // Однострочные комментарии.
    const int lineComment = text.indexOf(QStringLiteral("//"));
    if (lineComment >= 0)
        setFormat(lineComment, text.length() - lineComment, m_commentFormat);
}
