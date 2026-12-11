#include "editor/DocumentEdits.h"

#include <QTextCursor>
#include <QTextDocument>
#include <QVariantMap>
#include <QVector>

#include <algorithm>

namespace {

// Смещение в тексте по координатам LSP: строка и колонка с нуля. -1 — строка
// за концом текста, такой правке верить нельзя (координаты посчитаны по
// другому тексту).
//
// Колонка за концом строки — не ошибка: сервер вправе прислать «до конца
// строки» числом побольше длины (так делает qmlls с kLineEndCharacter), и
// такая правка означает конец строки, а не отказ.
int offsetAt(const QString &text, int line, int character)
{
    if (line < 0 || character < 0)
        return -1;
    int offset = 0;
    for (int current = 0; current < line; ++current) {
        const int newline = text.indexOf(QLatin1Char('\n'), offset);
        if (newline < 0)
            return -1;
        offset = newline + 1;
    }
    const int newline = text.indexOf(QLatin1Char('\n'), offset);
    const int lineEnd = newline < 0 ? text.size() : newline;
    return qMin(offset + character, lineEnd);
}

} // namespace

bool applyLspEditsToBuffer(QTextDocument *document, const QVariantList &edits, QString *error)
{
    if (!document)
        return false;
    // Пустой список — серверу менять нечего: это не ошибка, файл уже выровнен.
    if (edits.isEmpty())
        return true;

    struct Replacement
    {
        int from = 0;
        int to = 0;
        QString text;
    };

    const QString text = document->toPlainText();
    QVector<Replacement> replacements;
    replacements.reserve(edits.size());
    for (const QVariant &value : edits) {
        const QVariantMap edit = value.toMap();
        const int line = edit.value(QStringLiteral("line")).toInt();
        const int from = offsetAt(text, line, edit.value(QStringLiteral("character")).toInt());
        const int to = offsetAt(text, edit.value(QStringLiteral("endLine")).toInt(),
                                edit.value(QStringLiteral("endCharacter")).toInt());
        if (from < 0 || to < 0 || to < from) {
            if (error)
                *error = QStringLiteral("правка за границами текста (строка %1)").arg(line + 1);
            return false;
        }
        replacements.append({from, to, edit.value(QStringLiteral("newText")).toString()});
    }

    std::sort(replacements.begin(), replacements.end(),
              [](const Replacement &left, const Replacement &right) {
                  return left.from < right.from;
              });
    for (int i = 1; i < replacements.size(); ++i) {
        if (replacements.at(i).from < replacements.at(i - 1).to) {
            if (error)
                *error = QStringLiteral("правки перекрываются");
            return false;
        }
    }

    // С конца: иначе первая же замена сдвинула бы все следующие. Один
    // editBlock — один шаг отмены на все правки сразу.
    QTextCursor cursor(document);
    cursor.beginEditBlock();
    for (int i = replacements.size() - 1; i >= 0; --i) {
        const Replacement &item = replacements.at(i);
        cursor.setPosition(item.from);
        cursor.setPosition(item.to, QTextCursor::KeepAnchor);
        cursor.insertText(item.text);
    }
    cursor.endEditBlock();
    return true;
}
