#include "lsp/LspClient.h"

#include "lsp/LspJson.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QUrl>

using namespace lsp_json;

// Разбор ответов языкового сервера: по одному handle*Response на метод.
// Общая часть у них одна — взять путь запроса, проверить свежесть
// (responseIsFresh), забрать контекст позиции и превратить JSON в плоские
// структуры через lsp_json. Сам JSON разбирается в LspJson.cpp, отправка —
// в LspClientRequests.cpp, транспорт — в LspClient.cpp.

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
