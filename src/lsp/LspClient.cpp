#include "lsp/LspClient.h"

#include "editor/EditorSettings.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QUrl>

#include <algorithm>

namespace {

// Типы токенов, которые клиент готов раскрасить. Список — обещание серверу:
// он присылает индексы своей легенды, а имена мы знаем из ответа initialize.
// Здесь только то, для чего у LspManager есть цвет; остальное приходит как есть
// и просто не подсвечивается.
const char *const kSemanticTokenTypes[] = {
    "namespace",    "type",        "class",      "enum",       "interface",
    "struct",       "typeParameter", "parameter", "variable",   "property",
    "enumMember",   "event",       "function",   "method",     "macro",
    "keyword",      "modifier",    "comment",    "string",     "number",
    "regexp",       "operator",    "decorator",
};

const char *const kSemanticTokenModifiers[] = {
    "declaration", "definition", "readonly", "static", "deprecated",
    "abstract",    "async",      "modification", "documentation", "defaultLibrary",
};

// Потолок одного сообщения LSP и заодно потолок буфера без законченного
// заголовка. Content-Length приходит от чужого процесса: без потолка сервер
// (или тот, кто отвечает вместо него) держит поток UI в вечном цикле, а
// память — в росте на любое число байт. Самые большие сообщения на практике —
// диагностика и semanticTokens на файл в мегабайт, так что 32 МБ — запас
// на порядок, а не граница возможного.
constexpr qsizetype kMaxMessageBytes = 32 * 1024 * 1024;

// contents у hover — либо строка, либо MarkedString {language, value}, либо
// MarkupContent {kind, value}, либо массив того и другого. В любом случае
// показываем текст: подсказка — это Text в QML, подсветки Markdown нет.
QString hoverTextFrom(const QJsonValue &contents)
{
    if (contents.isString())
        return contents.toString();
    if (contents.isObject()) {
        const QJsonObject object = contents.toObject();
        // У MarkedString и MarkupContent поле называется одинаково — value.
        return object.value(QStringLiteral("value")).toString();
    }
    if (contents.isArray()) {
        QStringList parts;
        const QJsonArray items = contents.toArray();
        for (const QJsonValue &item : items) {
            const QString part = hoverTextFrom(item);
            if (!part.isEmpty())
                parts.append(part);
        }
        return parts.join(QLatin1Char('\n'));
    }
    return {};
}

// Возможность сервера из initialize: bool, объект с опциями (у references,
// rename, signatureHelp это норма) или ничего. Клиенту важно только «есть
// ли», поэтому всё, кроме false и null, — «умеет».
bool providerEnabled(const QJsonValue &value)
{
    if (value.isBool())
        return value.toBool();
    return value.isObject() || value.isArray();
}

// Ответ на workspace/configuration по разделам, о которых у клиента есть
// мнение. Своих настроек у нас нет, но null — это не «дефолты»: серверы
// vscode-langservers-extracted берут из ответа и validate, и lint, и с null
// на `a { color: ; }` css-сервер отдаёт пустой список (снято зондом).
// Значения — дефолты VS Code, чей это сервер; чужие разделы (clangd, pylsp,
// qmlls) по-прежнему получают null.
QJsonValue configurationFor(const QString &section)
{
    if (section == QLatin1String("css") || section == QLatin1String("javascript"))
        return QJsonObject{{QStringLiteral("validate"), true}};
    if (section == QLatin1String("html")) {
        // Диагностика html-сервера — только про вложенные <style>/<script>,
        // и оба вида валидации у него по умолчанию выключены.
        QJsonObject validate;
        validate.insert(QStringLiteral("styles"), true);
        validate.insert(QStringLiteral("scripts"), true);
        QJsonObject settings;
        settings.insert(QStringLiteral("validate"), validate);
        return settings;
    }
    return QJsonValue(QJsonValue::Null);
}

// definition и references отдают Location, Location[] или LocationLink[]
// (а могут и null). Всё сводим к {path, line, character, endLine, endCharacter}:
// начало — куда перейти, конец — что именно выделено (references/rename).
// Разбор один на все методы: второго такого же быть не должно.
QVariantList locationsFrom(const QJsonValue &value)
{
    QVariantList locations;
    const auto addLocation = [&locations](const QJsonObject &location) {
        // Location: uri + range, LocationLink: targetUri + targetRange.
        QString uri = location.value(QStringLiteral("uri")).toString();
        QJsonObject range = location.value(QStringLiteral("range")).toObject();
        if (uri.isEmpty()) {
            uri = location.value(QStringLiteral("targetUri")).toString();
            range = location.value(QStringLiteral("targetRange")).toObject();
        }
        const QString path = QUrl(uri).toLocalFile();
        if (path.isEmpty())
            return;
        const QJsonObject start = range.value(QStringLiteral("start")).toObject();
        const QJsonObject end = range.value(QStringLiteral("end")).toObject();
        QVariantMap entry{
            {QStringLiteral("path"), path},
            {QStringLiteral("line"), start.value(QStringLiteral("line")).toInt()},
            {QStringLiteral("character"), start.value(QStringLiteral("character")).toInt()},
        };
        // Пустой диапазон (сервер прислал только start) остаётся без конца:
        // потребитель тогда работает с одной позицией, как раньше.
        if (!end.isEmpty()) {
            entry.insert(QStringLiteral("endLine"), end.value(QStringLiteral("line")).toInt());
            entry.insert(QStringLiteral("endCharacter"),
                         end.value(QStringLiteral("character")).toInt());
        }
        locations.append(entry);
    };

    if (value.isArray()) {
        const QJsonArray items = value.toArray();
        for (const QJsonValue &item : items) {
            if (item.isObject())
                addLocation(item.toObject());
        }
    } else if (value.isObject()) {
        addLocation(value.toObject());
    }
    return locations;
}

// Имена видов для CompletionItemKind: попап различает функции, переменные и
// типы цветом маркера, а числовой kind без таблицы ничего не говорит.
QString completionKindName(int kind)
{
    switch (kind) {
    case 2: return QStringLiteral("method");
    case 3: return QStringLiteral("function");
    case 4: return QStringLiteral("constructor");
    case 5: return QStringLiteral("field");
    case 6: return QStringLiteral("variable");
    case 7: return QStringLiteral("class");
    case 8: return QStringLiteral("interface");
    case 9: return QStringLiteral("module");
    case 10: return QStringLiteral("property");
    case 11: return QStringLiteral("unit");
    case 12: return QStringLiteral("value");
    case 13: return QStringLiteral("enum");
    case 14: return QStringLiteral("keyword");
    case 15: return QStringLiteral("snippet");
    case 16: return QStringLiteral("color");
    case 17: return QStringLiteral("file");
    case 18: return QStringLiteral("reference");
    case 19: return QStringLiteral("folder");
    case 20: return QStringLiteral("enumMember");
    case 21: return QStringLiteral("constant");
    case 22: return QStringLiteral("struct");
    case 23: return QStringLiteral("event");
    case 24: return QStringLiteral("operator");
    case 25: return QStringLiteral("typeParameter");
    default: return QStringLiteral("text");
    }
}

// Имена видов для SymbolKind — им пользуется иерархия вызовов (CallHierarchyItem
// устроен как SymbolInformation: name + kind). Таблица не та же, что у
// CompletionItemKind: номера в протоколе разные, и общая запутала бы оба места.
QString symbolKindName(int kind)
{
    switch (kind) {
    case 1: return QStringLiteral("file");
    case 2: return QStringLiteral("module");
    case 3: return QStringLiteral("namespace");
    case 4: return QStringLiteral("package");
    case 5: return QStringLiteral("class");
    case 6: return QStringLiteral("method");
    case 7: return QStringLiteral("property");
    case 8: return QStringLiteral("field");
    case 9: return QStringLiteral("constructor");
    case 10: return QStringLiteral("enum");
    case 11: return QStringLiteral("interface");
    case 12: return QStringLiteral("function");
    case 13: return QStringLiteral("variable");
    case 14: return QStringLiteral("constant");
    case 22: return QStringLiteral("struct");
    case 23: return QStringLiteral("event");
    case 24: return QStringLiteral("operator");
    case 25: return QStringLiteral("typeParameter");
    default: return QStringLiteral("symbol");
    }
}

// SymbolInformation[] или WorkspaceSymbol[] → {name, kindName, container, path,
// line, character}. У WorkspaceSymbol (3.17) location бывает и без диапазона:
// тогда остаётся только файл — так clangd отвечает на macro и namespace.
QVariantList symbolsFrom(const QJsonValue &value)
{
    QVariantList symbols;
    const QJsonArray items = value.toArray();
    for (const QJsonValue &entry : items) {
        const QJsonObject symbol = entry.toObject();
        const QString name = symbol.value(QStringLiteral("name")).toString();
        const QJsonObject location = symbol.value(QStringLiteral("location")).toObject();
        const QString uri = location.value(QStringLiteral("uri")).toString();
        if (name.isEmpty() || uri.isEmpty())
            continue;
        QVariantMap out;
        out.insert(QStringLiteral("name"), name);
        out.insert(QStringLiteral("kindName"),
                   symbolKindName(symbol.value(QStringLiteral("kind")).toInt()));
        const QString container = symbol.value(QStringLiteral("containerName")).toString();
        if (!container.isEmpty())
            out.insert(QStringLiteral("container"), container);
        out.insert(QStringLiteral("path"), QUrl(uri).toLocalFile());
        const QJsonObject start = location.value(QStringLiteral("range"))
                                      .toObject()
                                      .value(QStringLiteral("start"))
                                      .toObject();
        if (!start.isEmpty()) {
            out.insert(QStringLiteral("line"), start.value(QStringLiteral("line")).toInt());
            out.insert(QStringLiteral("character"),
                       start.value(QStringLiteral("character")).toInt());
        }
        symbols.append(out);
    }
    return symbols;
}

// Длина detail из DocumentSymbol: у clangd туда попадает сигнатура целиком,
// а карта файла должна оставаться картой, а не вторым чтением тела.
constexpr int kDocumentSymbolDetailLimit = 160;

// DocumentSymbol[] → плоский список {name, kindName, container, detail, depth,
// line, endLine, blockEndLine}. Дерево разворачивается в порядке появления
// (children идут после родителя), поэтому сортировать нечего — сервер и так
// отдаёт по местам. Встречается и плоский вариант SymbolInformation (location
// вместо range, containerName вместо parents) — он читается тем же проходом.
//
// line и blockEndLine — не одно и то же: line — строка имени (selectionRange,
// по ней палитра и агент ставят каретку), blockEndLine — конец всего
// объявления (range, вся функция с телом). Без второго крошки над полосой
// вкладок и закреплённая строка не знали бы, где кончается накрывающее
// объявление: у функции это была бы строка её имени.
void appendDocumentSymbols(const QJsonArray &level, const QString &container, int depth,
                           QVariantList *symbols)
{
    for (const QJsonValue &entry : level) {
        const QJsonObject symbol = entry.toObject();
        const QString name = symbol.value(QStringLiteral("name")).toString();
        if (name.isEmpty())
            continue;
        const QJsonObject location = symbol.value(QStringLiteral("location")).toObject();
        // selectionRange — где стоит само имя; range шире (вся функция с
        // телом), а агенту нужна строка со именем.
        QJsonObject range = symbol.value(QStringLiteral("selectionRange")).toObject();
        if (range.isEmpty())
            range = symbol.value(QStringLiteral("range")).toObject();
        if (range.isEmpty())
            range = location.value(QStringLiteral("range")).toObject();
        const QJsonObject start = range.value(QStringLiteral("start")).toObject();
        const QJsonObject end = range.value(QStringLiteral("end")).toObject();
        // Конец всего объявления: у сервера это отдельное поле range (у SymbolInformation
        // его нет — тогда остаётся уже выбранный диапазон).
        QJsonObject block = symbol.value(QStringLiteral("range")).toObject();
        if (block.isEmpty())
            block = range;

        QVariantMap out;
        out.insert(QStringLiteral("name"), name);
        out.insert(QStringLiteral("kindName"),
                   symbolKindName(symbol.value(QStringLiteral("kind")).toInt()));
        QString parent = container;
        const QString ownContainer = symbol.value(QStringLiteral("containerName")).toString();
        if (parent.isEmpty() && !ownContainer.isEmpty())
            parent = ownContainer;
        if (!parent.isEmpty())
            out.insert(QStringLiteral("container"), parent);
        QString detail = symbol.value(QStringLiteral("detail")).toString().simplified();
        if (!detail.isEmpty())
            out.insert(QStringLiteral("detail"), detail.left(kDocumentSymbolDetailLimit));
        out.insert(QStringLiteral("depth"), depth);
        out.insert(QStringLiteral("line"), start.value(QStringLiteral("line")).toInt());
        if (!end.isEmpty())
            out.insert(QStringLiteral("endLine"), end.value(QStringLiteral("line")).toInt());
        const QJsonObject blockEnd = block.value(QStringLiteral("end")).toObject();
        if (!blockEnd.isEmpty()) {
            out.insert(QStringLiteral("blockEndLine"),
                       blockEnd.value(QStringLiteral("line")).toInt());
        }
        symbols->append(out);

        const QJsonArray children = symbol.value(QStringLiteral("children")).toArray();
        if (!children.isEmpty()) {
            const QString nested = parent.isEmpty() ? name : parent + QStringLiteral("::") + name;
            appendDocumentSymbols(children, nested, depth + 1, symbols);
        }
    }
}

QVariantList documentSymbolsFrom(const QJsonValue &value)
{
    QVariantList symbols;
    appendDocumentSymbols(value.toArray(), QString(), 0, &symbols);
    return symbols;
}

// CallHierarchyItem → {name, kindName, detail, path, line, character}: путь и
// позиция — те же координаты, что у definition (строки и колонки с нуля),
// поэтому сводятся тем же правилом «uri + range.start».
QVariantMap callHierarchyItemFrom(const QJsonObject &item)
{
    QVariantMap out;
    out.insert(QStringLiteral("name"), item.value(QStringLiteral("name")).toString());
    out.insert(QStringLiteral("kindName"),
               symbolKindName(item.value(QStringLiteral("kind")).toInt()));
    const QString detail = item.value(QStringLiteral("detail")).toString();
    if (!detail.isEmpty())
        out.insert(QStringLiteral("detail"), detail);
    // selectionRange — где стоит само имя (range у части серверов шире: вся
    // функция с телом), а агенту нужна строка с именем.
    QJsonObject range = item.value(QStringLiteral("selectionRange")).toObject();
    if (range.isEmpty())
        range = item.value(QStringLiteral("range")).toObject();
    const QJsonObject start = range.value(QStringLiteral("start")).toObject();
    const QString path = QUrl(item.value(QStringLiteral("uri")).toString()).toLocalFile();
    if (!path.isEmpty())
        out.insert(QStringLiteral("path"), path);
    out.insert(QStringLiteral("line"), start.value(QStringLiteral("line")).toInt());
    out.insert(QStringLiteral("character"), start.value(QStringLiteral("character")).toInt());
    return out;
}

// Сниппет ($1, ${2:имя}, ${3|a,b|}, экранирование) вставлять в текст нельзя:
// в редакторе нет подстановки табуляторов, и в файл попали бы сами метки.
// Оставляем только то, что читается как обычный текст: имя из ${1:имя},
// первый вариант из ${1|a,b|}, остальное выбрасываем.
QString plainTextFromSnippet(const QString &snippet)
{
    QString plain;
    plain.reserve(snippet.size());
    for (int i = 0; i < snippet.size(); ++i) {
        const QChar c = snippet.at(i);
        if (c == QLatin1Char('\\') && i + 1 < snippet.size()) {
            plain.append(snippet.at(++i));
            continue;
        }
        if (c != QLatin1Char('$')) {
            plain.append(c);
            continue;
        }
        int j = i + 1;
        if (j < snippet.size() && snippet.at(j) == QLatin1Char('{')) {
            ++j;
            while (j < snippet.size() && snippet.at(j).isDigit())
                ++j;
            if (j < snippet.size() &&
                (snippet.at(j) == QLatin1Char(':') || snippet.at(j) == QLatin1Char('|'))) {
                const bool choose = snippet.at(j) == QLatin1Char('|');
                const QChar stop = choose ? QChar(QLatin1Char('|')) : QChar(QLatin1Char('}'));
                int k = j + 1;
                while (k < snippet.size() && snippet.at(k) != stop)
                    ++k;
                QString inner = snippet.mid(j + 1, k - j - 1);
                if (choose) {
                    const int comma = inner.indexOf(QLatin1Char(','));
                    if (comma >= 0)
                        inner = inner.left(comma);
                }
                plain.append(inner);
                // choose: закрывающая | и } — следующая итерация начнёт после них
                if (choose && k + 1 < snippet.size() && snippet.at(k + 1) == QLatin1Char('}'))
                    ++k;
                i = k;
                continue;
            }
        }
        // $1, $0 или неизвестная конструкция: цифры пропускаем, символ $ — тоже.
        while (j < snippet.size() && snippet.at(j).isDigit())
            ++j;
        i = j - 1;
    }
    return plain;
}

// Диапазон правки ({start, end}) → плоские координаты с нуля, как в остальном
// клиенте. Пустой результат — диапазона в ответе не было.
QVariantMap editFromRange(const QJsonValue &rangeValue, const QString &newText)
{
    const QJsonObject range = rangeValue.toObject();
    const QJsonObject start = range.value(QStringLiteral("start")).toObject();
    const QJsonObject end = range.value(QStringLiteral("end")).toObject();
    if (start.isEmpty() || end.isEmpty())
        return {};
    return {
        {QStringLiteral("line"), start.value(QStringLiteral("line")).toInt()},
        {QStringLiteral("character"), start.value(QStringLiteral("character")).toInt()},
        {QStringLiteral("endLine"), end.value(QStringLiteral("line")).toInt()},
        {QStringLiteral("endCharacter"), end.value(QStringLiteral("character")).toInt()},
        {QStringLiteral("newText"), newText},
    };
}

// textEdit у item — либо TextEdit {range, newText}, либо InsertReplaceEdit
// {insert, replace, newText}. Текст берём из самого textEdit: он главнее
// insertText (сервер может заменить другое слово), а fallbackText — на случай,
// если поля newText там нет.
QVariantMap itemEditFrom(const QJsonObject &item, const QString &fallbackText)
{
    const QJsonValue textEdit = item.value(QStringLiteral("textEdit"));
    if (!textEdit.isObject())
        return {};
    const QJsonObject object = textEdit.toObject();
    QString newText = object.value(QStringLiteral("newText")).toString();
    if (newText.isEmpty())
        newText = fallbackText;
    if (item.value(QStringLiteral("insertTextFormat")).toInt() == 2)
        newText = plainTextFromSnippet(newText);
    QVariantMap edit = editFromRange(object.value(QStringLiteral("range")), newText);
    if (edit.isEmpty())
        edit = editFromRange(object.value(QStringLiteral("replace")), newText);
    if (edit.isEmpty())
        edit = editFromRange(object.value(QStringLiteral("insert")), newText);
    return edit;
}

QVariantList additionalEditsFrom(const QJsonObject &item)
{
    QVariantList edits;
    const QJsonArray array = item.value(QStringLiteral("additionalTextEdits")).toArray();
    for (const QJsonValue &value : array) {
        const QJsonObject object = value.toObject();
        const QVariantMap edit = editFromRange(object.value(QStringLiteral("range")),
                                               object.value(QStringLiteral("newText")).toString());
        if (!edit.isEmpty())
            edits.append(edit);
    }
    return edits;
}

// result у completion — CompletionItem[], CompletionList {isIncomplete, items}
// или null. Собираем один список; порядок сервера держим по sortText, а при
// равных — по label: так список не прыгает от ответа к ответу.
QVariantList completionItemsFrom(const QJsonValue &value)
{
    QJsonArray items;
    if (value.isArray())
        items = value.toArray();
    else if (value.isObject())
        items = value.toObject().value(QStringLiteral("items")).toArray();

    QVariantList out;
    out.reserve(items.size());
    for (const QJsonValue &entry : items) {
        const QJsonObject item = entry.toObject();
        const QString label = item.value(QStringLiteral("label")).toString();
        if (label.isEmpty())
            continue;
        QString newText = item.value(QStringLiteral("insertText")).toString();
        if (newText.isEmpty())
            newText = label;
        // insertTextFormat: 2 — snippet. В редакторе табуляторов подстановки
        // нет, поэтому вставляем прочитанный текст.
        if (item.value(QStringLiteral("insertTextFormat")).toInt() == 2)
            newText = plainTextFromSnippet(newText);

        const int kind = item.value(QStringLiteral("kind")).toInt(1);
        QVariantMap result;
        result.insert(QStringLiteral("label"), label);
        result.insert(QStringLiteral("detail"), item.value(QStringLiteral("detail")).toString());
        result.insert(QStringLiteral("kind"), kind);
        result.insert(QStringLiteral("kindName"), completionKindName(kind));
        result.insert(QStringLiteral("sortText"),
                      item.value(QStringLiteral("sortText")).toString());
        result.insert(QStringLiteral("filterText"),
                      item.value(QStringLiteral("filterText")).toString());
        result.insert(QStringLiteral("newText"), newText);
        result.insert(QStringLiteral("edit"), itemEditFrom(item, newText));
        result.insert(QStringLiteral("additionalEdits"), additionalEditsFrom(item));
        out.append(result);
    }

    std::stable_sort(out.begin(), out.end(), [](const QVariant &left, const QVariant &right) {
        const QVariantMap l = left.toMap();
        const QVariantMap r = right.toMap();
        const QString ls = l.value(QStringLiteral("sortText")).toString();
        const QString rs = r.value(QStringLiteral("sortText")).toString();
        if (ls != rs) {
            if (ls.isEmpty())
                return false;
            if (rs.isEmpty())
                return true;
            return ls < rs;
        }
        return l.value(QStringLiteral("label"))
                   .toString()
                   .localeAwareCompare(r.value(QStringLiteral("label")).toString()) < 0;
    });
    return out;
}

// Сколько подсказок внутри кода отдаёт клиент. Потолок нужен не серверу, а
// QML: строка с сотней подсказок — это сотня Text поверх текста, и прокрутка
// начинает тормозить. Терять хвост честно: видимая часть обычно много меньше.
constexpr int kInlayHintLimit = 200;

// documentation у подписи, параметра и подсказки в коде — либо строка, либо
// MarkupContent {kind, value}. Нужен обычный текст: подсказки рисует Text без
// разбора Markdown.
QString markupTextFrom(const QJsonValue &value)
{
    if (value.isString())
        return value.toString();
    if (value.isObject())
        return value.toObject().value(QStringLiteral("value")).toString();
    return {};
}

// label параметра в SignatureHelp — либо строка, либо [start, end] в офсетах
// label подписи (так присылает clangd, чтобы клиент сам подсветил кусок).
QString parameterLabelFrom(const QJsonValue &value, const QString &signatureLabel)
{
    if (value.isString())
        return value.toString();
    if (value.isArray()) {
        const QJsonArray offsets = value.toArray();
        if (offsets.size() == 2) {
            const int begin = qBound(0, offsets.at(0).toInt(), signatureLabel.size());
            const int end = qBound(begin, offsets.at(1).toInt(), signatureLabel.size());
            return signatureLabel.mid(begin, end - begin);
        }
    }
    return {};
}

// SignatureHelp → {signatures:[{label, documentation, parameters:[{label,
// documentation}]}], activeSignature, activeParameter}. null — сервер ничего
// не сказал (каретка не в вызове), и тогда signatures пуст.
QVariantMap signatureHelpFrom(const QJsonValue &value)
{
    QVariantMap help;
    const QJsonObject object = value.toObject();
    const QJsonArray signatures = object.value(QStringLiteral("signatures")).toArray();
    QVariantList items;
    items.reserve(signatures.size());
    const int activeSignature = object.value(QStringLiteral("activeSignature")).toInt(0);
    int activeParameter = object.value(QStringLiteral("activeParameter")).toInt(0);
    for (int i = 0; i < signatures.size(); ++i) {
        const QJsonObject signature = signatures.at(i).toObject();
        const QString label = signature.value(QStringLiteral("label")).toString();
        QVariantList parameters;
        const QJsonArray rawParameters = signature.value(QStringLiteral("parameters")).toArray();
        parameters.reserve(rawParameters.size());
        for (const QJsonValue &entry : rawParameters) {
            const QJsonObject parameter = entry.toObject();
            parameters.append(QVariantMap{
                {QStringLiteral("label"),
                 parameterLabelFrom(parameter.value(QStringLiteral("label")), label)},
                {QStringLiteral("documentation"),
                 markupTextFrom(parameter.value(QStringLiteral("documentation")))},
            });
        }
        items.append(QVariantMap{
            {QStringLiteral("label"), label},
            {QStringLiteral("documentation"),
             markupTextFrom(signature.value(QStringLiteral("documentation")))},
            {QStringLiteral("parameters"), parameters},
        });
        // activeParameter бывает и на уровне подписи: значение активной
        // подписи главнее общего, иначе выбор остался бы от другой функции.
        if (i == activeSignature)
            activeParameter =
                signature.value(QStringLiteral("activeParameter")).toInt(activeParameter);
    }
    help.insert(QStringLiteral("signatures"), items);
    help.insert(QStringLiteral("activeSignature"),
                items.isEmpty() ? -1 : qBound(0, activeSignature, int(items.size()) - 1));
    help.insert(QStringLiteral("activeParameter"), activeParameter);
    return help;
}

// InlayHint[] → {line, character, label, kindName, paddingLeft, paddingRight}.
// label — строка или массив частей {value}; части склеиваем: выравненные
// подсказки состояний из кусков сервер шлёт редко, а терять текст нельзя.
QVariantList inlayHintsFrom(const QJsonValue &value)
{
    QVariantList out;
    const QJsonArray hints = value.toArray();
    out.reserve(qMin(hints.size(), kInlayHintLimit));
    for (const QJsonValue &entry : hints) {
        if (out.size() >= kInlayHintLimit)
            break;
        const QJsonObject hint = entry.toObject();
        const QJsonObject position = hint.value(QStringLiteral("position")).toObject();
        QString label;
        const QJsonValue rawLabel = hint.value(QStringLiteral("label"));
        if (rawLabel.isString()) {
            label = rawLabel.toString();
        } else if (rawLabel.isArray()) {
            for (const QJsonValue &part : rawLabel.toArray())
                label += part.toObject().value(QStringLiteral("value")).toString();
        }
        if (label.isEmpty() || position.isEmpty())
            continue;
        const int kind = hint.value(QStringLiteral("kind")).toInt(0);
        out.append(QVariantMap{
            {QStringLiteral("line"), position.value(QStringLiteral("line")).toInt()},
            {QStringLiteral("character"), position.value(QStringLiteral("character")).toInt()},
            {QStringLiteral("label"), label},
            // 1 — тип, 2 — параметр; 0 — сервер не сказал, читаем как тип.
            {QStringLiteral("kindName"),
             kind == 2 ? QStringLiteral("parameter") : QStringLiteral("type")},
            {QStringLiteral("paddingLeft"), hint.value(QStringLiteral("paddingLeft")).toBool()},
            {QStringLiteral("paddingRight"), hint.value(QStringLiteral("paddingRight")).toBool()},
        });
    }
    return out;
}

// TextEdit[] → [{line, character, endLine, endCharacter, newText}]. Общая
// разборка для WorkspaceEdit (changes, documentChanges) и для
// rangeFormatting: обе формы — один и тот же TextEdit.
QVariantList textEditsFrom(const QJsonArray &edits)
{
    QVariantList out;
    out.reserve(edits.size());
    for (const QJsonValue &entry : edits) {
        const QJsonObject textEdit = entry.toObject();
        const QJsonObject range = textEdit.value(QStringLiteral("range")).toObject();
        const QJsonObject start = range.value(QStringLiteral("start")).toObject();
        const QJsonObject end = range.value(QStringLiteral("end")).toObject();
        if (start.isEmpty() || end.isEmpty())
            continue;
        out.append(QVariantMap{
            {QStringLiteral("line"), start.value(QStringLiteral("line")).toInt()},
            {QStringLiteral("character"), start.value(QStringLiteral("character")).toInt()},
            {QStringLiteral("endLine"), end.value(QStringLiteral("line")).toInt()},
            {QStringLiteral("endCharacter"), end.value(QStringLiteral("character")).toInt()},
            {QStringLiteral("newText"), textEdit.value(QStringLiteral("newText")).toString()},
        });
    }
    return out;
}

// prepareRename → {available, line, character, endLine, endCharacter,
// placeholder, message}. Сервер вправе ответить null (переименовать нельзя),
// Range (без подсказки имени) или {range, placeholder}.
QVariantMap prepareRenameFrom(const QJsonValue &value)
{
    QVariantMap info;
    info.insert(QStringLiteral("available"), false);
    if (!value.isObject()) {
        info.insert(QStringLiteral("message"),
                    QStringLiteral("в этой позиции переименовать нельзя"));
        return info;
    }
    const QJsonObject object = value.toObject();
    // Диапазон либо сам результат, либо поле range вместе с placeholder.
    const QJsonObject range = object.contains(QStringLiteral("range"))
                                  ? object.value(QStringLiteral("range")).toObject()
                                  : object;
    QJsonObject wrapper;
    wrapper.insert(QStringLiteral("range"), range);
    const QVariantList edits = textEditsFrom(QJsonArray{wrapper});
    if (edits.isEmpty()) {
        info.insert(QStringLiteral("message"), QStringLiteral("сервер не назвал диапазон имени"));
        return info;
    }
    const QVariantMap bounds = edits.first().toMap();
    info.insert(QStringLiteral("available"), true);
    info.insert(QStringLiteral("line"), bounds.value(QStringLiteral("line")));
    info.insert(QStringLiteral("character"), bounds.value(QStringLiteral("character")));
    info.insert(QStringLiteral("endLine"), bounds.value(QStringLiteral("endLine")));
    info.insert(QStringLiteral("endCharacter"), bounds.value(QStringLiteral("endCharacter")));
    info.insert(QStringLiteral("placeholder"),
                object.value(QStringLiteral("placeholder")).toString());
    return info;
}

// WorkspaceEdit → {available, message, files:[{path, edits}]}. Операции с файлами
// (create/rename/delete) агент не применяет: это уже не правка текста, а
// перекладывание чужих файлов — там нужен git и подтверждение человека.
QVariantMap workspaceEditFrom(const QJsonValue &value)
{
    QVariantMap out;
    out.insert(QStringLiteral("available"), false);
    const QJsonObject object = value.toObject();
    if (object.isEmpty()) {
        out.insert(QStringLiteral("message"), QStringLiteral("сервер не вернул правок"));
        return out;
    }

    QHash<QString, QVariantList> byPath;
    const QJsonObject changes = object.value(QStringLiteral("changes")).toObject();
    for (auto it = changes.constBegin(); it != changes.constEnd(); ++it) {
        const QString path = QUrl(it.key()).toLocalFile();
        if (!path.isEmpty())
            byPath[path] += textEditsFrom(it.value().toArray());
    }
    for (const QJsonValue &entry : object.value(QStringLiteral("documentChanges")).toArray()) {
        const QJsonObject change = entry.toObject();
        if (change.contains(QStringLiteral("kind"))) {
            out.insert(QStringLiteral("message"),
                       QStringLiteral("сервер предложил создать/переименовать/удалить файл — "
                                      "такие правки агент не применяет"));
            return out;
        }
        const QString path = QUrl(change.value(QStringLiteral("textDocument"))
                                      .toObject()
                                      .value(QStringLiteral("uri"))
                                      .toString())
                                 .toLocalFile();
        if (!path.isEmpty())
            byPath[path] += textEditsFrom(change.value(QStringLiteral("edits")).toArray());
    }

    QVariantList files;
    for (auto it = byPath.constBegin(); it != byPath.constEnd(); ++it) {
        if (it.value().isEmpty())
            continue;
        files.append(
            QVariantMap{{QStringLiteral("path"), it.key()}, {QStringLiteral("edits"), it.value()}});
    }
    if (files.isEmpty()) {
        out.insert(QStringLiteral("message"), QStringLiteral("сервер вернул пустой набор правок"));
        return out;
    }
    out.insert(QStringLiteral("files"), files);
    out.insert(QStringLiteral("available"), true);
    return out;
}

// Ключ кеша действий: действие применимо только к той позиции, для которой его
// прислали (иначе номера из разных ответов перепутались бы).
QString codeActionKey(const QString &path, int line, int character)
{
    return path + QLatin1Char('\n') + QString::number(line) + QLatin1Char('\n') +
           QString::number(character);
}

// Имя команды действия. В ответе textDocument/codeAction допустимы две формы:
// CodeAction (edit/data и вложенная command-объект) и простой Command
// {title, command-строка, arguments} — так clangd отдаёт свои твики. Обе формы
// надо понимать: иначе правка попадает в список без единого способа её
// применить.
QString codeActionCommandName(const QJsonObject &action)
{
    const QJsonValue command = action.value(QStringLiteral("command"));
    if (command.isString())
        return command.toString();
    return command.toObject().value(QStringLiteral("command")).toString();
}

QJsonValue codeActionCommandArguments(const QJsonObject &action)
{
    const QJsonValue command = action.value(QStringLiteral("command"));
    if (command.isString())
        return action.value(QStringLiteral("arguments"));
    return command.toObject().value(QStringLiteral("arguments"));
}

// Правки из аргументов команды. css (а с ним scss/less/html) из пакета
// vscode-langservers-extracted отвечает на textDocument/codeAction не CodeAction
// с edit, а Command: {title, command: "_css.applyCodeAction", arguments: [uri,
// версия, TextEdit[]]}. Команда эта клиентская: сервер не объявляет
// executeCommandProvider и на workspace/executeCommand отвечает -32601 Unhandled
// method (снято зондом), поэтому отправлять её серверу некуда — правки лежат в
// аргументах, и брать надо оттуда. Пустая карта значит «это не тот случай»:
// дальше действие идёт обычным путём (resolve или executeCommand).
QVariantMap codeActionArgumentsEdit(const QJsonObject &action)
{
    const QString name = codeActionCommandName(action);
    if (!name.endsWith(QLatin1String(".applyCodeAction")))
        return {};
    QVariantMap out;
    out.insert(QStringLiteral("available"), false);
    const QJsonArray arguments = codeActionCommandArguments(action).toArray();
    const QString path = QUrl(arguments.at(0).toString()).toLocalFile();
    const QVariantList edits = textEditsFrom(arguments.at(2).toArray());
    if (path.isEmpty() || edits.isEmpty()) {
        out.insert(QStringLiteral("message"),
                   QStringLiteral("действие %1 пришло без правок в аргументах").arg(name));
        return out;
    }
    out.insert(QStringLiteral("available"), true);
    out.insert(QStringLiteral("files"),
               QVariantList{QVariantMap{{QStringLiteral("path"), path},
                                        {QStringLiteral("edits"), edits}}});
    return out;
}

// CodeAction[] → [{index, title, kind, preferred, disabled, hasEdit, command}].
// index — с 1: по нему применяют действие. disabled — причина, если сервер
// объявил действие недоступным (disabled.reason). hasEdit — правки пришли
// сразу; иначе клиент идёт в resolve или executeCommand.
QVariantList codeActionsFrom(const QJsonArray &entries, QVector<QJsonObject> *actions)
{
    QVariantList out;
    out.reserve(entries.size());
    int index = 0;
    for (const QJsonValue &entry : entries) {
        const QJsonObject action = entry.toObject();
        const QString title = action.value(QStringLiteral("title")).toString();
        if (title.isEmpty())
            continue;
        ++index;
        if (actions)
            actions->append(action);
        const QJsonValue disabled = action.value(QStringLiteral("disabled"));
        out.append(QVariantMap{
            {QStringLiteral("index"), index},
            {QStringLiteral("title"), title},
            {QStringLiteral("kind"), action.value(QStringLiteral("kind")).toString()},
            {QStringLiteral("preferred"), action.value(QStringLiteral("isPreferred")).toBool()},
            {QStringLiteral("disabled"),
             disabled.isObject() ? disabled.toObject().value(QStringLiteral("reason")).toString()
                                 : QString()},
            {QStringLiteral("hasEdit"), action.contains(QStringLiteral("edit"))},
            {QStringLiteral("command"), codeActionCommandName(action)},
        });
    }
    return out;
}

} // namespace

