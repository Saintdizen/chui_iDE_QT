// CppHighlighter — подсветка синтаксиса C/C++ поверх QTextDocument.
//
// Слоёв три, снизу вверх:
//  * базовый — роли слов: либо из дерева разбора tree-sitter (Ast::tokens),
//    либо, если грамматики для языка нет, один проход по строке с
//    классификацией слов по словарю и одним регексом для чисел;
//  * семантический — textDocument/semanticTokens языкового сервера: он уточняет
//    то, что разбор знает только по форме (тип переменной);
//  * диагностика — волнистое подчёркивание, цвет букв не трогает.
// Последний setFormat в блоке побеждает, поэтому слои ложатся именно в таком
// порядке. Прежние методы не тронуты: слой AST добавляется рядом с правилами.
#pragma once

#include "ast/AstTokens.h"

#include <QHash>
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

    // Базовый слой по дереву разбора (Ast::tokens). Пока слой включён,
    // правила-регексы не применяются: роли слов известны точно, а два
    // источника базового цвета спорили бы за одни и те же буквы.
    // Пустой список — тоже включённый слой: в файле просто нет слов.
    void setAstTokens(const QVector<Ast::Token> &tokens);
    void clearAstTokens();
    bool astActive() const { return m_astActive; }

    // Где стоит позиция документа (смещение от начала QTextDocument): в
    // строке/комментарии или в коде. Смотрится по уже наложенным форматам
    // блока (их посчитал highlightBlock — второй покраски нет). Нужно
    // автозакрытию пар: в строке и комментарии скобка — текст, и пару там не
    // ставят (editor.autoClosingBrackets = languageDefined).
    enum class Lexeme { Code, String, Comment };
    Lexeme lexemeAt(int position) const;

protected:
    void highlightBlock(const QString &text) override;

private:
    // Покрасить участок и запомнить его: диагностике нужен выигравший цвет.
    void putFormat(int start, int count, const QTextCharFormat &format,
                   QVector<QTextLayout::FormatRange> *applied);
    // Базовый слой: либо токены дерева разбора, либо правила-регексы.
    void applyAstTokens(int textLength, QVector<QTextLayout::FormatRange> *applied);
    void applyRules(const QString &text, QVector<QTextLayout::FormatRange> *applied);
    // Пересечение диапазонов диагностики со строкой блока — волнистое
    // подчёркивание. Нужны len строки (LSP-колонки могут вылезать за её конец)
    // и уже применённые в блоке форматы: из них берётся цвет букв, чтобы
    // подчёркивание его не стёрло.
    void applyDiagnostics(int textLength, const QVector<QTextLayout::FormatRange> &applied);

    // Словарь базового слоя: ключевые слова и известные типы. Раньше на каждое
    // слово словаря было своё QRegularExpression, и на строку приходилось ~80
    // проходов движка; теперь слово ищется одним сравнением в хеше.
    QHash<QString, QTextCharFormat> m_words;
    // Вызов функции узнаётся по '(' после слова; число — единственное, что
    // остаётся регулярным выражением (там важна граница слова и суффикс).
    QTextCharFormat m_functionFormat;
    QTextCharFormat m_numberFormat;
    QRegularExpression m_numberRule;
    // Токены дерева разбора, отсортированные по строке и колонке (тот же
    // двоичный поиск, что и у семантических). m_astActive отделён от пустоты
    // списка: пустой список — это «язык разобран, ролей нет», и тогда правила
    // тоже молчат.
    QVector<Ast::Token> m_ast;
    bool m_astActive = false;
    // Токены сервера, отсортированные по строке и колонке: highlightBlock
    // берёт из них только свою строку (двоичный поиск).
    QVector<SemanticToken> m_semantic;
    // Диагностика, отсортированная по начальной строке. Многострочные диапазоны
    // не дают обычного двоичного поиска, поэтому рядом лежит префикс-максимум
    // endLine: по нему видно, до какой записи назад диапазоны ещё накрывают
    // строку блока, и перебор не начинается с нуля на каждый блок.
    QVector<DiagnosticSpan> m_diagnostics;
    QVector<int> m_diagnosticMaxEnd;
    int m_diagnosticLastLine = -1;
    QTextCharFormat m_commentFormat;
    QTextCharFormat m_preprocessorFormat;
    QTextCharFormat m_stringFormat;
};
