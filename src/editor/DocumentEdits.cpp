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
int offsetAt(const QString &text, const QVector<int> &lineStarts, int line, int character)
{
    if (line < 0 || character < 0 || line >= lineStarts.size())
        return -1;
    const int offset = lineStarts.at(line);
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
    // Начала строк — одним проходом: правок у форматирования бывает сотня, и
    // искать строку с начала текста на каждую значит O(правок × строк).
    QVector<int> lineStarts;
    lineStarts.append(0);
    for (int at = text.indexOf(QLatin1Char('\n')); at >= 0;
         at = text.indexOf(QLatin1Char('\n'), at + 1)) {
        lineStarts.append(at + 1);
    }
    QVector<Replacement> replacements;
    replacements.reserve(edits.size());
    for (const QVariant &value : edits) {
        const QVariantMap edit = value.toMap();
        const int line = edit.value(QStringLiteral("line")).toInt();
        const int from =
            offsetAt(text, lineStarts, line, edit.value(QStringLiteral("character")).toInt());
        const int to = offsetAt(text, lineStarts, edit.value(QStringLiteral("endLine")).toInt(),
                                edit.value(QStringLiteral("endCharacter")).toInt());
        if (from < 0 || to < 0 || to < from) {
            if (error)
                *error = QStringLiteral("правка за границами текста (строка %1)").arg(line + 1);
            return false;
        }
        replacements.append({from, to, edit.value(QStringLiteral("newText")).toString()});
    }

    // stable_sort и сравнение по паре (from, to): две вставки в одну точку
    // остаются в том порядке, в каком их прислал сервер, иначе текст после них
    // «переезжает» (сортировка по одному from его не определяет).
    std::stable_sort(replacements.begin(), replacements.end(),
                     [](const Replacement &left, const Replacement &right) {
                         return left.from != right.from ? left.from < right.from
                                                        : left.to < right.to;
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