LspClient::LspClient(QObject *parent) : QObject(parent) {}

LspClient::~LspClient()
{
    // Процесс — ребёнок клиента, но вежливое завершение (shutdown/exit) здесь
    // уже не сделать: объект разрушается. Убиваем сразу, иначе QProcess
    // предупредит о живом процессе в деструкторе.
    if (m_process && m_process->state() != QProcess::NotRunning) {
        m_stopping = true;
        m_process->kill();
        m_process->waitForFinished(1000);
    }
}

bool LspClient::running() const
{
    return m_process && m_process->state() != QProcess::NotRunning;
}

bool LspClient::start(const ServerConfig &config, const QString &rootPath)
{
    if (running())
        return true;

    m_config = config;
    m_rootPath = QFileInfo(rootPath).absoluteFilePath();
    m_rootUri = QUrl::fromLocalFile(m_rootPath).toString();
    m_ready = false;
    m_buffer.clear();
    // Возможности сервера узнаём из initialize: до него — безопасный Full.
    m_syncKind = 1;
    m_semanticDelta = false;
    m_referencesProvider = false;
    m_implementationProvider = false;
    m_typeDefinitionProvider = false;
    m_workspaceSymbolProvider = false;
    m_documentSymbolProvider = false;
    m_symbolQuery.clear();
    m_pullDiagnostics = false;
    m_signatureHelpProvider = false;
    m_inlayHintProvider = false;
    m_renameProvider = false;
    m_rangeFormattingProvider = false;
    m_formattingProvider = false;
    m_documentText.clear();
    m_tokenData.clear();
    m_tokenResultIds.clear();
    m_tokenRequests.clear();
    m_tokenRefetch.clear();
    // Новый процесс считает resultId заново: прошлые ему чужие, и запрос с ними
    // получил бы отказ или «unchanged» вместо свежей диагностики. Пометки
    // «в полёте» тоже снимаем — ответов на них уже не будет.
    m_diagResultIds.clear();
    m_diagRequests.clear();
    m_diagRefetch.clear();
    // stop() поднимал флаг, чтобы плановый выход не считался падением; у нового
    // процесса падение должно быть слышно снова.
    m_stopping = false;

    m_process = new QProcess(this);
    m_process->setProgram(config.program);
    m_process->setArguments(config.arguments);
    m_process->setWorkingDirectory(m_rootPath);
    m_process->setProcessChannelMode(QProcess::SeparateChannels);
    connect(m_process, &QProcess::readyReadStandardOutput, this, &LspClient::onReadyRead);
    // stderr сервера — в лог приложения: без него «сервер молчит» не отличить
    // от «сервер упал на старте».
    connect(m_process, &QProcess::readyReadStandardError, this, [this]() {
        const QByteArray text = m_process->readAllStandardError().trimmed();
        if (!text.isEmpty())
            qInfo("[INFO] LSP %s stderr: %s", qUtf8Printable(m_config.languageId),
                  text.constData());
    });
    connect(m_process, &QProcess::errorOccurred, this, &LspClient::onProcessError);
    connect(m_process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            &LspClient::onFinished);

    m_status = QStringLiteral("запуск %1").arg(QFileInfo(config.program).fileName());
    m_process->start();
    if (!m_process->waitForStarted(5000)) {
        fail(QStringLiteral("не удалось запустить %1: %2")
                 .arg(config.program, m_process->errorString()));
        return false;
    }

    sendInitialize();
    qInfo("[INFO] LSP %s started program=%s pid=%lld", qUtf8Printable(config.languageId),
          qUtf8Printable(config.program), qlonglong(m_process->processId()));
    return true;
}

