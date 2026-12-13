#include "lsp/LspClient.h"

#include "editor/EditorSettings.h"
#include "lsp/LspJson.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QUrl>

using namespace lsp_json;

// Синхронизация документа с сервером и запросы. Здесь всё, что клиент
// отправляет: didOpen/didChange/didClose/didSave, watched files и по одному
// методу на каждую возможность сервера. Ответы разбираются не здесь —
// см. LspClientResponses.cpp; общий транспорт — в LspClient.cpp.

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
