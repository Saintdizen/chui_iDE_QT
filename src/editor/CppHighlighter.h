// CppHighlighter — подсветка синтаксиса C/C++ поверх QTextDocument.
// Первый инкремент: набор правил QSyntaxHighlighter. Позже заменяется
// на инкрементальный tree-sitter без изменения внешнего API.
#pragma once

#include <QRegularExpression>
#include <QSyntaxHighlighter>
#include <QString>
#include <QTextCharFormat>
#include <QVector>


class CppHighlighter : public QSyntaxHighlighter
{
    Q_OBJECT

public:
    explicit CppHighlighter(QTextDocument *parent = nullptr);

    // Семантический слой от языкового сервера (textDocument/semanticTokens):
    // диапазон в координатах строки документа (с нуля, как в LSP) и имя типа
    // токена из легенды сервера. Наложение идёт поверх правил — последний
    // setFormat в блоке побеждает, поэтому подсветка по регексам остаётся
    // фоном, а переменные/функции/типы уточняет сервер.
    struct SemanticToken
    {
        int line = 0;
        int character = 0;
        int length = 0;
        QString type;
    };

    // Пересчитываются только строки, которые были или стали подсвеченными:
    // сервер присылает токены после каждой паузы в наборе, и полный
    // rehighlight() на каждую порцию был бы лишней работой.
    void setSemanticTokens(const QVector<SemanticToken> &tokens);
    void clearSemanticTokens();
    bool hasSemanticTokens() const { return !m_semantic.isEmpty(); }

protected:
    void highlightBlock(const QString &text) override;

private:
    struct Rule
    {
        QRegularExpression pattern;
        QTextCharFormat format;
    };

    QVector<Rule> m_rules;
    // Токены сервера, отсортированные по строке и колонке: highlightBlock
    // берёт из них только свою строку (двоичный поиск).
    QVector<SemanticToken> m_semantic;
    QTextCharFormat m_commentFormat;
    QTextCharFormat m_preprocessorFormat;
    QTextCharFormat m_stringFormat;
};