void LspClient::stop()
{
    if (!m_process)
        return;
    m_stopping = true;
    if (m_process->state() != QProcess::NotRunning) {
        // Вежливое завершение по протоколу, чтобы сервер убрал за собой
        // (индексы, сокеты): shutdown (запрос) → exit (уведомление) → kill по
        // таймауту. Ответ на shutdown ждать нечем — клиент уже закрывается.
        sendRequest(QStringLiteral("shutdown"), QJsonObject(), m_nextId++);
        sendNotification(QStringLiteral("exit"));
        if (!m_process->waitForFinished(1500))
            m_process->kill();
    }
    m_process->deleteLater();
    m_process = nullptr;
    m_ready = false;
    m_status.clear();
    m_versions.clear();
    m_requests.clear();
    m_documentText.clear();
    m_tokenData.clear();
    m_tokenResultIds.clear();
    m_tokenRequests.clear();
    m_tokenRefetch.clear();
    clearPendingRequests();
}

void LspClient::sendInitialize()
{
    QJsonObject semantic;
    semantic.insert(QStringLiteral("dynamicRegistration"), false);
    QJsonObject full;
    // Дельта к прошлому набору токенов: сервер пересчитывает только
    // изменившиеся строки и присылает правку data, а не весь документ.
    full.insert(QStringLiteral("delta"), true);
    QJsonObject requests;
    requests.insert(QStringLiteral("range"), false);
    requests.insert(QStringLiteral("full"), full);
    semantic.insert(QStringLiteral("requests"), requests);
    QJsonArray types;
    for (const char *name : kSemanticTokenTypes)
        types.append(QString::fromLatin1(name));
    semantic.insert(QStringLiteral("tokenTypes"), types);
    QJsonArray modifiers;
    for (const char *name : kSemanticTokenModifiers)
        modifiers.append(QString::fromLatin1(name));
    semantic.insert(QStringLiteral("tokenModifiers"), modifiers);
    QJsonArray formats;
    formats.append(QStringLiteral("relative"));
    semantic.insert(QStringLiteral("formats"), formats);

    QJsonObject synchronization;
    synchronization.insert(QStringLiteral("dynamicRegistration"), false);
    // Режим синхронизации выбирает сервер (ServerCapabilities.textDocumentSync):
    // клиент его не объявляет, а исполняет — см. m_syncKind и changeDocument().
    synchronization.insert(QStringLiteral("didSave"), true);
    synchronization.insert(QStringLiteral("willSave"), false);
    synchronization.insert(QStringLiteral("willSaveWaitUntil"), false);

    QJsonObject publish;
    publish.insert(QStringLiteral("relatedInformation"), false);
    publish.insert(QStringLiteral("versionSupport"), true);

    // Автодополнение: сниппеты не поддерживаются (вставляем готовый текст),
    // вставка с заменой диапазона — поддерживается (insertReplaceSupport).
    QJsonObject completionItem;
    completionItem.insert(QStringLiteral("snippetSupport"), false);
    completionItem.insert(QStringLiteral("insertReplaceSupport"), true);
    QJsonArray documentationFormat;
    documentationFormat.append(QStringLiteral("plaintext"));
    completionItem.insert(QStringLiteral("documentationFormat"), documentationFormat);
    QJsonObject completion;
    completion.insert(QStringLiteral("dynamicRegistration"), false);
    completion.insert(QStringLiteral("completionItem"), completionItem);

    // Диагностика по запросу: клиент умеет textDocument/diagnostic и
    // разбирает DocumentDiagnosticReport. relatedDocumentSupport — про
    // связанные документы, их не запрашиваем. Push при этом не выключается:
    // сервер вправе присылать publishDiagnostics и без объявления.
    QJsonObject diagnostic;
    diagnostic.insert(QStringLiteral("dynamicRegistration"), false);
    diagnostic.insert(QStringLiteral("relatedDocumentSupport"), false);

    // Иерархия вызовов и подсказки типов — то, что сервер включает только при
    // согласии клиента. Живой замер на typescript-language-server: без
    // textDocument.callHierarchy в clientCapabilities сервер не объявляет
    // callHierarchyProvider вовсе (null), и «кого зовёт» на TS не работает ни
    // на одном сервере, хотя сам сервер метод умеет. clangd и qmlls этого
    // согласия не ждут, но и не противятся.
    QJsonObject callHierarchy;
    callHierarchy.insert(QStringLiteral("dynamicRegistration"), false);
    QJsonObject inlayHint;
    inlayHint.insert(QStringLiteral("dynamicRegistration"), false);

    QJsonObject textDocument;
    textDocument.insert(QStringLiteral("synchronization"), synchronization);
    textDocument.insert(QStringLiteral("publishDiagnostics"), publish);
    textDocument.insert(QStringLiteral("diagnostic"), diagnostic);
    textDocument.insert(QStringLiteral("semanticTokens"), semantic);
    textDocument.insert(QStringLiteral("completion"), completion);
    textDocument.insert(QStringLiteral("callHierarchy"), callHierarchy);
    textDocument.insert(QStringLiteral("inlayHint"), inlayHint);

    QJsonObject workspace;
    workspace.insert(QStringLiteral("configuration"), true);
    workspace.insert(QStringLiteral("workspaceFolders"), true);
    // События файловой системы: клиент объявляет, что умеет присылать
    // workspace/didChangeWatchedFiles, и шлёт их сам после правок агента.
    // dynamicRegistration — согласие и на client/registerCapability: ответ на
    // него уже есть в handleServerRequest, а наблюдение держим не мы, а правка.
    QJsonObject watchedFiles;
    watchedFiles.insert(QStringLiteral("dynamicRegistration"), true);
    workspace.insert(QStringLiteral("didChangeWatchedFiles"), watchedFiles);

    QJsonObject capabilities;
    capabilities.insert(QStringLiteral("textDocument"), textDocument);
    capabilities.insert(QStringLiteral("workspace"), workspace);

    QJsonObject clientInfo;
    clientInfo.insert(QStringLiteral("name"), QStringLiteral("chui_iDE"));
    clientInfo.insert(QStringLiteral("version"), QCoreApplication::applicationVersion());

    QJsonObject folder;
    folder.insert(QStringLiteral("uri"), m_rootUri);
    folder.insert(QStringLiteral("name"), QFileInfo(m_rootPath).fileName());
    QJsonArray folders;
    folders.append(folder);

    QJsonObject params;
    params.insert(QStringLiteral("processId"), QCoreApplication::applicationPid());
    params.insert(QStringLiteral("clientInfo"), clientInfo);
    params.insert(QStringLiteral("rootUri"), m_rootUri);
    params.insert(QStringLiteral("capabilities"), capabilities);
    params.insert(QStringLiteral("workspaceFolders"), folders);
    // Настройки сервера из lsp.ini. Пустое значение — параметр не шлём: часть
    // серверов строго проверяет тип и отказывает на null.
    if (!m_config.initializationOptions.isNull() && !m_config.initializationOptions.isUndefined())
        params.insert(QStringLiteral("initializationOptions"), m_config.initializationOptions);

    const int id = m_nextId++;
    m_requests.insert(id, QStringLiteral("initialize"));
    sendRequest(QStringLiteral("initialize"), params, id);
}

