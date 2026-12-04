// CppHighlighter — подсветка синтаксиса C/C++ поверх QTextDocument.
// Первый инкремент: набор правил QSyntaxHighlighter. Позже заменяется
// на инкрементальный tree-sitter без изменения внешнего API.
#pragma once

#include <QRegularExpression>
#include <QSyntaxHighlighter>
#include <QString>
#include <QTextCharFormat>
#include <QTextLayout>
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

    // Слой диагностики от языкового сервера (publishDiagnostics): диапазон
    // целиком по LSP-координатам (строки и колонки с нуля) и важность.
    // Рисуется волнистым подчёркиванием цвета важности — цвет букв не трогаем,
    // чтобы не затирать подсветку синтаксиса и семантический слой.
    struct DiagnosticSpan
    {
        int line = 0;
        int character = 0;
        int endLine = 0;
        int endCharacter = 0;
        int severity = 3;
    };

    void setDiagnostics(const QVector<DiagnosticSpan> &spans);
    void clearDiagnostics();
    bool hasDiagnostics() const { return !m_diagnostics.isEmpty(); }

protected:
    void highlightBlock(const QString &text) override;

private:
    // Пересечение диапазонов диагностики со строкой блока — волнистое
    // подчёркивание. Нужны len строки (LSP-колонки могут вылезать за её конец)
    // и уже применённые в блоке форматы: из них берётся цвет букв, чтобы
    // подчёркивание его не стёрло.
    void applyDiagnostics(int textLength, const QVector<QTextLayout::FormatRange> &applied);

    struct Rule
    {
        QRegularExpression pattern;
        QTextCharFormat format;
    };

    QVector<Rule> m_rules;
    // Токены сервера, отсортированные по строке и колонке: highlightBlock
    // берёт из них только свою строку (двоичный поиск).
    QVector<SemanticToken> m_semantic;
    // Диагностика, отсортированная по начальной строке. Многострочные диапазоны
    // не дают двоичного поиска: highlightBlock отбирает те, что накрывают его
    // строку, и обрывает перебор на первой записи ниже (m_diagnosticLastLine —
    // быстрый отказ для блоков после последней диагностики).
    QVector<DiagnosticSpan> m_diagnostics;
    int m_diagnosticLastLine = -1;
    QTextCharFormat m_commentFormat;
    QTextCharFormat m_preprocessorFormat;
    QTextCharFormat m_stringFormat;
};
