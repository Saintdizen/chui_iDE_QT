#pragma once

// Разбор протокола: JSON языкового сервера → плоские QVariant-структуры,
// которые понимает QML и агент. Всё здесь — чистое преобразование без
// состояния и без процесса, поэтому живёт отдельно от LspClient: у клиента
// свои заботы (процесс, запросы, свежесть ответов), и мешать их с разбором
// чужих ответов незачем. Заголовок внутренний, наружу из src/lsp не выходит.

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

namespace lsp_json {

// Потолок одного сообщения LSP и заодно потолок буфера без законченного
// заголовка. Content-Length приходит от чужого процесса: без потолка сервер
// (или тот, кто отвечает вместо него) держит поток UI в вечном цикле, а
// память — в росте на любое число байт. Самые большие сообщения на практике —
// диагностика и semanticTokens на файл в мегабайт, так что 32 МБ — запас
// на порядок, а не граница возможного.
constexpr qsizetype kMaxMessageBytes = 32 * 1024 * 1024;

// Типы токенов, которые клиент готов раскрасить. Список — обещание серверу:
// он присылает индексы своей легенды, а имена мы знаем из ответа initialize.
// Здесь только то, для чего у LspManager есть цвет; остальное приходит как есть
// и просто не подсвечивается.
extern const char *const kSemanticTokenTypes[23];
extern const char *const kSemanticTokenModifiers[10];

// contents у hover — строка, MarkedString, MarkupContent или массив их.
QString hoverTextFrom(const QJsonValue &contents);

// Возможность сервера из initialize: bool, объект с опциями или ничего.
bool providerEnabled(const QJsonValue &value);

// Ответ на workspace/configuration по разделам, о которых у нас есть мнение.
QJsonValue configurationFor(const QString &section);

// Location | Location[] | LocationLink[] → [{path, line, character, endLine,
// endCharacter}].
QVariantList locationsFrom(const QJsonValue &value);

QString completionKindName(int kind);
QString symbolKindName(int kind);

// SymbolInformation[] | WorkspaceSymbol[] → плоский список для палитры.
QVariantList symbolsFrom(const QJsonValue &value);

// Спуск по дереву DocumentSymbol; наружу нужен только documentSymbolsFrom.
void appendDocumentSymbols(const QJsonArray &level, const QString &container, int depth,
                           QVariantList *symbols);
QVariantList documentSymbolsFrom(const QJsonValue &value);

QVariantMap callHierarchyItemFrom(const QJsonObject &item);

// Сниппет ($1, ${2:имя}) в тексте редактора не годится — оставляем читаемое.
QString plainTextFromSnippet(const QString &snippet);

QVariantMap editFromRange(const QJsonValue &rangeValue, const QString &newText);
QVariantMap itemEditFrom(const QJsonObject &item, const QString &fallbackText);
QVariantList additionalEditsFrom(const QJsonObject &item);
QVariantList completionItemsFrom(const QJsonValue &value);

QString markupTextFrom(const QJsonValue &value);
QString parameterLabelFrom(const QJsonValue &value, const QString &signatureLabel);
QVariantMap signatureHelpFrom(const QJsonValue &value);
QVariantList inlayHintsFrom(const QJsonValue &value);

QVariantList textEditsFrom(const QJsonArray &edits);
QVariantMap prepareRenameFrom(const QJsonValue &value);
QVariantMap workspaceEditFrom(const QJsonValue &value);

QString codeActionKey(const QString &path, int line, int character);
QString codeActionCommandName(const QJsonObject &action);
QJsonValue codeActionCommandArguments(const QJsonObject &action);
QVariantMap codeActionArgumentsEdit(const QJsonObject &action);
QVariantList codeActionsFrom(const QJsonArray &entries, QVector<QJsonObject> *actions);

} // namespace lsp_json