void LspClient::openDocument(const QString &path, const QString &text)
{
    if (!m_ready)
        return;
    const int version = 1;
    m_versions.insert(path, version);
    // С этого текста считаются диапазоны правок: сервер начал именно с него.
    m_documentText.insert(path, text);
    QJsonObject textDocument;
    textDocument.insert(QStringLiteral("uri"), QUrl::fromLocalFile(path).toString());
    textDocument.insert(QStringLiteral("languageId"), m_config.languageId);
    textDocument.insert(QStringLiteral("version"), version);
    textDocument.insert(QStringLiteral("text"), text);
    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocument);
    sendNotification(QStringLiteral("textDocument/didOpen"), params);
}

void LspClient::changeDocument(const QString &path, const QString &text)
{
    if (!m_ready || !m_versions.contains(path))
        return;
    // Полная замена содержимого: другой формы у Full-синхронизации нет.
    QJsonObject change;
    change.insert(QStringLiteral("text"), text);
    sendChange(path, QJsonArray{change}, text);
}

void LspClient::changeDocument(const QString &path, const QVector<TextChange> &changes)
{
    if (!m_ready || !m_versions.contains(path) || changes.isEmpty())
        return;

    QString text = m_documentText.value(path);
    QJsonArray contentChanges;
    for (const TextChange &change : changes) {
        const int position = qBound(0, change.position, text.size());
        const int removed = qBound(0, change.removed, text.size() - position);
        // Диапазон считается по тексту ДО этой правки: каждая следующая правка
        // пришла уже с учётом предыдущей — так же их применяет и сервер.
        if (m_syncKind == 2) {
            QJsonObject range;
            range.insert(QStringLiteral("start"), positionAt(text, position));
            range.insert(QStringLiteral("end"), positionAt(text, position + removed));
            QJsonObject item;
            item.insert(QStringLiteral("range"), range);
            item.insert(QStringLiteral("text"), change.text);
            contentChanges.append(item);
        }
        text = text.left(position) + change.text + text.mid(position + removed);
    }
    if (m_syncKind != 2) {
        // Сервер ждёт весь текст: диапазоны ему не нужны, но применить их к
        // своему состоянию всё равно надо, чтобы не разойтись с редактором.
        QJsonObject item;
        item.insert(QStringLiteral("text"), text);
        contentChanges = QJsonArray{item};
    }
    sendChange(path, contentChanges, text);
}

QJsonObject LspClient::positionAt(const QString &text, int offset)
{
    const int clamped = qBound(0, offset, text.size());
    int line = 0;
    int lineStart = 0;
    for (int i = text.indexOf(QLatin1Char('\n')); i >= 0 && i < clamped;
         i = text.indexOf(QLatin1Char('\n'), i + 1)) {
        ++line;
        lineStart = i + 1;
    }
    QJsonObject position;
    position.insert(QStringLiteral("line"), line);
    position.insert(QStringLiteral("character"), clamped - lineStart);
    return position;
}

void LspClient::sendChange(const QString &path, const QJsonArray &contentChanges,
                           const QString &text)
{
    m_documentText.insert(path, text);
    const int version = m_versions.value(path) + 1;
    m_versions.insert(path, version);
    QJsonObject textDocument;
    textDocument.insert(QStringLiteral("uri"), QUrl::fromLocalFile(path).toString());
    textDocument.insert(QStringLiteral("version"), version);
    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocument);
    params.insert(QStringLiteral("contentChanges"), contentChanges);
    sendNotification(QStringLiteral("textDocument/didChange"), params);
}

void LspClient::closeDocument(const QString &path)
{
    if (!m_versions.contains(path))
        return;
    m_versions.remove(path);
    m_documentText.remove(path);
    // Токены и resultId живут вместе с документом: после повторного didOpen
    // сервер начинает с чистого листа, и старый previousResultId ему чужой.
    m_tokenData.remove(path);
    m_tokenResultIds.remove(path);
    m_tokenRequests.remove(path);
    m_tokenRefetch.remove(path);
    // resultId диагностики — тоже про этот документ: после повторного didOpen
    // сервер начнёт счёт заново.
    m_diagResultIds.remove(path);
    m_diagRequests.remove(path);
    m_diagRefetch.remove(path);
    QJsonObject textDocument;
    textDocument.insert(QStringLiteral("uri"), QUrl::fromLocalFile(path).toString());
    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocument);
    sendNotification(QStringLiteral("textDocument/didClose"), params);
}

void LspClient::saveDocument(const QString &path)
{
    if (!m_ready || !m_versions.contains(path))
        return;
    QJsonObject textDocument;
    textDocument.insert(QStringLiteral("uri"), QUrl::fromLocalFile(path).toString());
    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocument);
    sendNotification(QStringLiteral("textDocument/didSave"), params);
}

void LspClient::notifyFilesChanged(const QStringList &paths)
{
    // До initialize сервер не знает ни проекта, ни наших уведомлений: событие
    // ушло бы в пустоту, а после ready оно уже не нужно.
    if (!m_ready || paths.isEmpty())
        return;
    QJsonArray changes;
    for (const QString &path : paths) {
        if (path.isEmpty())
            continue;
        QJsonObject change;
        change.insert(QStringLiteral("uri"), QUrl::fromLocalFile(path).toString());
        // 1 — Created, 2 — Changed, 3 — Deleted (FileChangeType). Агент пишет
        // существующий файл или новый — серверу в обоих случаях важнее
        // перечитать путь, чем различать создание.
        change.insert(QStringLiteral("type"), QFileInfo::exists(path) ? 2 : 3);
        changes.append(change);
    }
    if (changes.isEmpty())
        return;
    QJsonObject params;
    params.insert(QStringLiteral("changes"), changes);
    sendNotification(QStringLiteral("workspace/didChangeWatchedFiles"), params);
}

void LspClient::requestSemanticTokens(const QString &path)
{
    if (!m_ready || m_tokenTypes.isEmpty() || path.isEmpty())
        return;
    // Пока не пришёл ответ, второй запрос отправлять нельзя: обе дельты
    // считались бы от одного и того же previousResultId, и вторая легла бы на
    // устаревший набор. Запоминаем просьбу и повторим после ответа.
    if (m_tokenRequests.contains(path)) {
        m_tokenRefetch.insert(path);
        return;
    }

    const QString previous = m_tokenResultIds.value(path);
    const bool delta = m_semanticDelta && !previous.isEmpty() && m_tokenData.contains(path);

    QJsonObject textDocument;
    textDocument.insert(QStringLiteral("uri"), QUrl::fromLocalFile(path).toString());
    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocument);
    QString method = QStringLiteral("textDocument/semanticTokens/full");
    if (delta) {
        params.insert(QStringLiteral("previousResultId"), previous);
        method = QStringLiteral("textDocument/semanticTokens/full/delta");
    }
    const int id = m_nextId++;
    m_requests.insert(id, method);
    m_requestPaths.insert(id, path);
    m_requestVersions.insert(id, m_versions.value(path));
    m_tokenRequests.insert(path, id);
    sendRequest(method, params, id);
}

// Общий путь для запросов с позицией: hover и definition отличаются только
// методом, параметры у них одинаковые; references добавляет свой context.
void LspClient::requestAtPosition(const QString &method, const QString &path, int line,
                                  int character, const QJsonObject &extra,
                                  const QVariantMap &contextExtra)
{
    if (!m_ready || path.isEmpty() || !m_versions.contains(path))
        return;
    QJsonObject textDocument;
    textDocument.insert(QStringLiteral("uri"), QUrl::fromLocalFile(path).toString());
    QJsonObject position;
    position.insert(QStringLiteral("line"), line);
    position.insert(QStringLiteral("character"), character);
    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocument);
    params.insert(QStringLiteral("position"), position);
    for (auto it = extra.constBegin(); it != extra.constEnd(); ++it)
        params.insert(it.key(), it.value());

    const int id = m_nextId++;
    m_requests.insert(id, method);
    m_requestPaths.insert(id, path);
    m_requestVersions.insert(id, m_versions.value(path));
    QVariantMap context{{QStringLiteral("line"), line}, {QStringLiteral("character"), character}};
    for (auto it = contextExtra.constBegin(); it != contextExtra.constEnd(); ++it)
        context.insert(it.key(), it.value());
    m_requestContexts.insert(id, context);
    sendRequest(method, params, id);
}

void LspClient::requestHover(const QString &path, int line, int character)
{
    requestAtPosition(QStringLiteral("textDocument/hover"), path, line, character);
}

void LspClient::requestDefinition(const QString &path, int line, int character)
{
    requestAtPosition(QStringLiteral("textDocument/definition"), path, line, character);
}

// Реализация и тип идут тем же путём, что определение: параметры у всех трёх
// методов одни и те же (документ и позиция), а разбирается ответ общим
// takeLocationAnswer.
void LspClient::requestImplementation(const QString &path, int line, int character)
{
    requestAtPosition(QStringLiteral("textDocument/implementation"), path, line, character);
}

void LspClient::requestTypeDefinition(const QString &path, int line, int character)
{
    requestAtPosition(QStringLiteral("textDocument/typeDefinition"), path, line, character);
}

void LspClient::requestReferences(const QString &path, int line, int character)
{
    // includeDeclaration — как у clangd/qmlls: без него сервер не покажет
    // объявление, и агент на вопрос «кто это использует» не увидит саму
    // функцию, а только её вызовы.
    const QJsonObject context{{QStringLiteral("includeDeclaration"), true}};
    // extra — поля params целиком: context вкладывается ключом, иначе
    // includeDeclaration ушёл бы на верхний уровень, и сервер его не нашёл бы.
    const QJsonObject extra{{QStringLiteral("context"), context}};
    requestAtPosition(QStringLiteral("textDocument/references"), path, line, character, extra);
}

void LspClient::requestWorkspaceSymbols(const QString &query)
{
    const QString trimmed = query.trimmed();
    if (!m_ready || !m_workspaceSymbolProvider || trimmed.isEmpty())
        return;
    // Имя помним до ответа: сервер его не возвращает, а вызывающему нужно
    // отличать свой ответ от чужого запроса.
    m_symbolQuery = trimmed;
    QJsonObject params;
    params.insert(QStringLiteral("query"), trimmed);
    const int id = m_nextId++;
    m_requests.insert(id, QStringLiteral("workspace/symbol"));
    sendRequest(QStringLiteral("workspace/symbol"), params, id);
}

void LspClient::requestDocumentSymbol(const QString &path)
{
    // Только по открытому документу: documentSymbol не принимает текст, а
    // версия в m_versions — след того, что didOpen уже ушёл.
    if (!m_ready || !m_documentSymbolProvider || path.isEmpty() || !m_versions.contains(path))
        return;
    QJsonObject textDocument;
    textDocument.insert(QStringLiteral("uri"), QUrl::fromLocalFile(path).toString());
    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocument);
    const int id = m_nextId++;
    const QString method = QStringLiteral("textDocument/documentSymbol");
    m_requests.insert(id, method);
    m_requestPaths.insert(id, path);
    sendRequest(method, params, id);
}

void LspClient::requestCompletion(const QString &path, int line, int character)
{
    requestAtPosition(QStringLiteral("textDocument/completion"), path, line, character);
}

void LspClient::requestSignatureHelp(const QString &path, int line, int character)
{
    requestAtPosition(QStringLiteral("textDocument/signatureHelp"), path, line, character);
}

void LspClient::requestPrepareRename(const QString &path, int line, int character)
{
    requestAtPosition(QStringLiteral("textDocument/prepareRename"), path, line, character);
}

void LspClient::requestRename(const QString &path, int line, int character, const QString &newName)
{
    const QJsonObject extra{{QStringLiteral("newName"), newName}};
    requestAtPosition(QStringLiteral("textDocument/rename"), path, line, character, extra);
}

