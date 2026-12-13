#include "lsp/LspJson.h"

#include <QHash>
#include <QUrl>

#include <algorithm>

namespace lsp_json {

const char *const kSemanticTokenTypes[23] = {
    "namespace",    "type",        "class",      "enum",       "interface",
    "struct",       "typeParameter", "parameter", "variable",   "property",
    "enumMember",   "event",       "function",   "method",     "macro",
    "keyword",      "modifier",    "comment",    "string",     "number",
    "regexp",       "operator",    "decorator",
};

const char *const kSemanticTokenModifiers[10] = {
    "declaration", "definition", "readonly", "static", "deprecated",
    "abstract",    "async",      "modification", "documentation", "defaultLibrary",
};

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
               QVariantList{
                   QVariantMap{{QStringLiteral("path"), path}, {QStringLiteral("edits"), edits}}});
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
} // namespace lsp_json
