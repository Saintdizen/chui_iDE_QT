#include "lsp/LspClient.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QUrl>

#include "lsp/LspJson.h"

using namespace lsp_json;

// Ядро языкового клиента: процесс сервера, рукопожатие, транспорт (Content-Length
// + JSON) и разводка входящих сообщений по обработчикам.
//
// Файл разделён на четыре части по теме — держать 2,7 тыс. строк в одном было
// дороже, чем их читать:
//   LspClient.cpp          — здесь: запуск/остановка, initialize, транспорт,
//                            handleMessage/handleResponse, ошибки процесса;
//   LspClientRequests.cpp  — синхронизация документа и все исходящие запросы;
//   LspClientResponses.cpp — разбор ответов по методам (handle*Response);
//   LspJson.cpp            — JSON протокола → плоские структуры (lsp_json).
// Заголовок LspClient.h один на все четыре: разделение — по единицам
// трансляции, интерфейс класса от этого не менялся.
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
    // Разбор идёт со смещением (offset), а съеденное вырезается один раз в
    // конце: на пачке сообщений (диагностика после открытия файла) remove(0, …)
    // на каждом кадре переписывал бы весь остаток буфера.
    qsizetype offset = 0;
    while (true) {
        const qsizetype headerEnd = m_buffer.indexOf("\r\n\r\n", offset);
        if (headerEnd < 0) {
            // Заголовок не кончается: сервер (или тот, кто говорит вместо него)
            // льёт мусор. Буфер не растим — рамка такого размера уже не
            // сообщение LSP, и держать её в памяти незачем.
            if (m_buffer.size() - offset > kMaxMessageBytes) {
                m_buffer.clear();
                offset = 0;
                fail(QStringLiteral("мусор в потоке: заголовка нет за %1 КБ")
                         .arg(kMaxMessageBytes / 1024));
                return;
            }
            break;
        }

        // Длина тела — данные от чужого процесса, а не от нас. «2147483647»
        // складывалось с длиной заголовка и переполняло int: проверка «тело ещё
        // не пришло» становилась ложной, remove() с отрицательным смещением
        // ничего не удалял, и цикл крутился вечно, занимая поток UI. Поэтому
        // разбор в qint64 и потолок на любую длину.
        qint64 length = -1;
        const QByteArray header = m_buffer.mid(offset, headerEnd - offset);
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
            offset = 0;
            fail(QStringLiteral("ответ сервера без Content-Length"));
            return;
        }
        if (length > kMaxMessageBytes) {
            m_buffer.clear();
            offset = 0;
            fail(QStringLiteral("слишком большое сообщение LSP: %1 байт (потолок %2)")
                     .arg(length)
                     .arg(kMaxMessageBytes));
            return;
        }
        const qsizetype frameEnd = headerEnd + 4 + qsizetype(length);
        if (m_buffer.size() < frameEnd)
            break;

        const QByteArray body = m_buffer.mid(headerEnd + 4, qsizetype(length));
        offset = frameEnd;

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
    if (offset > 0)
        m_buffer.remove(0, offset);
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