void LspClient::requestRangeFormatting(const QString &path, int startLine, int startCharacter,
                                       int endLine, int endCharacter)
{
    if (!m_ready || path.isEmpty() || !m_versions.contains(path))
        return;
    QJsonObject textDocument;
    textDocument.insert(QStringLiteral("uri"), QUrl::fromLocalFile(path).toString());
    QJsonObject start;
    start.insert(QStringLiteral("line"), qMax(0, startLine));
    start.insert(QStringLiteral("character"), qMax(0, startCharacter));
    QJsonObject end;
    end.insert(QStringLiteral("line"), qMax(0, endLine));
    end.insert(QStringLiteral("character"), qMax(0, endCharacter));
    QJsonObject range;
    range.insert(QStringLiteral("start"), start);
    range.insert(QStringLiteral("end"), end);
    // options обязательны по протоколу; отступ — тот же, что у редактора
    // (editor.ini, раздел «Редактор»): иначе после форматирования файл вставал
    // бы по чужому шагу и разъезжался с тем, что видно на экране. Значение
    // читается на каждый запрос, а не кэшируется: настройку могли поменять
    // только что.
    QJsonObject options;
    options.insert(QStringLiteral("tabSize"), EditorSettings::load().indentWidth);
    options.insert(QStringLiteral("insertSpaces"), true);
    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocument);
    params.insert(QStringLiteral("range"), range);
    params.insert(QStringLiteral("options"), options);

    const int id = m_nextId++;
    const QString method = QStringLiteral("textDocument/rangeFormatting");
    m_requests.insert(id, method);
    m_requestPaths.insert(id, path);
    m_requestVersions.insert(id, m_versions.value(path));
    sendRequest(method, params, id);
}

void LspClient::requestFormatting(const QString &path)
{
    if (!m_ready || !m_formattingProvider || path.isEmpty() || !m_versions.contains(path))
        return;
    QJsonObject textDocument;
    textDocument.insert(QStringLiteral("uri"), QUrl::fromLocalFile(path).toString());
    // options обязательны по протоколу; те же, что у диапазонного запроса.
    QJsonObject options;
    options.insert(QStringLiteral("tabSize"), EditorSettings::load().indentWidth);
    options.insert(QStringLiteral("insertSpaces"), true);
    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocument);
    params.insert(QStringLiteral("options"), options);

    const int id = m_nextId++;
    const QString method = QStringLiteral("textDocument/formatting");
    m_requests.insert(id, method);
    m_requestPaths.insert(id, path);
    m_requestVersions.insert(id, m_versions.value(path));
    sendRequest(method, params, id);
}

void LspClient::requestDiagnostics(const QString &path)
{
    if (!m_ready || !m_pullDiagnostics || path.isEmpty() || !m_versions.contains(path))
        return;
    // Пока ответ не пришёл, второй запрос ушёл бы с тем же previousResultId:
    // сервер ответил бы «unchanged», и свежая диагностика потерялась бы.
    if (m_diagRequests.contains(path)) {
        m_diagRefetch.insert(path);
        return;
    }

    QJsonObject textDocument;
    textDocument.insert(QStringLiteral("uri"), QUrl::fromLocalFile(path).toString());
    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocument);
    const QString previous = m_diagResultIds.value(path);
    if (!previous.isEmpty())
        params.insert(QStringLiteral("previousResultId"), previous);

    const int id = m_nextId++;
    const QString method = QStringLiteral("textDocument/diagnostic");
    m_requests.insert(id, method);
    m_requestPaths.insert(id, path);
    m_diagRequests.insert(path, id);
    sendRequest(method, params, id);
}

void LspClient::requestCodeActions(const QString &path, int line, int character,
                                   const QVariantList &diagnostics)
{
    if (!m_ready || !m_codeActionProvider || path.isEmpty() || !m_versions.contains(path))
        return;
    QJsonObject textDocument;
    textDocument.insert(QStringLiteral("uri"), QUrl::fromLocalFile(path).toString());
    QJsonObject position;
    position.insert(QStringLiteral("line"), qMax(0, line));
    position.insert(QStringLiteral("character"), qMax(0, character));
    // range обязателен, и точка в позиции — не то же самое, что диапазон:
    // clangd 18.1.3 на пустой диапазон отвечает пустым списком даже с
    // диагностикой в контексте (проверено живьём), а с диапазоном диагностики —
    // списком правок. Поэтому берём диапазон диагностики: сначала ту, что
    // накрывает позицию, иначе первую присланную.
    QJsonObject range;
    range.insert(QStringLiteral("start"), position);
    range.insert(QStringLiteral("end"), position);
    QJsonArray items;
    for (const QVariant &entry : diagnostics) {
        const QVariantMap map = entry.toMap();
        if (map.isEmpty())
            continue;
        const QJsonObject item = QJsonObject::fromVariantMap(map);
        items.append(item);
        const QJsonObject diagnosticRange = item.value(QStringLiteral("range")).toObject();
        const int startLine = diagnosticRange.value(QStringLiteral("start"))
                                  .toObject()
                                  .value(QStringLiteral("line"))
                                  .toInt(-1);
        const int endLine = diagnosticRange.value(QStringLiteral("end"))
                                .toObject()
                                .value(QStringLiteral("line"))
                                .toInt(-1);
        if (startLine < 0 || endLine < 0)
            continue;
        // Первая подходящая — сразу в range; следующая может только заменить
        // ту, что взята «на всякий случай» (позиция в неё не попала).
        const bool covers = line >= startLine && line <= endLine;
        if (covers || range.value(QStringLiteral("start")).toObject() == position)
            range = diagnosticRange;
        if (covers)
            break;
    }
    // triggerKind 1 (Invoked): спросили руками, а не после набора символа.
    QJsonObject context;
    context.insert(QStringLiteral("diagnostics"), items);
    context.insert(QStringLiteral("triggerKind"), 1);
    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocument);
    params.insert(QStringLiteral("range"), range);
    params.insert(QStringLiteral("context"), context);

    const int id = m_nextId++;
    const QString method = QStringLiteral("textDocument/codeAction");
    m_requests.insert(id, method);
    m_requestPaths.insert(id, path);
    m_requestVersions.insert(id, m_versions.value(path));
    m_requestContexts.insert(id, QVariantMap{
                                     {QStringLiteral("line"), line},
                                     {QStringLiteral("character"), character},
                                 });
    sendRequest(method, params, id);
}

void LspClient::requestApplyCodeAction(const QString &path, int line, int character, int index)
{
    const QVector<QJsonObject> actions = m_codeActions.value(codeActionKey(path, line, character));
    QVariantMap out;
    out.insert(QStringLiteral("available"), false);
    if (index < 1 || index > actions.size()) {
        out.insert(QStringLiteral("message"),
                   QStringLiteral("нет действия с номером %1: список не запрашивался или устарел")
                       .arg(index));
        emit codeActionEditResult(path, line, character, out);
        return;
    }
    const QJsonObject action = actions.at(index - 1);
    // Действие с disabled сервер делать не разрешает — причина уже в списке.
    const QJsonValue disabled = action.value(QStringLiteral("disabled"));
    if (disabled.isObject()) {
        QString reason = disabled.toObject().value(QStringLiteral("reason")).toString();
        if (reason.isEmpty())
            reason = QStringLiteral("сервер пометил действие как недоступное");
        out.insert(QStringLiteral("message"), reason);
        emit codeActionEditResult(path, line, character, out);
        return;
    }
    sendCodeActionEdit(path, line, character, action);
}

void LspClient::sendCodeActionEdit(const QString &path, int line, int character,
                                   const QJsonObject &action, bool allowResolve)
{
    const QJsonValue edit = action.value(QStringLiteral("edit"));
    if (edit.isObject()) {
        emit codeActionEditResult(path, line, character, workspaceEditFrom(edit));
        return;
    }

    // resolve: действие целиком уходит обратно серверу, тот дописывает edit.
    // Без data его звать нечего — многие серверы ищут действие именно по нему.
    if (allowResolve && m_codeActionResolve && action.contains(QStringLiteral("data"))) {
        const int id = m_nextId++;
        const QString method = QStringLiteral("codeAction/resolve");
        m_requests.insert(id, method);
        m_requestPaths.insert(id, path);
        m_requestVersions.insert(id, m_versions.value(path));
        m_requestContexts.insert(id, QVariantMap{
                                         {QStringLiteral("line"), line},
                                         {QStringLiteral("character"), character},
                                     });
        sendRequest(method, action, id);
        return;
    }

    // Команда с правками внутри аргументов (css и родня): сервер её не
    // выполняет, а правки уже есть — отдаём их, не спрашивая сервер.
    const QVariantMap fromArguments = codeActionArgumentsEdit(action);
    if (!fromArguments.isEmpty()) {
        emit codeActionEditResult(path, line, character, fromArguments);
        return;
    }

    // executeCommand: часть серверов правит файлы командой, а не edit-ом.
    const QString name = codeActionCommandName(action);
    if (!name.isEmpty()) {
        QJsonObject params;
        params.insert(QStringLiteral("command"), name);
        params.insert(QStringLiteral("arguments"), codeActionCommandArguments(action));
        const int id = m_nextId++;
        const QString method = QStringLiteral("workspace/executeCommand");
        m_requests.insert(id, method);
        m_requestPaths.insert(id, path);
        m_requestVersions.insert(id, m_versions.value(path));
        m_requestContexts.insert(id, QVariantMap{
                                         {QStringLiteral("line"), line},
                                         {QStringLiteral("character"), character},
                                         {QStringLiteral("command"), name},
                                     });
        sendRequest(method, params, id);
        return;
    }

    QVariantMap out;
    out.insert(QStringLiteral("available"), false);
    out.insert(QStringLiteral("message"),
               QStringLiteral("сервер не дал ни правок, ни команды для этого действия"));
    emit codeActionEditResult(path, line, character, out);
}

void LspClient::requestCallHierarchy(const QString &path, int line, int character, bool outgoing)
{
    // Сервер, который не умеет ни того, ни другого, спрашивать нечего: молчание
    // вернулось бы как «никто не зовёт», а это неправда.
    if (!m_ready || !supportsCallHierarchy() || path.isEmpty() || !m_versions.contains(path))
        return;
    // Направление живёт в контексте запроса: ответ prepareCallHierarchy решает,
    // куда идти дальше, и второго запроса у него может быть только один.
    requestAtPosition(QStringLiteral("textDocument/prepareCallHierarchy"), path, line, character,
                      QJsonObject(), QVariantMap{{QStringLiteral("outgoing"), outgoing}});
}

void LspClient::requestInlayHints(const QString &path, int startLine, int endLine)
{
    if (!m_ready || path.isEmpty() || !m_versions.contains(path))
        return;
    QJsonObject textDocument;
    textDocument.insert(QStringLiteral("uri"), QUrl::fromLocalFile(path).toString());
    // Конец диапазона — начало следующей строки за последней запрошенной:
    // range в LSP полуоткрытый, и подсказка в конце строки иначе выпала бы.
    QJsonObject start;
    start.insert(QStringLiteral("line"), qMax(0, startLine));
    start.insert(QStringLiteral("character"), 0);
    QJsonObject end;
    end.insert(QStringLiteral("line"), qMax(0, endLine) + 1);
    end.insert(QStringLiteral("character"), 0);
    QJsonObject range;
    range.insert(QStringLiteral("start"), start);
    range.insert(QStringLiteral("end"), end);
    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocument);
    params.insert(QStringLiteral("range"), range);

    const int id = m_nextId++;
    const QString method = QStringLiteral("textDocument/inlayHint");
    m_requests.insert(id, method);
    m_requestPaths.insert(id, path);
    m_requestVersions.insert(id, m_versions.value(path));
    sendRequest(method, params, id);
}

bool LspClient::responseIsFresh(int id, const QString &path) const
{
    // Документ закрыли или переписали, пока сервер думал: координаты ответа
    // уже не про то, что сейчас на экране.
    if (!m_versions.contains(path))
        return false;
    return m_versions.value(path) == m_requestVersions.value(id);
}

void LspClient::clearPendingRequests()
{
    m_requestPaths.clear();
    m_requestVersions.clear();
    m_requestContexts.clear();
    // Ответов на эти запросы уже не будет (сервер остановлен): пометки
    // «в полёте» иначе запретили бы следующий запрос навсегда.
    m_diagRequests.clear();
    m_diagRefetch.clear();
    m_diagResultIds.clear();
    // Действия относились к версии текста, которой у нового сервера уже нет.
    m_codeActions.clear();
}

void LspClient::sendMessage(const QJsonObject &message)
{
    if (!m_process || m_process->state() == QProcess::NotRunning)
        return;
    QJsonObject envelope = message;
    if (!envelope.contains(QStringLiteral("jsonrpc")))
        envelope.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    const QByteArray body = QJsonDocument(envelope).toJson(QJsonDocument::Compact);
    QByteArray frame = "Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n";
    frame += body;
    // QProcess копит запись и отдаёт её циклу событий сам: flush() у него нет.
    m_process->write(frame);
    ++m_sent;
}

void LspClient::sendNotification(const QString &method, const QJsonObject &params)
{
    QJsonObject message;
    message.insert(QStringLiteral("method"), method);
    if (!params.isEmpty())
        message.insert(QStringLiteral("params"), params);
    sendMessage(message);
}

void LspClient::sendRequest(const QString &method, const QJsonObject &params, int id)
{
    QJsonObject message;
    message.insert(QStringLiteral("id"), id);
    message.insert(QStringLiteral("method"), method);
    if (!params.isEmpty())
        message.insert(QStringLiteral("params"), params);
    sendMessage(message);
}

void LspClient::onReadyRead()
{
    if (!m_process)
        return;
    m_buffer += m_process->readAllStandardOutput();

    // Рамки: заголовки до пустой строки, дальше ровно Content-Length байт тела.
    // Читать «по сообщению» нельзя: поток режется произвольно, и в буфере может
    // оказаться половина тела или сразу три сообщения.
    while (true) {
        const qsizetype headerEnd = m_buffer.indexOf("\r\n\r\n");
        if (headerEnd < 0) {
            // Заголовок не кончается: сервер (или тот, кто говорит вместо него)
            // льёт мусор. Буфер не растим — рамка такого размера уже не
            // сообщение LSP, и держать её в памяти незачем.
            if (m_buffer.size() > kMaxMessageBytes) {
                m_buffer.clear();
                fail(QStringLiteral("мусор в потоке: заголовка нет за %1 КБ")
                         .arg(kMaxMessageBytes / 1024));
            }
            return;
        }

        // Длина тела — данные от чужого процесса, а не от нас. «2147483647»
        // складывалось с длиной заголовка и переполняло int: проверка «тело ещё
        // не пришло» становилась ложной, remove() с отрицательным смещением
        // ничего не удалял, и цикл крутился вечно, занимая поток UI. Поэтому
        // разбор в qint64 и потолок на любую длину.
        qint64 length = -1;
        const QByteArray header = m_buffer.left(headerEnd);
        for (const QByteArray &rawLine : header.split('\n')) {
            const QByteArray line = rawLine.trimmed();
            const int colon = line.indexOf(':');
            if (colon <= 0)
                continue;
            if (line.left(colon).toLower() == QByteArrayLiteral("content-length")) {
                bool ok = false;
                length = line.mid(colon + 1).trimmed().toLongLong(&ok);
                if (!ok)
                    length = -1;
            }
        }
        if (length < 0) {
            m_buffer.clear();
            fail(QStringLiteral("ответ сервера без Content-Length"));
            return;
        }
        if (length > kMaxMessageBytes) {
            m_buffer.clear();
            fail(QStringLiteral("слишком большое сообщение LSP: %1 байт (потолок %2)")
                     .arg(length)
                     .arg(kMaxMessageBytes));
            return;
        }
        const qsizetype frameEnd = headerEnd + 4 + qsizetype(length);
        if (m_buffer.size() < frameEnd)
            return;

        const QByteArray body = m_buffer.mid(headerEnd + 4, qsizetype(length));
        m_buffer.remove(0, frameEnd);

        QJsonParseError error{};
        const QJsonDocument document = QJsonDocument::fromJson(body, &error);
        if (error.error != QJsonParseError::NoError) {
            qWarning("[WARN] LSP %s: битый JSON (%s)", qUtf8Printable(m_config.languageId),
                     qUtf8Printable(error.errorString()));
            continue;
        }
        if (!document.isObject())
            continue;
        ++m_received;
        handleMessage(document.object());
    }
}

