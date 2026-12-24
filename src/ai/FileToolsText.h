#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

// Текстовые помощники файловых инструментов: переводы строк, отступ, байтовый
// бюджет вывода и перевод LSP-позиции в индекс QString. Чистые функции без
// состояния — вынесены из FileTools.cpp, чтобы юнит не разрастался, а правила
// среза и позиций можно было проверить отдельно.

namespace FileTools::text {

QString toLf(const QString &text);
int indentWidth(const QString &line);
bool startsWithOneOf(const QString &text, const QStringList &prefixes);
void normalizeEol(QString *text);

// Начала строк одним проходом: правок сервера бывает сотня (формат всего
// файла), и искать строку с начала текста на каждую — это O(правок × файл).
QVector<int> lineStartsOf(const QString &text);

// Смещение LSP-позиции (строка и колонка с нуля) в индекс QString. character
// в LSP считается в единицах UTF-16 — как и QString, поэтому это просто счёт
// до конца строки. -1 — позиция за пределами текста (колонка за концом строки
// тоже -1: это ошибка в ответе сервера).
int offsetAtLspPosition(const QString &text, const QVector<int> &lineStarts, int line,
                        int character);

// Граница среза по байтовому бюджету UTF-8; суррогатную пару не разрывает.
int cutByBytes(const QString &text, int limit);

} // namespace FileTools::text