void LspClient::handleMessage(const QJsonObject &message)
{
    const QString method = message.value(QStringLiteral("method")).toString();
    const QJsonValue id = message.value(QStringLiteral("id"));

    if (!method.isEmpty()) {
        // Запрос сервера (есть id) или уведомление (без id).
        if (id.isUndefined() || id.isNull())
            handleNotification(message);
        else
            handleServerRequest(message);
        return;
    }
    handleResponse(message);
}

void LspClient::handleResponse(const QJsonObject &response)
{
    const int id = response.value(QStringLiteral("id")).toInt(-1);
    const QString method = m_requests.take(id);
    if (method.isEmpty())
        return;

    if (response.contains(QStringLiteral("error"))) {
        const QJsonObject error = response.value(QStringLiteral("error")).toObject();
        qWarning("[WARN] LSP %s: %s → %s", qUtf8Printable(m_config.languageId),
                 qUtf8Printable(method),
                 qUtf8Printable(error.value(QStringLiteral("message")).toString()));
        if (method == QLatin1String("initialize")) {
            fail(QStringLiteral("initialize отклонён: %1")
                     .arg(error.value(QStringLiteral("message")).toString()));
            return;
        }
        // Неудачный запрос токенов не должен оставить файл «в полёте» навсегда:
        // иначе следующие правки уже не запросят токены вообще.
        // Отказ диагностики: previousResultId сервер не признал (документ
        // переоткрывали, он перезапускался) — следующий запрос будет без него.
        if (method == QLatin1String("textDocument/diagnostic")) {
            finishDiagnosticsRequest(id, true);
            return;
        }
        if (method.startsWith(QLatin1String("textDocument/semanticTokens"))) {
            const QString path = m_requestPaths.take(id);
            m_requestVersions.remove(id);
            if (m_tokenRequests.value(path) == id)
                m_tokenRequests.remove(path);
            // Дельта не удалась — следующий запрос будет полным.
            m_tokenData.remove(path);
            m_tokenResultIds.remove(path);
            if (m_tokenRefetch.remove(path))
                requestSemanticTokens(path);
        }
        // Отказ быстрых правок — тоже ответ: без него вызвавший ждал бы сигнала,
        // которого уже не будет.
        // Отказ поиска по имени — тоже ответ: иначе агент ждал бы сигнала,
        // которого уже не будет.
        if (method == QLatin1String("workspace/symbol"))
            emit workspaceSymbolsResult(m_symbolQuery, QVariantList{});
        // Отказ карты файла — тоже ответ; но вызывающему мало пустого списка
        // (он не отличил бы его от «объявлений нет»), поэтому сигнала нет
        // вовсе: file_skeleton дождётся своего таймаута и возьмёт свою карту.
        if (method == QLatin1String("textDocument/documentSymbol")) {
            m_requestPaths.remove(id);
            m_requestVersions.remove(id);
        }
        if (method == QLatin1String("textDocument/codeAction") ||
            method == QLatin1String("codeAction/resolve") ||
            method == QLatin1String("workspace/executeCommand")) {
            const QString path = m_requestPaths.take(id);
            m_requestVersions.remove(id);
            const QVariantMap context = m_requestContexts.take(id);
            const int line = context.value(QStringLiteral("line")).toInt();
            const int character = context.value(QStringLiteral("character")).toInt();
            const QString message = error.value(QStringLiteral("message")).toString();
            if (method == QLatin1String("textDocument/codeAction")) {
                emit codeActionsResult(path, line, character, QVariantList{});
            } else {
                QVariantMap out;
                out.insert(QStringLiteral("available"), false);
                out.insert(QStringLiteral("message"),
                           QStringLiteral("%1: %2").arg(method, message));
                emit codeActionEditResult(path, line, character, out);
            }
        }
        // Отказ иерархии вызовов — тоже ответ: без него агент ждал бы сигнала,
        // которого уже не будет, и шаг стоял бы до таймаута.
        if (method == QLatin1String("textDocument/prepareCallHierarchy") ||
            method == QLatin1String("callHierarchy/incomingCalls") ||
            method == QLatin1String("callHierarchy/outgoingCalls")) {
            const QString path = m_requestPaths.take(id);
            m_requestVersions.remove(id);
            m_callItems.remove(id);
            const QVariantMap context = m_requestContexts.take(id);
            QVariantMap out;
            out.insert(QStringLiteral("available"), false);
            out.insert(QStringLiteral("message"),
                       QStringLiteral("%1: %2").arg(
                           method, error.value(QStringLiteral("message")).toString()));
            out.insert(QStringLiteral("direction"),
                       context.value(QStringLiteral("outgoing")).toBool()
                           ? QStringLiteral("outgoing")
                           : QStringLiteral("incoming"));
            emit callHierarchyResult(path, context.value(QStringLiteral("line")).toInt(),
                                     context.value(QStringLiteral("character")).toInt(), out);
        }
        return;
    }

    const QJsonValue resultValue = response.value(QStringLiteral("result"));
    const QJsonObject result = resultValue.toObject();
    if (method == QLatin1String("initialize")) {
        handleInitializeResult(result);
        // initialized — уведомление, после которого сервер начинает работать
        // с документами; только с этого момента didOpen имеет смысл.
        sendNotification(QStringLiteral("initialized"));
        m_ready = true;
        m_status = QStringLiteral("работает");
        qInfo("[INFO] LSP %s ready tokens=%d", qUtf8Printable(m_config.languageId),
              int(m_tokenTypes.size()));
        emit ready();
    } else if (method == QLatin1String("textDocument/semanticTokens/full") ||
               method == QLatin1String("textDocument/semanticTokens/full/delta")) {
        handleSemanticTokensResponse(id, result);
    } else if (method == QLatin1String("textDocument/hover")) {
        handleHoverResponse(id, resultValue);
    } else if (method == QLatin1String("textDocument/definition")) {
        handleDefinitionResponse(id, resultValue);
    } else if (method == QLatin1String("textDocument/implementation")) {
        handleImplementationResponse(id, resultValue);
    } else if (method == QLatin1String("textDocument/typeDefinition")) {
        handleTypeDefinitionResponse(id, resultValue);
    } else if (method == QLatin1String("textDocument/references")) {
        handleReferencesResponse(id, resultValue);
    } else if (method == QLatin1String("workspace/symbol")) {
        // Ответ без диапазона (только файл) — тоже ответ: такое место
        // сводится к пути без строки (см. symbolsFrom).
        emit workspaceSymbolsResult(m_symbolQuery, symbolsFrom(resultValue));
    } else if (method == QLatin1String("textDocument/documentSymbol")) {
        // Карта файла: путь помним из запроса — в ответе его нет.
        const QString path = m_requestPaths.take(id);
        m_requestVersions.remove(id);
        emit documentSymbolsResult(path, documentSymbolsFrom(resultValue));
    } else if (method == QLatin1String("textDocument/completion")) {
        handleCompletionResponse(id, resultValue);
    } else if (method == QLatin1String("textDocument/signatureHelp")) {
        handleSignatureHelpResponse(id, resultValue);
    } else if (method == QLatin1String("textDocument/inlayHint")) {
        handleInlayHintsResponse(id, resultValue);
    } else if (method == QLatin1String("textDocument/prepareRename")) {
        handlePrepareRenameResponse(id, resultValue);
    } else if (method == QLatin1String("textDocument/rename")) {
        handleRenameResponse(id, resultValue);
    } else if (method == QLatin1String("textDocument/rangeFormatting")) {
        handleRangeFormattingResponse(id, resultValue);
    } else if (method == QLatin1String("textDocument/formatting")) {
        handleFormattingResponse(id, resultValue);
    } else if (method == QLatin1String("textDocument/codeAction")) {
        handleCodeActionsResponse(id, resultValue);
    } else if (method == QLatin1String("textDocument/prepareCallHierarchy")) {
        handleCallHierarchyPrepareResponse(id, resultValue);
    } else if (method == QLatin1String("callHierarchy/incomingCalls")) {
        handleCallsResponse(id, resultValue, false);
    } else if (method == QLatin1String("callHierarchy/outgoingCalls")) {
        handleCallsResponse(id, resultValue, true);
    } else if (method == QLatin1String("codeAction/resolve") ||
               method == QLatin1String("workspace/executeCommand")) {
        handleCodeActionEditResponse(id, method, resultValue);
    } else if (method == QLatin1String("textDocument/diagnostic")) {
        handleDiagnosticsResponse(id, resultValue);
    }
}

void LspClient::handleInitializeResult(const QJsonObject &result)
{
    const QJsonObject capabilities = result.value(QStringLiteral("capabilities")).toObject();
    // Кодировка позиций: клиент не объявляет utf-8, поэтому сервер обязан
    // считать в UTF-16 — тогда индексы совпадают с QString и QTextDocument.
    const QString encoding = capabilities.value(QStringLiteral("positionEncoding")).toString();
    if (!encoding.isEmpty() && encoding != QLatin1String("utf-16"))
        qWarning("[WARN] LSP %s: positionEncoding=%s, ожидался utf-16",
                 qUtf8Printable(m_config.languageId), qUtf8Printable(encoding));

    const QJsonObject semantic =
        capabilities.value(QStringLiteral("semanticTokensProvider")).toObject();
    const QJsonObject legend = semantic.value(QStringLiteral("legend")).toObject();
    m_tokenTypes.clear();
    const QJsonArray types = legend.value(QStringLiteral("tokenTypes")).toArray();
    m_tokenTypes.reserve(types.size());
    for (const QJsonValue &value : types)
        m_tokenTypes.append(value.toString());
    m_tokenModifiers.clear();
    const QJsonArray modifiers = legend.value(QStringLiteral("tokenModifiers")).toArray();
    m_tokenModifiers.reserve(modifiers.size());
    for (const QJsonValue &value : modifiers)
        m_tokenModifiers.append(value.toString());

    // Синхронизация документов. По спеке это число, но бывает и объект с
    // полем change; значение 0 (None) серверы почти не отдают — трактуем его
    // как полную, чтобы правки вообще доходили до сервера.
    const QJsonValue sync = capabilities.value(QStringLiteral("textDocumentSync"));
    int syncKind = 1;
    if (sync.isDouble())
        syncKind = sync.toInt();
    else if (sync.isObject())
        syncKind = sync.toObject().value(QStringLiteral("change")).toInt(1);
    m_syncKind = syncKind == 2 ? 2 : 1;

    // Форму full сервер может отдать и просто true (без delta).
    const QJsonValue fullProvider = semantic.value(QStringLiteral("full"));
    m_semanticDelta =
        fullProvider.isObject() && fullProvider.toObject().value(QStringLiteral("delta")).toBool();

    // Возможности, по которым агент выбирает инструмент (см. supportsReferences):
    // без них запрос ушёл бы в пустоту, а молчание вернулось бы как «нет».
    m_referencesProvider =
        providerEnabled(capabilities.value(QStringLiteral("referencesProvider")));
    // Реализация и тип: у clangd объявлены bool, у части серверов — объектом.
    // Сервер вправе уметь одно и не уметь другого, поэтому признаки отдельные.
    m_implementationProvider =
        providerEnabled(capabilities.value(QStringLiteral("implementationProvider")));
    m_typeDefinitionProvider =
        providerEnabled(capabilities.value(QStringLiteral("typeDefinitionProvider")));
    m_workspaceSymbolProvider =
        providerEnabled(capabilities.value(QStringLiteral("workspaceSymbolProvider")));
    // Карта файла: в спеке documentSymbolProvider — bool или DocumentSymbolOptions.
    m_documentSymbolProvider =
        providerEnabled(capabilities.value(QStringLiteral("documentSymbolProvider")));
    // Диагностика: в 3.17 это diagnosticProvider (по запросу), в чужих
    // реализациях встречается diagnosticsProvider — читаем оба имени.
    // Признак — только про запрос: push-диагностика приходит и без него
    // (живой qmlls 6.12 не объявляет diagnosticProvider, но присылает
    // publishDiagnostics).
    m_pullDiagnostics = providerEnabled(capabilities.value(QStringLiteral("diagnosticProvider"))) ||
                        providerEnabled(capabilities.value(QStringLiteral("diagnosticsProvider")));
    m_signatureHelpProvider =
        providerEnabled(capabilities.value(QStringLiteral("signatureHelpProvider")));
    m_inlayHintProvider = providerEnabled(capabilities.value(QStringLiteral("inlayHintProvider")));
    m_renameProvider = providerEnabled(capabilities.value(QStringLiteral("renameProvider")));
    m_rangeFormattingProvider =
        providerEnabled(capabilities.value(QStringLiteral("documentRangeFormattingProvider")));
    // Форматирование всего файла: отдельный признак от диапазонного — сервер
    // вправе уметь одно и не уметь другого.
    m_formattingProvider =
        providerEnabled(capabilities.value(QStringLiteral("documentFormattingProvider")));
    // Быстрые правки: provider — bool или объект с resolveProvider (у clangd
    // объект: правки приходят сразу с edit, resolve нужен чужим серверам).
    const QJsonValue codeAction = capabilities.value(QStringLiteral("codeActionProvider"));
    m_codeActionProvider = providerEnabled(codeAction);
    m_codeActionResolve = codeAction.toObject().value(QStringLiteral("resolveProvider")).toBool();
    m_executeCommandProvider =
        providerEnabled(capabilities.value(QStringLiteral("executeCommandProvider")));
    // Иерархия вызовов: сам признак (у clangd — объект {"dynamicRegistration":true}),
    // а incomingCalls — отдельным полем того же объекта: сервер вправе уметь
    // готовить символ и не уметь искать звонки.
    const QJsonValue callHierarchy = capabilities.value(QStringLiteral("callHierarchyProvider"));
    m_callHierarchyProvider = providerEnabled(callHierarchy);
    m_incomingCallsProvider =
        callHierarchy.toObject().value(QStringLiteral("incomingCalls")).toBool(true);
    // Обратный ход объявляется тем же объектом и по умолчанию тоже разрешён:
    // сервер, написавший только {"dynamicRegistration":true}, умеет оба.
    m_outgoingCallsProvider =
        callHierarchy.toObject().value(QStringLiteral("outgoingCalls")).toBool(true);

    qInfo("[INFO] LSP %s sync=%s delta=%s refs=%d pullDiag=%d sig=%d inlay=%d "
          "codeAction=%d resolve=%d exec=%d callHier=%d in=%d out=%d",
          qUtf8Printable(m_config.languageId), m_syncKind == 2 ? "incremental" : "full",
          m_semanticDelta ? "yes" : "no", int(m_referencesProvider), int(m_pullDiagnostics),
          int(m_signatureHelpProvider), int(m_inlayHintProvider), int(m_codeActionProvider),
          int(m_codeActionResolve), int(m_executeCommandProvider), int(m_callHierarchyProvider),
          int(m_incomingCallsProvider), int(m_outgoingCallsProvider));
}

void LspClient::handleNotification(const QJsonObject &notification)
{
    const QString method = notification.value(QStringLiteral("method")).toString();
    const QJsonObject params = notification.value(QStringLiteral("params")).toObject();

    if (method == QLatin1String("textDocument/publishDiagnostics")) {
        handleDiagnostics(params);
    } else if (method == QLatin1String("window/showMessage")) {
        const QString text = params.value(QStringLiteral("message")).toString();
        if (!text.isEmpty())
            emit message(text);
    } else if (method == QLatin1String("window/logMessage")) {
        qInfo("[INFO] LSP %s log: %s", qUtf8Printable(m_config.languageId),
              qUtf8Printable(params.value(QStringLiteral("message")).toString()));
    }
}

void LspClient::handleServerRequest(const QJsonObject &request)
{
    // Запросы сервера: на часть из них нужен ответ, иначе он ждёт и не шлёт
    // диагностику. Отвечаем пустым результатом, кроме тех, где спека требует
    // форму ответа.
    const QString method = request.value(QStringLiteral("method")).toString();
    const QJsonValue id = request.value(QStringLiteral("id"));

    QJsonObject reply;
    reply.insert(QStringLiteral("id"), id);

    if (method == QLatin1String("workspace/configuration")) {
        // По одному значению на каждый запрошенный раздел. Для разделов, о
        // которых у клиента есть мнение (validate у css/html/javascript),
        // отдаём дефолты; остальным — null, то есть «провайдер не отвечает».
        const QJsonArray items = request.value(QStringLiteral("params"))
                                     .toObject()
                                     .value(QStringLiteral("items"))
                                     .toArray();
        QJsonArray values;
        for (int i = 0; i < items.size(); ++i) {
            const QString section =
                items.at(i).toObject().value(QStringLiteral("section")).toString();
            values.append(configurationFor(section));
        }
        reply.insert(QStringLiteral("result"), values);
    } else if (method == QLatin1String("workspace/workspaceFolders")) {
        QJsonObject folder;
        folder.insert(QStringLiteral("uri"), m_rootUri);
        folder.insert(QStringLiteral("name"), QFileInfo(m_rootPath).fileName());
        QJsonArray folders;
        folders.append(folder);
        reply.insert(QStringLiteral("result"), folders);
    } else if (method == QLatin1String("client/registerCapability") ||
               method == QLatin1String("client/unregisterCapability") ||
               method == QLatin1String("window/workDoneProgress/create")) {
        reply.insert(QStringLiteral("result"), QJsonValue::Null);
    } else {
        reply.insert(QStringLiteral("result"), QJsonValue::Null);
    }

    sendMessage(reply);
}

void LspClient::handleDiagnostics(const QJsonObject &params)
{
    const QString uri = params.value(QStringLiteral("uri")).toString();
    const QString path = QUrl(uri).toLocalFile();
    if (path.isEmpty())
        return;

    const QVariantList items =
        diagnosticItems(params.value(QStringLiteral("diagnostics")).toArray());
    qInfo("[INFO] LSP %s diagnostics=%d file=%s", qUtf8Printable(m_config.languageId),
          int(items.size()), qUtf8Printable(QFileInfo(path).fileName()));
    emit diagnostics(path, items);
}

// Ответ на textDocument/diagnostic. Форма DocumentDiagnosticReport:
// {kind:"full", resultId, items:[…]} или {kind:"unchanged", resultId}.
// «unchanged» — не пустота: это «с прошлого раза ничего не поменялось»,
// и прежние строки в модели остаются как есть.
void LspClient::handleDiagnosticsResponse(int id, const QJsonValue &result)
{
    const QString path = m_requestPaths.value(id);
    const QJsonObject report = result.toObject();
    const QString kind = report.value(QStringLiteral("kind")).toString();
    const QString resultId = report.value(QStringLiteral("resultId")).toString();
    if (!path.isEmpty() && !resultId.isEmpty())
        m_diagResultIds.insert(path, resultId);

    if (kind == QLatin1String("full")) {
        const QVariantList items = diagnosticItems(report.value(QStringLiteral("items")).toArray());
        qInfo("[INFO] LSP %s diagnostics=%d (pull) file=%s",
              qUtf8Printable(m_config.languageId), int(items.size()),
              qUtf8Printable(QFileInfo(path).fileName()));
        emit diagnostics(path, items);
        // Агенту — только ответ на его запрос: по diagnostics() он путался бы
        // с push, который приходит от сервера сам (см. ChatController).
        emit pullDiagnostics(path, items);
    } else if (!kind.isEmpty() && kind != QLatin1String("unchanged")) {
        // Другая форма (например, RelatedFullDocumentDiagnosticReport): списка
        // в ней нет в ожидаемом месте — без строки в логе это выглядело бы как
        // «сервер промолчал».
        qWarning("[WARN] LSP %s: diagnostic kind=%s", qUtf8Printable(m_config.languageId),
                 qUtf8Printable(kind));
    }
    finishDiagnosticsRequest(id, false);
}

void LspClient::finishDiagnosticsRequest(int id, bool dropResultId)
{
    const QString path = m_requestPaths.take(id);
    m_requestVersions.remove(id);
    if (path.isEmpty())
        return;
    if (m_diagRequests.value(path) == id)
        m_diagRequests.remove(path);
    // resultId сервер не принял: следующий запрос уйдёт без previousResultId.
    if (dropResultId)
        m_diagResultIds.remove(path);
    // Пока сервер думал, диагностику просили ещё раз: спрашиваем снова —
    // иначе последняя правка осталась бы без ответа.
    if (m_diagRefetch.remove(path))
        requestDiagnostics(path);
}

QVariantList LspClient::diagnosticItems(const QJsonArray &entries) const
{
    QVariantList items;
    items.reserve(entries.size());
    for (const QJsonValue &value : entries) {
        const QJsonObject diagnostic = value.toObject();
        const QJsonObject range = diagnostic.value(QStringLiteral("range")).toObject();
        const QJsonObject start = range.value(QStringLiteral("start")).toObject();
        const QJsonObject end = range.value(QStringLiteral("end")).toObject();
        const QJsonValue code = diagnostic.value(QStringLiteral("code"));

        QVariantMap item;
        item.insert(QStringLiteral("line"), start.value(QStringLiteral("line")).toInt());
        item.insert(QStringLiteral("character"), start.value(QStringLiteral("character")).toInt());
        item.insert(QStringLiteral("endLine"), end.value(QStringLiteral("line")).toInt());
        item.insert(QStringLiteral("endCharacter"), end.value(QStringLiteral("character")).toInt());
        // severity по спеке: 1 ошибка, 2 предупреждение, 3 информация, 4 подсказка.
        // Сервер вправе не прислать поле — тогда это информация.
        const int severity = diagnostic.value(QStringLiteral("severity")).toInt(3);
        item.insert(QStringLiteral("severity"), severity);
        item.insert(QStringLiteral("message"), diagnostic.value(QStringLiteral("message")).toString());
        item.insert(QStringLiteral("source"), diagnostic.value(QStringLiteral("source")).toString());
        item.insert(QStringLiteral("code"), code.isString() ? code.toString()
                                                            : QString::number(code.toInt()));
        items.append(item);
    }
    return items;
}

void LspClient::handleSemanticTokensResponse(int id, const QJsonObject &result)
{
    const QString path = m_requestPaths.take(id);
    m_requestVersions.remove(id);
    if (path.isEmpty())
        return;
    if (m_tokenRequests.value(path) == id)
        m_tokenRequests.remove(path);

    // Ответ на delta-запрос может быть и полным (SemanticTokens | SemanticTokens-
    // Delta), поэтому смотрим на форму, а не на метод: edits — дельта к прошлому
    // data, data — новый полный набор.
    QJsonArray data;
    const QJsonValue editsValue = result.value(QStringLiteral("edits"));
    if (editsValue.isArray() && m_tokenData.contains(path)) {
        data = m_tokenData.value(path);
        const QJsonArray edits = editsValue.toArray();
        for (const QJsonValue &value : edits) {
            const QJsonObject edit = value.toObject();
            const int start = qBound(0, edit.value(QStringLiteral("start")).toInt(), data.size());
            const int deleteCount =
                qBound(0, edit.value(QStringLiteral("deleteCount")).toInt(), data.size() - start);
            const QJsonArray insert = edit.value(QStringLiteral("data")).toArray();
            for (int i = 0; i < deleteCount; ++i)
                data.removeAt(start);
            // Вставляем с конца, иначе порядок чисел в data перевернётся.
            for (int i = insert.size() - 1; i >= 0; --i)
                data.insert(start, insert.at(i));
        }
    } else {
        data = result.value(QStringLiteral("data")).toArray();
    }

    // resultId — билет на следующую дельту: без него серверу нечего править,
    // и следующий запрос будет полным.
    const QString resultId = result.value(QStringLiteral("resultId")).toString();
    m_tokenData.insert(path, data);
    if (resultId.isEmpty())
        m_tokenResultIds.remove(path);
    else
        m_tokenResultIds.insert(path, resultId);

    const QVariantList tokens = decodeSemanticData(data);
    qInfo("[INFO] LSP %s tokens=%d file=%s", qUtf8Printable(m_config.languageId),
          int(tokens.size()), qUtf8Printable(QFileInfo(path).fileName()));
    emit semanticTokens(path, tokens);

    // Пока запрос был в полёте, документ успел измениться — спрашиваем снова.
    if (m_tokenRefetch.remove(path))
        requestSemanticTokens(path);
}

QVariantList LspClient::decodeSemanticData(const QJsonArray &data) const
{
    // data — плоский массив пятёрок: [Δline, Δstart, длина, тип, модификаторы].
    // Δline и Δstart относительны предыдущего токена (start — от начала строки
    // при Δline > 0), поэтому собираем по порядку.
    QVariantList tokens;
    tokens.reserve(data.size() / 5);
    int line = 0;
    int character = 0;
    for (int i = 0; i + 4 < data.size(); i += 5) {
        const int deltaLine = data.at(i).toInt();
        const int deltaStart = data.at(i + 1).toInt();
        const int length = data.at(i + 2).toInt();
        const int typeIndex = data.at(i + 3).toInt();
        const int modifierBits = data.at(i + 4).toInt();
        if (deltaLine == 0)
            character += deltaStart;
        else {
            line += deltaLine;
            character = deltaStart;
        }
        if (length <= 0 || typeIndex < 0 || typeIndex >= m_tokenTypes.size())
            continue;

        QStringList modifiers;
        for (int bit = 0; bit < m_tokenModifiers.size(); ++bit) {
            // 1u, а не 1: сдвиг в знаковый бит (>= 31) — неопределённое
            // поведение, а длину списка модификаторов задаёт сервер.
            if (bit < 32 && (quint32(modifierBits) & (1u << bit)))
                modifiers.append(m_tokenModifiers.at(bit));
        }

        QVariantMap token;
        token.insert(QStringLiteral("line"), line);
        token.insert(QStringLiteral("character"), character);
        token.insert(QStringLiteral("length"), length);
        token.insert(QStringLiteral("type"), m_tokenTypes.at(typeIndex));
        token.insert(QStringLiteral("modifiers"), modifiers);
        tokens.append(token);
    }
    return tokens;
}

void LspClient::handleHoverResponse(int id, const QJsonValue &result)
{
    const QString path = m_requestPaths.take(id);
    const bool fresh = responseIsFresh(id, path);
    m_requestVersions.remove(id);
    if (path.isEmpty() || !fresh)
        return;
    // Позицию возвращаем ту, о которой спрашивали: QML по ней решает,
    // показывать ли подсказку (мышь уже могла уехать).
    const QVariantMap context = m_requestContexts.take(id);
    const int line = context.value(QStringLiteral("line")).toInt();
    const int character = context.value(QStringLiteral("character")).toInt();
    const QString text = hoverTextFrom(result.toObject().value(QStringLiteral("contents")));
    emit hoverResult(path, line, character, text);
}

bool LspClient::takeLocationAnswer(int id, const QJsonValue &result, QString *path, int *line,
                                   int *character, QVariantList *locations)
{
    *path = m_requestPaths.take(id);
    const bool fresh = responseIsFresh(id, *path);
    m_requestVersions.remove(id);
    // Позицию помним из запроса: по ней вызывающий решает, к какому месту
    // относится ответ (редактор мог спросить уже про другое).
    const QVariantMap context = m_requestContexts.take(id);
    if (path->isEmpty() || !fresh)
        return false;
    *line = context.value(QStringLiteral("line")).toInt();
    *character = context.value(QStringLiteral("character")).toInt();
    *locations = locationsFrom(result);
    return true;
}

void LspClient::handleDefinitionResponse(int id, const QJsonValue &result)
{
    QString path;
    int line = 0;
    int character = 0;
    QVariantList locations;
    if (!takeLocationAnswer(id, result, &path, &line, &character, &locations))
        return;
    emit definitionResult(path, line, character, locations);
}

void LspClient::handleImplementationResponse(int id, const QJsonValue &result)
{
    QString path;
    int line = 0;
    int character = 0;
    QVariantList locations;
    if (!takeLocationAnswer(id, result, &path, &line, &character, &locations))
        return;
    emit implementationResult(path, line, character, locations);
}

void LspClient::handleTypeDefinitionResponse(int id, const QJsonValue &result)
{
    QString path;
    int line = 0;
    int character = 0;
    QVariantList locations;
    if (!takeLocationAnswer(id, result, &path, &line, &character, &locations))
        return;
    emit typeDefinitionResult(path, line, character, locations);
}

void LspClient::handleReferencesResponse(int id, const QJsonValue &result)
{
    const QString path = m_requestPaths.take(id);
    const bool fresh = responseIsFresh(id, path);
    m_requestVersions.remove(id);
    if (path.isEmpty() || !fresh)
        return;
    // Позицию возвращаем ту, о которой спрашивали: по ней вызывающий отличает
    // свой ответ от чужого (редактор мог спросить про другое место).
    const QVariantMap context = m_requestContexts.take(id);
    const int line = context.value(QStringLiteral("line")).toInt();
    const int character = context.value(QStringLiteral("character")).toInt();
    const QVariantList locations = locationsFrom(result);
    qInfo("[INFO] LSP %s references=%d file=%s", qUtf8Printable(m_config.languageId),
          int(locations.size()), qUtf8Printable(QFileInfo(path).fileName()));
    emit referencesResult(path, line, character, locations);
}

void LspClient::handleCompletionResponse(int id, const QJsonValue &result)
{
    const QString path = m_requestPaths.take(id);
    const bool fresh = responseIsFresh(id, path);
    m_requestVersions.remove(id);
    if (path.isEmpty() || !fresh)
        return;
    // Позицию возвращаем ту, о которой спрашивали: по ней попап понимает, от
    // какого места считать набранный префикс.
    const QVariantMap context = m_requestContexts.take(id);
    const int line = context.value(QStringLiteral("line")).toInt();
    const int character = context.value(QStringLiteral("character")).toInt();
    const QVariantList items = completionItemsFrom(result);
    qInfo("[INFO] LSP %s completion=%d file=%s", qUtf8Printable(m_config.languageId),
          int(items.size()), qUtf8Printable(QFileInfo(path).fileName()));
    emit completionResult(path, line, character, items);
}

void LspClient::handleSignatureHelpResponse(int id, const QJsonValue &result)
{
    const QString path = m_requestPaths.take(id);
    const bool fresh = responseIsFresh(id, path);
    m_requestVersions.remove(id);
    if (path.isEmpty() || !fresh)
        return;
    // Позиция возвращается та, о которой спрашивали: попап живёт только пока
    // каретка в том же месте вызова.
    const QVariantMap context = m_requestContexts.take(id);
    const int line = context.value(QStringLiteral("line")).toInt();
    const int character = context.value(QStringLiteral("character")).toInt();
    const QVariantMap help = signatureHelpFrom(result);
    emit signatureHelpResult(path, line, character, help);
}

void LspClient::handleInlayHintsResponse(int id, const QJsonValue &result)
{
    const QString path = m_requestPaths.take(id);
    const bool fresh = responseIsFresh(id, path);
    m_requestVersions.remove(id);
    if (path.isEmpty() || !fresh)
        return;
    const QVariantList hints = inlayHintsFrom(result);
    emit inlayHintsResult(path, hints);
}

void LspClient::handlePrepareRenameResponse(int id, const QJsonValue &result)
{
    const QString path = m_requestPaths.take(id);
    const bool fresh = responseIsFresh(id, path);
    m_requestVersions.remove(id);
    if (path.isEmpty() || !fresh)
        return;
    const QVariantMap context = m_requestContexts.take(id);
    emit prepareRenameResult(path, context.value(QStringLiteral("line")).toInt(),
                             context.value(QStringLiteral("character")).toInt(),
                             prepareRenameFrom(result));
}

void LspClient::handleRenameResponse(int id, const QJsonValue &result)
{
    const QString path = m_requestPaths.take(id);
    const bool fresh = responseIsFresh(id, path);
    m_requestVersions.remove(id);
    if (path.isEmpty() || !fresh)
        return;
    const QVariantMap context = m_requestContexts.take(id);
    emit renameResult(path, context.value(QStringLiteral("line")).toInt(),
                      context.value(QStringLiteral("character")).toInt(),
                      workspaceEditFrom(result));
}

void LspClient::handleRangeFormattingResponse(int id, const QJsonValue &result)
{
    const QString path = m_requestPaths.take(id);
    const bool fresh = responseIsFresh(id, path);
    m_requestVersions.remove(id);
    if (path.isEmpty() || !fresh)
        return;
    // null — сервер нечего менять: это не ошибка, правок просто нет.
    const QVariantList edits =
        result.isArray() ? textEditsFrom(result.toArray()) : QVariantList{};
    emit rangeFormattingResult(path, edits);
}

void LspClient::handleFormattingResponse(int id, const QJsonValue &result)
{
    const QString path = m_requestPaths.take(id);
    const bool fresh = responseIsFresh(id, path);
    m_requestVersions.remove(id);
    if (path.isEmpty() || !fresh)
        return;
    // null — сервер нечего менять (файл уже выровнен): это не ошибка.
    const QVariantList edits =
        result.isArray() ? textEditsFrom(result.toArray()) : QVariantList{};
    emit formattingResult(path, edits);
}

void LspClient::handleCodeActionsResponse(int id, const QJsonValue &result)
{
    const QString path = m_requestPaths.take(id);
    const bool fresh = responseIsFresh(id, path);
    m_requestVersions.remove(id);
    if (path.isEmpty() || !fresh)
        return;
    const QVariantMap context = m_requestContexts.take(id);
    const int line = context.value(QStringLiteral("line")).toInt();
    const int character = context.value(QStringLiteral("character")).toInt();
    if (!result.isArray()) {
        // null — действий нет, это не ошибка.
        m_codeActions.insert(codeActionKey(path, line, character), QVector<QJsonObject>{});
        emit codeActionsResult(path, line, character, QVariantList{});
        return;
    }
    QVector<QJsonObject> actions;
    const QVariantList items = codeActionsFrom(result.toArray(), &actions);
    m_codeActions.insert(codeActionKey(path, line, character), actions);
    qInfo("[INFO] LSP %s codeActions=%d file=%s", qUtf8Printable(m_config.languageId),
          int(items.size()), qUtf8Printable(QFileInfo(path).fileName()));
    emit codeActionsResult(path, line, character, items);
}

// Ответ на prepareCallHierarchy: сервер называет символ в позиции (или
// несколько — перегрузки). Берём первый и сразу спрашиваем про вызовы:
// агенту нужен ответ «кто зовёт» / «кого зовёт», а не список символов.
void LspClient::handleCallHierarchyPrepareResponse(int id, const QJsonValue &result)
{
    const QString path = m_requestPaths.take(id);
    const bool fresh = responseIsFresh(id, path);
    m_requestVersions.remove(id);
    if (path.isEmpty() || !fresh)
        return;
    const QVariantMap context = m_requestContexts.take(id);
    const int line = context.value(QStringLiteral("line")).toInt();
    const int character = context.value(QStringLiteral("character")).toInt();
    const bool outgoing = context.value(QStringLiteral("outgoing")).toBool();
    const auto directionName = [outgoing] {
        return outgoing ? QStringLiteral("outgoing") : QStringLiteral("incoming");
    };

    QJsonObject item;
    if (result.isArray()) {
        // Пустой массив — символа в позиции нет: сервер честно ответил, что
        // спрашивать некого.
        const QJsonArray items = result.toArray();
        if (!items.isEmpty())
            item = items.at(0).toObject();
    } else if (result.isObject()) {
        // Часть серверов отвечает одним item вместо массива.
        item = result.toObject();
    }

    QVariantMap out;
    out.insert(QStringLiteral("direction"), directionName());
    if (item.value(QStringLiteral("name")).toString().isEmpty()) {
        out.insert(QStringLiteral("available"), false);
        out.insert(QStringLiteral("message"),
                   QStringLiteral("в этой позиции символа нет: call_hierarchy спрашивает имя "
                                  "под курсором (строка и колонка с 1)"));
        emit callHierarchyResult(path, line, character, out);
        return;
    }
    const bool supported = outgoing ? supportsOutgoingCalls() : supportsIncomingCalls();
    if (!supported) {
        out.insert(QStringLiteral("available"), false);
        out.insert(QStringLiteral("message"),
                   outgoing
                       ? QStringLiteral("сервер умеет готовить символ, но не умеет искать "
                                        "исходящие вызовы (callHierarchy/outgoingCalls не "
                                        "объявлен)")
                       : QStringLiteral("сервер умеет готовить символ, но не умеет искать "
                                        "вызовы (callHierarchy/incomingCalls не объявлен)"));
        emit callHierarchyResult(path, line, character, out);
        return;
    }

    // Символ уходит серверу обратно целиком: в нём есть поля, которых мы не
    // понимаем (data, tags), а сервер ищет вызовы именно по ним.
    const int nextId = m_nextId++;
    const QString method = outgoing ? QStringLiteral("callHierarchy/outgoingCalls")
                                    : QStringLiteral("callHierarchy/incomingCalls");
    m_requests.insert(nextId, method);
    m_requestPaths.insert(nextId, path);
    m_requestVersions.insert(nextId, m_versions.value(path));
    m_requestContexts.insert(nextId, QVariantMap{
                                          {QStringLiteral("line"), line},
                                          {QStringLiteral("character"), character},
                                          {QStringLiteral("outgoing"), outgoing},
                                      });
    m_callItems.insert(nextId, item);
    QJsonObject params;
    params.insert(QStringLiteral("item"), item);
    sendRequest(method, params, nextId);
}

void LspClient::handleCallsResponse(int id, const QJsonValue &result, bool outgoing)
{
    const QString path = m_requestPaths.take(id);
    const bool fresh = responseIsFresh(id, path);
    m_requestVersions.remove(id);
    const QJsonObject item = m_callItems.take(id);
    if (path.isEmpty() || !fresh)
        return;
    const QVariantMap context = m_requestContexts.take(id);
    const int line = context.value(QStringLiteral("line")).toInt();
    const int character = context.value(QStringLiteral("character")).toInt();

    QVariantMap out;
    out.insert(QStringLiteral("available"), true);
    out.insert(QStringLiteral("direction"),
               outgoing ? QStringLiteral("outgoing") : QStringLiteral("incoming"));
    out.insert(QStringLiteral("item"), callHierarchyItemFrom(item));
    // У входящих вызовов item лежит в from (кто зовёт), у исходящих — в to
    // (кого зовёт); fromRanges в обоих случаях — места вызова внутри второго
    // символа, поэтому разбор дальше общий.
    const QString itemKey = outgoing ? QStringLiteral("to") : QStringLiteral("from");
    QVariantList calls;
    if (result.isArray()) {
        for (const QJsonValue &entry : result.toArray()) {
            const QJsonObject call = entry.toObject();
            QVariantMap mapped = callHierarchyItemFrom(call.value(itemKey).toObject());
            if (mapped.value(QStringLiteral("name")).toString().isEmpty())
                continue;
            // fromRanges — места внутри вызывающего файла, где стоит вызов.
            // Один файл может звать символ несколько раз: без диапазонов агент
            // пошёл бы читать весь файл.
            QVariantList ranges;
            for (const QJsonValue &rangeValue : call.value(QStringLiteral("fromRanges")).toArray()) {
                const QJsonObject range = rangeValue.toObject();
                const QJsonObject start = range.value(QStringLiteral("start")).toObject();
                const QJsonObject end = range.value(QStringLiteral("end")).toObject();
                ranges.append(QVariantMap{
                    {QStringLiteral("line"), start.value(QStringLiteral("line")).toInt()},
                    {QStringLiteral("character"), start.value(QStringLiteral("character")).toInt()},
                    {QStringLiteral("endLine"), end.value(QStringLiteral("line")).toInt()},
                    {QStringLiteral("endCharacter"),
                     end.value(QStringLiteral("character")).toInt()},
                });
            }
            if (!ranges.isEmpty())
                mapped.insert(QStringLiteral("fromRanges"), ranges);
            calls.append(mapped);
        }
    }
    out.insert(QStringLiteral("calls"), calls);
    qInfo("[INFO] LSP %s %sCalls=%d file=%s", qUtf8Printable(m_config.languageId),
          outgoing ? "outgoing" : "incoming", int(calls.size()),
          qUtf8Printable(QFileInfo(path).fileName()));
    emit callHierarchyResult(path, line, character, out);
}

void LspClient::handleCodeActionEditResponse(int id, const QString &method,
                                             const QJsonValue &result)
{
    const QString path = m_requestPaths.take(id);
    const bool fresh = responseIsFresh(id, path);
    m_requestVersions.remove(id);
    if (path.isEmpty() || !fresh)
        return;
    const QVariantMap context = m_requestContexts.take(id);
    const int line = context.value(QStringLiteral("line")).toInt();
    const int character = context.value(QStringLiteral("character")).toInt();

    if (method == QLatin1String("codeAction/resolve")) {
        const QJsonObject action = result.toObject();
        if (!action.contains(QStringLiteral("edit"))) {
            QVariantMap out;
            out.insert(QStringLiteral("available"), false);
            out.insert(QStringLiteral("message"),
                       QStringLiteral("сервер не досказал правок по codeAction/resolve"));
            emit codeActionEditResult(path, line, character, out);
            return;
        }
        // Второй заход уже без resolve: сервер без edit-а зациклил бы нас.
        sendCodeActionEdit(path, line, character, action, /*allowResolve=*/false);
        return;
    }

    // workspace/executeCommand: ответ — WorkspaceEdit или null (сервер сделал
    // всё сам, править файлы нечего).
    const QJsonObject object = result.toObject();
    if (result.isObject() && (object.contains(QStringLiteral("changes")) ||
                              object.contains(QStringLiteral("documentChanges")))) {
        emit codeActionEditResult(path, line, character, workspaceEditFrom(result));
        return;
    }
    QVariantMap out;
    out.insert(QStringLiteral("available"), false);
    out.insert(QStringLiteral("applied"), true);
    out.insert(QStringLiteral("message"),
               QStringLiteral("сервер выполнил команду %1: файлы не изменились")
                   .arg(context.value(QStringLiteral("command")).toString()));
    emit codeActionEditResult(path, line, character, out);
}

void LspClient::onProcessError(QProcess::ProcessError error)
{
    if (!m_process)
        return;
    if (error == QProcess::FailedToStart)
        fail(QStringLiteral("не удалось запустить %1: %2")
                 .arg(m_config.program, m_process->errorString()));
}

void LspClient::onFinished(int exitCode, QProcess::ExitStatus status)
{
    const bool crashed = status == QProcess::CrashExit;
    const QString reason = crashed
        ? QStringLiteral("сервер %1 упал").arg(QFileInfo(m_config.program).fileName())
        : QStringLiteral("сервер %1 завершился (код %2)")
              .arg(QFileInfo(m_config.program).fileName())
              .arg(exitCode);
    // Плановый stop() сам чистит состояние — здесь только неожиданный выход.
    if (m_stopping)
        return;
    if (m_process)
        fail(reason);
}

void LspClient::fail(const QString &reason)
{
    m_status = reason;
    m_ready = false;
    m_versions.clear();
    m_documentText.clear();
    m_tokenData.clear();
    m_tokenResultIds.clear();
    m_tokenRequests.clear();
    m_tokenRefetch.clear();
    clearPendingRequests();
    m_requests.clear();
    qWarning("[WARN] LSP %s: %s", qUtf8Printable(m_config.languageId), qUtf8Printable(reason));
    emit failed(reason);
}
