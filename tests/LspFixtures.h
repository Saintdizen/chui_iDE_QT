// Живые прогоны языковых серверов и заглушка протокола: то, что нужно и
// чату (шаг агента), и тестам LSP. Заголовок без .cpp — функции inline, как
// у помощников; заглушку запускает main, когда CHUI_LSP_STUB задан.
#pragma once

#include "TestSupport.h"

namespace test_support {

// Заглушка языкового сервера. Тест перезапускает сам себя с CHUI_LSP_STUB=1, и
// этот процесс говорит с LspClient теми же рамками Content-Length, что и
// clangd/qmlls. Так проверяется протокол без внешнего сервера и без сети.
//
// Поведение намеренно с перчинкой: на didOpen заглушка сначала сама спрашивает
// клиента про workspace/configuration и шлёт диагностику только после ответа —
// так видно, что клиент отвечает на запросы сервера (иначе тот ждёт и молчит).
inline int runStubLspServer()
{
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly))
        return 1;
    QFile output;
    if (!output.open(stdout, QIODevice::WriteOnly))
        return 1;

    // Режим «битая рамка» — для проверки потолка: Content-Length, который не
    // влезает ни в какой буфер и переполняет int при сложении с длиной
    // заголовка. Никакого тела за ним не будет: клиент обязан отказаться
    // сразу, а не крутиться в вечном цикле и не копить байты.
    if (qEnvironmentVariable("CHUI_LSP_STUB") == QLatin1String("huge")) {
        output.write("Content-Length: 2147483647\r\n\r\n");
        output.flush();
        // Дальше только читаем: после отказа клиент всё равно прощается по
        // протоколу (shutdown/exit). На exit заглушка выходит сама — иначе
        // QProcess пришлось бы убивать, а он пишет об этом в лог.
        while (true) {
            QByteArray header;
            while (!header.endsWith("\r\n\r\n")) {
                const QByteArray line = input.readLine();
                if (line.isEmpty())
                    return 0;
                header += line;
            }
            const int marker = header.toLower().indexOf("content-length:");
            if (marker < 0)
                return 0;
            const int length = header.mid(marker + 15).trimmed().split('\r').first().toInt();
            if (length <= 0)
                return 0;
            if (input.read(length).contains("\"exit\""))
                return 0;
        }
    }

    auto send = [&output](const QJsonObject &message) {
        const QByteArray body = QJsonDocument(message).toJson(QJsonDocument::Compact);
        output.write("Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n");
        output.write(body);
        output.flush();
    };

    // Диагностика с произвольным текстом: тесты по ней видят, что долетело до
    // сервера (эхо didChange), не залезая внутрь клиента.
    auto publish = [&send](const QString &uri, const QString &text) {
        QJsonObject start;
        start.insert(QStringLiteral("line"), 0);
        start.insert(QStringLiteral("character"), 0);
        QJsonObject end;
        end.insert(QStringLiteral("line"), 0);
        end.insert(QStringLiteral("character"), 3);
        QJsonObject range;
        range.insert(QStringLiteral("start"), start);
        range.insert(QStringLiteral("end"), end);
        QJsonObject diagnostic;
        diagnostic.insert(QStringLiteral("range"), range);
        diagnostic.insert(QStringLiteral("severity"), 1);
        diagnostic.insert(QStringLiteral("message"), text);
        diagnostic.insert(QStringLiteral("source"), QStringLiteral("stub"));
        QJsonObject params;
        params.insert(QStringLiteral("uri"), uri);
        params.insert(QStringLiteral("diagnostics"), QJsonArray{diagnostic});
        QJsonObject notification;
        notification.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
        notification.insert(QStringLiteral("method"),
                            QStringLiteral("textDocument/publishDiagnostics"));
        notification.insert(QStringLiteral("params"), params);
        send(notification);
    };

    // Диагностика по запросу: клиент спрашивает её сам после didOpen/didChange,
    // и полный отчёт перебил бы push-эхо, которое проверяют тесты правок.
    // Поэтому без CHUI_LSP_PULL заглушка честно отвечает «unchanged».
    const bool pullEnabled = qEnvironmentVariableIsSet("CHUI_LSP_PULL");
    int pullCount = 0;

    QString pendingUri;
    while (true) {
        QByteArray header;
        while (!header.endsWith("\r\n\r\n")) {
            const QByteArray line = input.readLine();
            if (line.isEmpty())
                return 0;
            header += line;
        }
        const int marker = header.toLower().indexOf("content-length:");
        if (marker < 0)
            return 1;
        const int length = header.mid(marker + 15).trimmed().split('\r').first().toInt();
        QByteArray body;
        while (body.size() < length) {
            const QByteArray chunk = input.read(length - body.size());
            if (chunk.isEmpty())
                return 0;
            body += chunk;
        }

        const QJsonObject message = QJsonDocument::fromJson(body).object();
        const QString method = message.value(QStringLiteral("method")).toString();
        const QJsonValue id = message.value(QStringLiteral("id"));

        if (method == QLatin1String("initialize")) {
            QJsonObject legend;
            legend.insert(QStringLiteral("tokenTypes"),
                          QJsonArray{QStringLiteral("keyword"), QStringLiteral("variable")});
            legend.insert(QStringLiteral("tokenModifiers"), QJsonArray{});
            QJsonObject full;
            full.insert(QStringLiteral("delta"), true);
            QJsonObject semantic;
            semantic.insert(QStringLiteral("legend"), legend);
            semantic.insert(QStringLiteral("full"), full);
            QJsonObject capabilities;
            // Инкрементальная синхронизация и delta-токены: заглушка ведёт себя
            // как сервер, который всё это умеет.
            capabilities.insert(
                QStringLiteral("textDocumentSync"),
                QJsonObject{{QStringLiteral("openClose"), true}, {QStringLiteral("change"), 2}});
            capabilities.insert(QStringLiteral("semanticTokensProvider"), semantic);
            capabilities.insert(QStringLiteral("positionEncoding"), QStringLiteral("utf-16"));
            // Возможности, на которые агент опирается при выборе инструмента:
            // часть объявлена bool, часть — объектом с опциями, как у настоящих
            // серверов (clangd, pylsp); для клиента обе формы — «умеет».
            capabilities.insert(QStringLiteral("referencesProvider"), true);
            // Поиск по имени: отдельно от references — ни позиции, ни открытого
            // документа не нужно, только имя запроса.
            capabilities.insert(QStringLiteral("workspaceSymbolProvider"), true);
            // Карта файла: объявлена объектом, как у части серверов; клиенту
            // довольно самого признака. CHUI_LSP_STUB_NO_DOCSYMBOL — сервер, который
            // карту не умеет: тогда file_skeleton берёт свою (Skeleton).
            capabilities.insert(QStringLiteral("documentSymbolProvider"),
                                QJsonObject{{QStringLiteral("label"), QStringLiteral("chui")}});
            capabilities.insert(QStringLiteral("diagnosticProvider"),
                                QJsonObject{{QStringLiteral("interFileDependencies"), true},
                                            {QStringLiteral("workspaceDiagnostics"), false}});
            capabilities.insert(
                QStringLiteral("signatureHelpProvider"),
                QJsonObject{{QStringLiteral("triggerCharacters"),
                             QJsonArray{QStringLiteral("("), QStringLiteral(",")}}});
            capabilities.insert(QStringLiteral("inlayHintProvider"), true);
            capabilities.insert(QStringLiteral("renameProvider"),
                                QJsonObject{{QStringLiteral("prepareProvider"), true}});
            capabilities.insert(QStringLiteral("documentRangeFormattingProvider"), true);
            // Форматирование всего файла — отдельный признак от диапазонного:
            // клиент обязан читать их по отдельности.
            capabilities.insert(QStringLiteral("documentFormattingProvider"), true);
            // Реализация и тип — отдельные признаки, как у настоящих серверов:
            // clangd объявляет оба, и без них редактор не спросил бы вовсе.
            capabilities.insert(QStringLiteral("implementationProvider"), true);
            capabilities.insert(QStringLiteral("typeDefinitionProvider"),
                                QJsonObject{{QStringLiteral("dynamicRegistration"), true}});
            // Без codeActionProvider агент даже не спросил бы быстрых правок.
            capabilities.insert(QStringLiteral("codeActionProvider"), true);
            // Иерархия вызовов — объектом, как у clangd: клиент обязан понять
            // и такую форму, а без incomingCalls/outgoingCalls направление не
            // спросит. CHUI_LSP_STUB_NO_OUT — сервер, который умеет только «кто
            // зовёт»: на этом проверяется честный отказ второго направления.
            const bool noOutgoing = qEnvironmentVariableIsSet("CHUI_LSP_STUB_NO_OUT");
            capabilities.insert(QStringLiteral("callHierarchyProvider"),
                                QJsonObject{{QStringLiteral("incomingCalls"), true},
                                            {QStringLiteral("outgoingCalls"), !noOutgoing}});
            QJsonObject result;
            result.insert(QStringLiteral("capabilities"), capabilities);
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), result);
            send(response);
        } else if (method == QLatin1String("textDocument/didOpen")) {
            pendingUri = message.value(QStringLiteral("params"))
                             .toObject()
                             .value(QStringLiteral("textDocument"))
                             .toObject()
                             .value(QStringLiteral("uri"))
                             .toString();
            QJsonObject item;
            item.insert(QStringLiteral("section"), QStringLiteral("chui"));
            QJsonObject params;
            params.insert(QStringLiteral("items"), QJsonArray{item});
            QJsonObject request;
            request.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            request.insert(QStringLiteral("id"), 900);
            request.insert(QStringLiteral("method"), QStringLiteral("workspace/configuration"));
            request.insert(QStringLiteral("params"), params);
            send(request);
        } else if (method == QLatin1String("textDocument/didChange")) {
            // Эхо правок: диапазоны (range:...) или полный текст (full).
            const QJsonArray changes = message.value(QStringLiteral("params"))
                                           .toObject()
                                           .value(QStringLiteral("contentChanges"))
                                           .toArray();
            QStringList parts;
            for (const QJsonValue &value : changes) {
                const QJsonObject change = value.toObject();
                const QJsonObject range = change.value(QStringLiteral("range")).toObject();
                if (range.isEmpty()) {
                    parts.append(QStringLiteral("full"));
                    continue;
                }
                const QJsonObject start = range.value(QStringLiteral("start")).toObject();
                const QJsonObject end = range.value(QStringLiteral("end")).toObject();
                parts.append(QStringLiteral("range:%1:%2-%3:%4=%5")
                                 .arg(start.value(QStringLiteral("line")).toInt())
                                 .arg(start.value(QStringLiteral("character")).toInt())
                                 .arg(end.value(QStringLiteral("line")).toInt())
                                 .arg(end.value(QStringLiteral("character")).toInt())
                                 .arg(change.value(QStringLiteral("text")).toString()));
            }
            publish(pendingUri, parts.join(QLatin1Char('|')));
        } else if (method == QLatin1String("workspace/didChangeWatchedFiles")) {
            // Эхо событий файловой системы: тест видит по диагностике и то, что
            // уведомление дошло, и с каким типом. Отвечаем на URI первого
            // изменения — как сервер, который перечитал этот файл.
            const QJsonArray changes = message.value(QStringLiteral("params"))
                                           .toObject()
                                           .value(QStringLiteral("changes"))
                                           .toArray();
            if (!changes.isEmpty()) {
                const QJsonObject first = changes.at(0).toObject();
                QStringList parts;
                for (const QJsonValue &value : changes) {
                    const QJsonObject change = value.toObject();
                    const QString name =
                        QFileInfo(
                            QUrl(change.value(QStringLiteral("uri")).toString()).toLocalFile())
                            .fileName();
                    parts.append(QStringLiteral("%1=%2").arg(name).arg(
                        change.value(QStringLiteral("type")).toInt()));
                }
                publish(first.value(QStringLiteral("uri")).toString(),
                        QStringLiteral("watched %1").arg(parts.join(QLatin1Char(','))));
            }
        } else if (method == QLatin1String("textDocument/semanticTokens/full")) {
            // Один токен: строка 0, колонка 0, длина 3, тип 0 (keyword).
            QJsonObject result;
            result.insert(QStringLiteral("data"), QJsonArray{0, 0, 3, 0, 0});
            result.insert(QStringLiteral("resultId"), QStringLiteral("v1"));
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), result);
            send(response);
        } else if (method == QLatin1String("textDocument/semanticTokens/full/delta")) {
            // Дельта к прошлому набору: в data добавляется второй токен
            // (строка 1, колонка 0, длина 4, тип 1 — variable).
            QJsonObject edit;
            edit.insert(QStringLiteral("start"), 5);
            edit.insert(QStringLiteral("deleteCount"), 0);
            edit.insert(QStringLiteral("data"), QJsonArray{1, 0, 4, 1, 0});
            QJsonObject result;
            result.insert(QStringLiteral("resultId"), QStringLiteral("v2"));
            result.insert(QStringLiteral("edits"), QJsonArray{edit});
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), result);
            send(response);
        } else if (method == QLatin1String("textDocument/hover")) {
            // MarkedString-массив: клиент должен склеить value в обычный текст.
            QJsonObject contents;
            contents.insert(QStringLiteral("language"), QStringLiteral("cpp"));
            contents.insert(QStringLiteral("value"), QStringLiteral("int foo()"));
            QJsonObject result;
            result.insert(QStringLiteral("contents"), QJsonArray{contents});
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), result);
            send(response);
        } else if (method == QLatin1String("textDocument/definition")) {
            // Массив Location: путь тот же, что у открытого документа.
            QJsonObject start;
            start.insert(QStringLiteral("line"), 2);
            start.insert(QStringLiteral("character"), 4);
            QJsonObject end;
            end.insert(QStringLiteral("line"), 2);
            end.insert(QStringLiteral("character"), 7);
            QJsonObject range;
            range.insert(QStringLiteral("start"), start);
            range.insert(QStringLiteral("end"), end);
            QJsonObject location;
            location.insert(QStringLiteral("uri"), pendingUri);
            location.insert(QStringLiteral("range"), range);
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonArray{location});
            send(response);
        } else if (method == QLatin1String("textDocument/implementation") ||
                   method == QLatin1String("textDocument/typeDefinition")) {
            // Реализация и тип отвечают местами того же вида, что определение,
            // но с разными строками: по ним видно, что клиент разобрал свой
            // ответ, а не вернул прошлый.
            const bool implementation = method == QLatin1String("textDocument/implementation");
            const int line = implementation ? 5 : 7;
            QJsonObject start;
            start.insert(QStringLiteral("line"), line);
            start.insert(QStringLiteral("character"), 2);
            QJsonObject end;
            end.insert(QStringLiteral("line"), line);
            end.insert(QStringLiteral("character"), 6);
            QJsonObject location;
            location.insert(QStringLiteral("uri"), pendingUri);
            location.insert(QStringLiteral("range"), QJsonObject{{QStringLiteral("start"), start},
                                                                 {QStringLiteral("end"), end}});
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonArray{location});
            send(response);
        } else if (method == QLatin1String("textDocument/completion")) {
            // CompletionList из трёх вариантов: сниппет с textEdit (клиент должен
            // взять текст из textEdit и снять метки), обычный insertText и
            // вариант с дополнительной правкой. sortText задан нарочно не по
            // алфавиту — проверяем, что порядок держится по нему.
            QJsonObject start;
            start.insert(QStringLiteral("line"), 0);
            start.insert(QStringLiteral("character"), 0);
            QJsonObject end;
            end.insert(QStringLiteral("line"), 0);
            end.insert(QStringLiteral("character"), 2);
            QJsonObject range;
            range.insert(QStringLiteral("start"), start);
            range.insert(QStringLiteral("end"), end);

            QJsonObject barEdit;
            barEdit.insert(QStringLiteral("range"), range);
            barEdit.insert(QStringLiteral("newText"), QStringLiteral("bar(${1:value})"));
            QJsonObject bar;
            bar.insert(QStringLiteral("label"), QStringLiteral("bar"));
            bar.insert(QStringLiteral("kind"), 3);
            bar.insert(QStringLiteral("detail"), QStringLiteral("int bar(int)"));
            bar.insert(QStringLiteral("sortText"), QStringLiteral("1"));
            bar.insert(QStringLiteral("insertTextFormat"), 2);
            bar.insert(QStringLiteral("insertText"), QStringLiteral("bar(${1:value})"));
            bar.insert(QStringLiteral("textEdit"), barEdit);

            QJsonObject foo;
            foo.insert(QStringLiteral("label"), QStringLiteral("foo"));
            foo.insert(QStringLiteral("kind"), 6);
            foo.insert(QStringLiteral("sortText"), QStringLiteral("0"));
            foo.insert(QStringLiteral("insertText"), QStringLiteral("foo"));

            QJsonObject includeRange;
            includeRange.insert(QStringLiteral("start"), start);
            includeRange.insert(QStringLiteral("end"), start);
            QJsonObject includeEdit;
            includeEdit.insert(QStringLiteral("range"), includeRange);
            includeEdit.insert(QStringLiteral("newText"), QStringLiteral("#include <cstdio>\n"));
            QJsonObject printfItem;
            printfItem.insert(QStringLiteral("label"), QStringLiteral("printf"));
            printfItem.insert(QStringLiteral("kind"), 3);
            printfItem.insert(QStringLiteral("additionalTextEdits"), QJsonArray{includeEdit});

            QJsonObject list;
            list.insert(QStringLiteral("isIncomplete"), false);
            list.insert(QStringLiteral("items"), QJsonArray{bar, foo, printfItem});
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), list);
            send(response);
        } else if (method == QLatin1String("textDocument/references")) {
            // Два места в двух файлах: второе — файл, которого сервер не
            // открывал (агент обязан показать путь из ответа, а не только
            // открытый документ). includeDeclaration в params проверяется тут
            // же: без него сервер не считается спрошенным правильно.
            const QJsonObject params = message.value(QStringLiteral("params")).toObject();
            const bool includeDeclaration = params.value(QStringLiteral("context"))
                                                .toObject()
                                                .value(QStringLiteral("includeDeclaration"))
                                                .toBool();
            auto location = [](const QString &target, int line, int character) {
                QJsonObject start;
                start.insert(QStringLiteral("line"), line);
                start.insert(QStringLiteral("character"), character);
                QJsonObject end;
                end.insert(QStringLiteral("line"), line);
                end.insert(QStringLiteral("character"), character + 3);
                QJsonObject range;
                range.insert(QStringLiteral("start"), start);
                range.insert(QStringLiteral("end"), end);
                QJsonObject value;
                value.insert(QStringLiteral("uri"), target);
                value.insert(QStringLiteral("range"), range);
                return value;
            };
            const QString other = QUrl::fromLocalFile(QFileInfo(QUrl(pendingUri).toLocalFile())
                                                          .dir()
                                                          .filePath(QStringLiteral("other.qml")))
                                      .toString();
            // Место в открытом файле — та самая позиция, о которой спросили:
            // так отвечает и настоящий сервер, если в позиции стоит использование.
            const QJsonObject position = params.value(QStringLiteral("position")).toObject();
            QJsonArray locations{location(pendingUri,
                                          position.value(QStringLiteral("line")).toInt(),
                                          position.value(QStringLiteral("character")).toInt())};
            if (includeDeclaration)
                locations.append(location(other, 0, 1));
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), locations);
            send(response);
        } else if (method == QLatin1String("workspace/symbol")) {
            // Два объявления на одно имя: с диапазоном и контейнером (как у
            // clangd для method) и без диапазона вообще (так приходит macro и
            // namespace). Второе должно остаться с одним путём, а не пропасть.
            const QString query = message.value(QStringLiteral("params"))
                                      .toObject()
                                      .value(QStringLiteral("query"))
                                      .toString();
            QJsonObject range;
            range.insert(QStringLiteral("start"), QJsonObject{{QStringLiteral("line"), 2},
                                                              {QStringLiteral("character"), 4}});
            range.insert(QStringLiteral("end"),
                         QJsonObject{{QStringLiteral("line"), 2},
                                     {QStringLiteral("character"), 4 + query.size()}});
            QJsonObject withRange;
            withRange.insert(QStringLiteral("name"), query);
            withRange.insert(QStringLiteral("kind"), 6);
            withRange.insert(QStringLiteral("containerName"), QStringLiteral("Chat"));
            withRange.insert(
                QStringLiteral("location"),
                QJsonObject{{QStringLiteral("uri"), pendingUri}, {QStringLiteral("range"), range}});
            QJsonObject uriOnly;
            uriOnly.insert(QStringLiteral("name"), query + QStringLiteral("Impl"));
            uriOnly.insert(QStringLiteral("kind"), 12);
            uriOnly.insert(QStringLiteral("location"),
                           QJsonObject{{QStringLiteral("uri"), pendingUri}});
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonArray{withRange, uriOnly});
            send(response);
        } else if (method == QLatin1String("textDocument/documentSymbol")) {
            // Дерево, как у настоящего сервера: класс с методами и свойством,
            // у методов — detail. Плоское объявление (SymbolInformation)
            // проверяется в том же ответе: оно должно попасть в карту.
            QJsonObject document;
            document.insert(QStringLiteral("uri"), pendingUri);
            const QJsonObject noParams = message.value(QStringLiteral("params")).toObject();
            const QJsonObject docs = noParams.value(QStringLiteral("textDocument")).toObject();
            // Запрос без textDocument бессмыслен — отвечаем пустой картой,
            // чтобы тест заметил ошибку вызывающего.
            if (docs.value(QStringLiteral("uri")).toString().isEmpty()) {
                QJsonObject empty;
                empty.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
                empty.insert(QStringLiteral("id"), id);
                empty.insert(QStringLiteral("result"), QJsonArray{});
                send(empty);
                continue;
            }
            auto rangeOf = [](int line, int character, int endCharacter) {
                QJsonObject range;
                range.insert(QStringLiteral("start"),
                             QJsonObject{{QStringLiteral("line"), line},
                                         {QStringLiteral("character"), character}});
                range.insert(QStringLiteral("end"),
                             QJsonObject{{QStringLiteral("line"), line},
                                         {QStringLiteral("character"), endCharacter}});
                return range;
            };
            QJsonObject sendSymbol;
            sendSymbol.insert(QStringLiteral("name"), QStringLiteral("send"));
            sendSymbol.insert(QStringLiteral("kind"), 6);
            sendSymbol.insert(QStringLiteral("detail"),
                              QStringLiteral("void send(const QString &)"));
            sendSymbol.insert(QStringLiteral("range"), rangeOf(1, 0, 20));
            sendSymbol.insert(QStringLiteral("selectionRange"), rangeOf(1, 4, 8));

            QJsonObject countSymbol;
            countSymbol.insert(QStringLiteral("name"), QStringLiteral("count"));
            countSymbol.insert(QStringLiteral("kind"), 7);
            countSymbol.insert(QStringLiteral("detail"), QStringLiteral("int"));
            countSymbol.insert(QStringLiteral("range"), rangeOf(3, 0, 10));
            countSymbol.insert(QStringLiteral("selectionRange"), rangeOf(3, 4, 9));

            QJsonObject chatSymbol;
            chatSymbol.insert(QStringLiteral("name"), QStringLiteral("Chat"));
            chatSymbol.insert(QStringLiteral("kind"), 5);
            chatSymbol.insert(QStringLiteral("range"), rangeOf(0, 0, 40));
            chatSymbol.insert(QStringLiteral("selectionRange"), rangeOf(0, 6, 10));
            chatSymbol.insert(QStringLiteral("children"), QJsonArray{sendSymbol, countSymbol});

            QJsonObject flat;
            flat.insert(QStringLiteral("name"), QStringLiteral("kLimit"));
            flat.insert(QStringLiteral("kind"), 14);
            flat.insert(QStringLiteral("containerName"), QStringLiteral("Chat"));
            flat.insert(QStringLiteral("location"),
                        QJsonObject{{QStringLiteral("uri"), pendingUri},
                                    {QStringLiteral("range"), rangeOf(8, 0, 20)}});

            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonArray{chatSymbol, flat});
            send(response);
        } else if (method == QLatin1String("textDocument/signatureHelp")) {
            // Две перегрузки: активная — первая, активный параметр — второй,
            // причём его label приходит офсетами в label подписи (так шлёт
            // clangd). Клиент обязан превратить их в текст.
            QJsonObject firstParameter;
            firstParameter.insert(QStringLiteral("label"), QJsonArray{8, 13});
            firstParameter.insert(QStringLiteral("documentation"), QStringLiteral("первый"));
            QJsonObject secondParameter;
            secondParameter.insert(QStringLiteral("label"), QStringLiteral("const char *b"));
            QJsonObject first;
            first.insert(QStringLiteral("label"), QStringLiteral("int foo(int a, const char *b)"));
            first.insert(QStringLiteral("documentation"), QStringLiteral("делает foo"));
            first.insert(QStringLiteral("parameters"), QJsonArray{firstParameter, secondParameter});
            QJsonObject second;
            second.insert(QStringLiteral("label"), QStringLiteral("int foo(double a)"));
            QJsonObject result;
            result.insert(QStringLiteral("signatures"), QJsonArray{first, second});
            result.insert(QStringLiteral("activeSignature"), 0);
            result.insert(QStringLiteral("activeParameter"), 1);
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), result);
            send(response);
        } else if (method == QLatin1String("textDocument/inlayHint")) {
            // Две подсказки: тип строкой и параметр из частей label. range в
            // params проверяется тут же — запрос без диапазона бессмыслен.
            const QJsonObject params = message.value(QStringLiteral("params")).toObject();
            const QJsonObject range = params.value(QStringLiteral("range")).toObject();
            if (range.isEmpty()) {
                QJsonObject response;
                response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
                response.insert(QStringLiteral("id"), id);
                response.insert(QStringLiteral("result"), QJsonArray{});
                send(response);
                continue;
            }
            QJsonObject typePosition;
            typePosition.insert(QStringLiteral("line"), 1);
            typePosition.insert(QStringLiteral("character"), 4);
            QJsonObject typeHint;
            typeHint.insert(QStringLiteral("position"), typePosition);
            typeHint.insert(QStringLiteral("label"), QStringLiteral(": int"));
            typeHint.insert(QStringLiteral("kind"), 1);
            typeHint.insert(QStringLiteral("paddingRight"), true);

            QJsonObject parameterPosition;
            parameterPosition.insert(QStringLiteral("line"), 2);
            parameterPosition.insert(QStringLiteral("character"), 2);
            QJsonObject parameterPart;
            parameterPart.insert(QStringLiteral("value"), QStringLiteral("a: "));
            QJsonObject parameterHint;
            parameterHint.insert(QStringLiteral("position"), parameterPosition);
            parameterHint.insert(QStringLiteral("label"), QJsonArray{parameterPart});
            parameterHint.insert(QStringLiteral("kind"), 2);

            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonArray{typeHint, parameterHint});
            send(response);
        } else if (method == QLatin1String("textDocument/prepareCallHierarchy")) {
            // Символ в позиции — функция foo. range и selectionRange разные, как
            // у настоящих серверов: агент должен взять позицию ИМЕНИ.
            auto rangeAt = [](int line, int from, int to) {
                QJsonObject start;
                start.insert(QStringLiteral("line"), line);
                start.insert(QStringLiteral("character"), from);
                QJsonObject end;
                end.insert(QStringLiteral("line"), line);
                end.insert(QStringLiteral("character"), to);
                QJsonObject range;
                range.insert(QStringLiteral("start"), start);
                range.insert(QStringLiteral("end"), end);
                return range;
            };
            const QJsonObject position = message.value(QStringLiteral("params"))
                                             .toObject()
                                             .value(QStringLiteral("position"))
                                             .toObject();
            QJsonObject item;
            item.insert(QStringLiteral("name"), QStringLiteral("foo"));
            item.insert(QStringLiteral("kind"), 12); // function
            item.insert(QStringLiteral("uri"), pendingUri);
            item.insert(QStringLiteral("range"), rangeAt(0, 0, 40));
            item.insert(QStringLiteral("selectionRange"),
                        rangeAt(position.value(QStringLiteral("line")).toInt(),
                                position.value(QStringLiteral("character")).toInt(),
                                position.value(QStringLiteral("character")).toInt() + 3));
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonArray{item});
            send(response);
        } else if (method == QLatin1String("callHierarchy/outgoingCalls")) {
            // Обратный ход: foo зовёт baz, объявленный на строке 4 (с 1), а
            // места вызова — из fromRanges (строки 7 и 12 — с 1).
            auto rangeAt = [](int line, int from, int to) {
                QJsonObject start;
                start.insert(QStringLiteral("line"), line);
                start.insert(QStringLiteral("character"), from);
                QJsonObject end;
                end.insert(QStringLiteral("line"), line);
                end.insert(QStringLiteral("character"), to);
                QJsonObject range;
                range.insert(QStringLiteral("start"), start);
                range.insert(QStringLiteral("end"), end);
                return range;
            };
            const QJsonObject item = message.value(QStringLiteral("params"))
                                         .toObject()
                                         .value(QStringLiteral("item"))
                                         .toObject();
            QJsonArray calls;
            if (item.value(QStringLiteral("name")).toString() == QLatin1String("foo")) {
                QJsonObject to;
                to.insert(QStringLiteral("name"), QStringLiteral("baz"));
                to.insert(QStringLiteral("kind"), 12);
                to.insert(QStringLiteral("uri"), pendingUri);
                to.insert(QStringLiteral("range"), rangeAt(3, 0, 20));
                to.insert(QStringLiteral("selectionRange"), rangeAt(3, 4, 7));
                QJsonObject call;
                call.insert(QStringLiteral("to"), to);
                call.insert(QStringLiteral("fromRanges"), QJsonArray{rangeAt(6, 2, 5)});
                calls.append(call);
            }
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), calls);
            send(response);
        } else if (method == QLatin1String("callHierarchy/incomingCalls")) {
            // Символ обязан вернуться тем же: иначе сервер его не узнает.
            const QJsonObject item = message.value(QStringLiteral("params"))
                                         .toObject()
                                         .value(QStringLiteral("item"))
                                         .toObject();
            QJsonArray calls;
            if (item.value(QStringLiteral("name")).toString() == QLatin1String("foo")) {
                auto rangeAt = [](int line, int from, int to) {
                    QJsonObject start;
                    start.insert(QStringLiteral("line"), line);
                    start.insert(QStringLiteral("character"), from);
                    QJsonObject end;
                    end.insert(QStringLiteral("line"), line);
                    end.insert(QStringLiteral("character"), to);
                    QJsonObject range;
                    range.insert(QStringLiteral("start"), start);
                    range.insert(QStringLiteral("end"), end);
                    return range;
                };
                // Вызывающий символ объявлен на строке 2, а зовёт foo дважды:
                // строки вызова — из fromRanges, а не из позиции символа.
                QJsonObject from;
                from.insert(QStringLiteral("name"), QStringLiteral("bar"));
                from.insert(QStringLiteral("kind"), 12);
                from.insert(QStringLiteral("uri"), pendingUri);
                from.insert(QStringLiteral("range"), rangeAt(1, 0, 30));
                from.insert(QStringLiteral("selectionRange"), rangeAt(1, 4, 7));
                QJsonObject call;
                call.insert(QStringLiteral("from"), from);
                call.insert(QStringLiteral("fromRanges"),
                            QJsonArray{rangeAt(5, 4, 7), rangeAt(9, 2, 5)});
                calls.append(call);
            }
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), calls);
            send(response);
        } else if (method == QLatin1String("textDocument/prepareRename")) {
            // Колонка 99 — «здесь переименовать нельзя»: ровно так (result:
            // null) отвечает clangd на пробел или литерал.
            const int column = message.value(QStringLiteral("params"))
                                   .toObject()
                                   .value(QStringLiteral("position"))
                                   .toObject()
                                   .value(QStringLiteral("character"))
                                   .toInt();
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            if (column == 99) {
                response.insert(QStringLiteral("result"), QJsonValue::Null);
                send(response);
            } else {
                // Позиция годная: имя — три символа с четвёртой колонки, сервер
                // сам предлагает подсказку placeholder.
                QJsonObject start;
                start.insert(QStringLiteral("line"), 0);
                start.insert(QStringLiteral("character"), 4);
                QJsonObject end;
                end.insert(QStringLiteral("line"), 0);
                end.insert(QStringLiteral("character"), 7);
                QJsonObject range;
                range.insert(QStringLiteral("start"), start);
                range.insert(QStringLiteral("end"), end);
                QJsonObject result;
                result.insert(QStringLiteral("range"), range);
                result.insert(QStringLiteral("placeholder"), QStringLiteral("foo"));
                response.insert(QStringLiteral("result"), result);
                send(response);
            }
        } else if (method == QLatin1String("textDocument/rename")) {
            // Тот же файл через documentChanges: клиент обязан понять обе
            // формы WorkspaceEdit, а не только changes.
            const QJsonObject params = message.value(QStringLiteral("params")).toObject();
            const QString uri = params.value(QStringLiteral("textDocument"))
                                    .toObject()
                                    .value(QStringLiteral("uri"))
                                    .toString();
            const QString newName = params.value(QStringLiteral("newName")).toString();
            QJsonObject start;
            start.insert(QStringLiteral("line"), 0);
            start.insert(QStringLiteral("character"), 4);
            QJsonObject end;
            end.insert(QStringLiteral("line"), 0);
            end.insert(QStringLiteral("character"), 7);
            QJsonObject range;
            range.insert(QStringLiteral("start"), start);
            range.insert(QStringLiteral("end"), end);
            QJsonObject edit;
            edit.insert(QStringLiteral("range"), range);
            edit.insert(QStringLiteral("newText"), newName);
            QJsonObject textDocument;
            textDocument.insert(QStringLiteral("uri"), uri);
            QJsonObject documentEdit;
            documentEdit.insert(QStringLiteral("textDocument"), textDocument);
            documentEdit.insert(QStringLiteral("edits"), QJsonArray{edit});
            QJsonObject result;
            result.insert(QStringLiteral("documentChanges"), QJsonArray{documentEdit});
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), result);
            send(response);
        } else if (method == QLatin1String("textDocument/codeAction")) {
            const QJsonObject params = message.value(QStringLiteral("params")).toObject();
            const QJsonObject requestRange = params.value(QStringLiteral("range")).toObject();
            const QJsonArray given = params.value(QStringLiteral("context"))
                                         .toObject()
                                         .value(QStringLiteral("diagnostics"))
                                         .toArray();
            // Как clangd 18.1.3: правки ищутся по диапазону, а не по точке —
            // на точку с диагностикой в контексте настоящий сервер отвечает
            // пустым списком (проверено живьём). Пустой контекст — другое дело:
            // так спрашивает агент про место без диагностики, и заглушка, как и
            // clangd без контекста, отвечает списком.
            const bool pointRange = requestRange.value(QStringLiteral("start")) ==
                                    requestRange.value(QStringLiteral("end"));
            QJsonArray actions;
            if (given.isEmpty() || !pointRange) {
                // Два действия: первое с готовым edit (вставка строки в начало
                // файла), второе сервер пометил недоступным — агент обязан
                // показать причину и не пытаться его применить.
                const QString uri = params.value(QStringLiteral("textDocument"))
                                        .toObject()
                                        .value(QStringLiteral("uri"))
                                        .toString();
                QJsonObject start;
                start.insert(QStringLiteral("line"), 0);
                start.insert(QStringLiteral("character"), 0);
                QJsonObject insertRange;
                insertRange.insert(QStringLiteral("start"), start);
                insertRange.insert(QStringLiteral("end"), start);
                QJsonObject insert;
                insert.insert(QStringLiteral("range"), insertRange);
                insert.insert(QStringLiteral("newText"), QStringLiteral("#include <cstdio>\n"));
                QJsonObject changes;
                changes.insert(uri, QJsonArray{insert});
                QJsonObject edit;
                edit.insert(QStringLiteral("changes"), changes);
                QJsonObject include;
                include.insert(QStringLiteral("title"),
                               QStringLiteral("Добавить #include <cstdio>"));
                include.insert(QStringLiteral("kind"), QStringLiteral("quickfix"));
                include.insert(QStringLiteral("isPreferred"), true);
                include.insert(QStringLiteral("edit"), edit);
                QJsonObject reason;
                reason.insert(QStringLiteral("reason"), QStringLiteral("нужен C++20"));
                QJsonObject constAction;
                constAction.insert(QStringLiteral("title"), QStringLiteral("Сделать const"));
                constAction.insert(QStringLiteral("kind"), QStringLiteral("refactor"));
                constAction.insert(QStringLiteral("disabled"), reason);
                // Третье — простая Command, а не CodeAction: так clangd отдаёт
                // твики ({title, command-строка, arguments}), и клиент обязан
                // понимать обе формы.
                QJsonObject tweak;
                tweak.insert(QStringLiteral("title"), QStringLiteral("Заглушка-твик"));
                tweak.insert(QStringLiteral("command"), QStringLiteral("stub.applyTweak"));
                tweak.insert(QStringLiteral("arguments"), QJsonArray{});
                actions = QJsonArray{include, constAction, tweak};
            }
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), actions);
            send(response);
        } else if (method == QLatin1String("textDocument/rangeFormatting")) {
            // Одна правка: отступ в начале файла. Проверяется и то, что
            // options.tabSize доехал до сервера.
            const QJsonObject params = message.value(QStringLiteral("params")).toObject();
            const int tabSize = params.value(QStringLiteral("options"))
                                    .toObject()
                                    .value(QStringLiteral("tabSize"))
                                    .toInt();
            QJsonObject start;
            start.insert(QStringLiteral("line"), 0);
            start.insert(QStringLiteral("character"), 0);
            QJsonObject end;
            end.insert(QStringLiteral("line"), 0);
            end.insert(QStringLiteral("character"), 0);
            QJsonObject range;
            range.insert(QStringLiteral("start"), start);
            range.insert(QStringLiteral("end"), end);
            QJsonObject edit;
            edit.insert(QStringLiteral("range"), range);
            edit.insert(QStringLiteral("newText"), QString(tabSize, QLatin1Char(' ')));
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonArray{edit});
            send(response);
        } else if (method == QLatin1String("textDocument/formatting")) {
            // Форматирование всего файла: две правки в разных строках — видно,
            // что клиент разобрал список целиком, а не только первую. Длина
            // отступа — из options, как у диапазонного запроса.
            const QJsonObject params = message.value(QStringLiteral("params")).toObject();
            const int tabSize = params.value(QStringLiteral("options"))
                                    .toObject()
                                    .value(QStringLiteral("tabSize"))
                                    .toInt();
            const QJsonObject origin{{QStringLiteral("line"), 0}, {QStringLiteral("character"), 0}};
            QJsonObject indent;
            indent.insert(QStringLiteral("range"), QJsonObject{{QStringLiteral("start"), origin},
                                                               {QStringLiteral("end"), origin}});
            indent.insert(QStringLiteral("newText"), QString(tabSize, QLatin1Char(' ')));
            const QJsonObject secondLine{{QStringLiteral("line"), 1},
                                         {QStringLiteral("character"), 0}};
            QJsonObject tail;
            tail.insert(QStringLiteral("range"), QJsonObject{{QStringLiteral("start"), secondLine},
                                                             {QStringLiteral("end"), secondLine}});
            tail.insert(QStringLiteral("newText"), QStringLiteral("-- formatted\n"));
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonArray{indent, tail});
            send(response);
        } else if (method == QLatin1String("textDocument/diagnostic")) {
            // Текст ошибки — свой на каждый ответ: «pull:<previousResultId>».
            // По нему видно, что клиент прислал previousResultId прошлого ответа.
            const QString previous = message.value(QStringLiteral("params"))
                                         .toObject()
                                         .value(QStringLiteral("previousResultId"))
                                         .toString();
            QJsonObject result;
            if (!pullEnabled) {
                result.insert(QStringLiteral("kind"), QStringLiteral("unchanged"));
                result.insert(QStringLiteral("resultId"), QStringLiteral("pull-none"));
            } else {
                QJsonObject start;
                start.insert(QStringLiteral("line"), 1);
                start.insert(QStringLiteral("character"), 2);
                QJsonObject end;
                end.insert(QStringLiteral("line"), 1);
                end.insert(QStringLiteral("character"), 5);
                QJsonObject range;
                range.insert(QStringLiteral("start"), start);
                range.insert(QStringLiteral("end"), end);
                QJsonObject diagnostic;
                diagnostic.insert(QStringLiteral("range"), range);
                diagnostic.insert(QStringLiteral("severity"), 1);
                diagnostic.insert(QStringLiteral("message"),
                                  QStringLiteral("pull:%1").arg(previous));
                diagnostic.insert(QStringLiteral("source"), QStringLiteral("stub-pull"));
                result.insert(QStringLiteral("kind"), QStringLiteral("full"));
                result.insert(QStringLiteral("resultId"),
                              QStringLiteral("pull-%1").arg(++pullCount));
                result.insert(QStringLiteral("items"), QJsonArray{diagnostic});
            }
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), result);
            send(response);
        } else if (method == QLatin1String("shutdown")) {
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonValue::Null);
            send(response);
        } else if (method == QLatin1String("exit")) {
            return 0;
        } else if (method.isEmpty() && id.toInt() == 900) {
            // Клиент ответил на наш запрос — теперь диагностика.
            publish(pendingUri, QStringLiteral("заглушка: ошибка"));
        }
    }
}

// Настройки серверов — во временном файле: боевой lsp.ini машины (если он
// есть) не должен решать, поднимается ли сервер в тесте.
inline void useTempLspSettings(const QTemporaryDir &dir)
{
    qputenv("CHUI_LSP_INI", QFile::encodeName(dir.filePath(QStringLiteral("lsp.ini"))));
}

// Настройки с одним изменённым языком: остальные — как в реестре.
inline LspSettings settingsWith(const QString &language, const QString &program,
                         const QStringList &arguments, bool enabled)
{
    LspSettings settings = LspSettings::load();
    for (LspServerSettings &server : settings.servers) {
        if (server.language != language)
            continue;
        server.program = program;
        server.arguments = arguments;
        server.enabled = enabled;
    }
    return settings;
}

// Живой прогон на настоящем сервере. Без `CHUI_LSP_LIVE=1` этих проверок нет:
// обычный прогон тестов не должен зависеть от того, что стоит на машине.
inline QString liveSkipReason()
{
    if (!qEnvironmentVariableIsSet("CHUI_LSP_LIVE"))
        return QStringLiteral("живой прогон выключен: нужен CHUI_LSP_LIVE=1");
    if (QStandardPaths::findExecutable(QStringLiteral("clangd")).isEmpty())
        return QStringLiteral("clangd не найден в PATH");
    return QString();
}

// То же для форматирования всего файла: единственный сервер, который есть в
// этой среде, — qmlls (он же единственный, кто форматирует QML). Требовать
// clangd здесь незачем: у него своего живого прогона хватает.
inline QString liveQmllsSkipReason()
{
    if (!qEnvironmentVariableIsSet("CHUI_LSP_LIVE"))
        return QStringLiteral("живой прогон выключен: нужен CHUI_LSP_LIVE=1");
    if (QStandardPaths::findExecutable(QStringLiteral("qmlls6")).isEmpty() &&
        QStandardPaths::findExecutable(QStringLiteral("qmlls")).isEmpty()) {
        return QStringLiteral("qmlls не найден в PATH");
    }
    return QString();
}

// То же для pylsp: диагностику даёт только pyflakes, причём в том же
// интерпретаторе, которым запущен сервер. В системном питоне его может не быть
// (PEP 668 закрывает install без root), поэтому интерпретатор задаётся явно:
// какой питон проекта выбран — знает человек, а не PATH. Строка — программа
// с аргументами, LspManager разбирает её как командную (ProgramOverride).
inline QString livePylspSkipReason()
{
    if (!qEnvironmentVariableIsSet("CHUI_LSP_LIVE"))
        return QStringLiteral("живой прогон выключен: нужен CHUI_LSP_LIVE=1");
    if (qEnvironmentVariable("CHUI_LSP_PYTHON").trimmed().isEmpty()) {
        return QStringLiteral("нет CHUI_LSP_PYTHON: нужен интерпретатор с pylsp и pyflakes "
                              "(python3 -m venv --system-site-packages build/lsp-venv; "
                              "build/lsp-venv/bin/python -m pip install pyflakes), затем "
                              "CHUI_LSP_PYTHON=\"build/lsp-venv/bin/python -m pylsp\"");
    }
    return QString();
}

// Заголовок с объявлениями и исходник с вызовами: кросс-файловый случай — то,
// ради чего живой прогон и делается (на одном файле references и rename ничего
// не доказывают). Строки и колонки — как в редакторе, с 1.
struct ClangdLiveFixture
{
    QTemporaryDir project;
    QTemporaryDir config;
    LspManager manager;
    QString header;
    QString source;
    QString messy;
    // Файл с ошибкой для быстрых правок: auto-import clangd предлагает только
    // на настоящей диагностике («printf» без <cstdio>).
    QString broken;

    // `value()` в строке 5 исходника: колонка 12 (4 пробела + «return »).
    static constexpr int kValueLine = 5;
    static constexpr int kValueColumn = 12;
    // `sum(1, 2)` в строке 10: колонка внутри аргументов.
    static constexpr int kSumLine = 10;
    static constexpr int kSumColumn = 16;

    ClangdLiveFixture()
    {
        useTempLspSettings(config);
        // Заглушку соседних тестов не тащим: она подменяет программу сервера.
        qunsetenv("CHUI_LSP_STUB");
        qputenv("CHUI_LSP_CPP", QByteArrayLiteral("clangd"));

        header = writeFile(project, QStringLiteral("a.h"),
                           QByteArrayLiteral("int value();\n"
                                             "int sum(int left, int right);\n"));
        source = writeFile(project, QStringLiteral("a.cpp"),
                           QByteArrayLiteral("#include \"a.h\"\n"
                                             "\n"
                                             "int twice()\n"
                                             "{\n"
                                             "    return value() + value();\n"
                                             "}\n"
                                             "\n"
                                             "int call()\n"
                                             "{\n"
                                             "    return sum(1, 2);\n"
                                             "}\n"));
        // Кривой файл для форматирования: выравнивать должен сервер, а не мы.
        messy = writeFile(project, QStringLiteral("b.cpp"),
                          QByteArrayLiteral("int   badly( int  x ) {return x;}\n"));
        // `printf` без <cstdio>: на этой диагностике clangd даёт auto-import.
        broken = writeFile(project, QStringLiteral("c.cpp"),
                           QByteArrayLiteral("int main()\n"
                                             "{\n"
                                             "    return printf(\"x\");\n"
                                             "}\n"));
        // Флаги сборки: с ними clangd знает язык и версию, а не угадывает.
        writeFile(project, QStringLiteral("compile_commands.json"),
                  QStringLiteral(R"([{"directory": "%1", "file": "%1/a.cpp", )"
                                 R"("command": "clang++ -std=c++17 -c a.cpp"}, )"
                                 R"({"directory": "%1", "file": "%1/c.cpp", )"
                                 R"("command": "clang++ -std=c++17 -c c.cpp"}])")
                      .arg(project.path())
                      .toUtf8());

        manager.setProjectRoot(project.path());
    }

    ~ClangdLiveFixture()
    {
        manager.stopAll();
        qunsetenv("CHUI_LSP_CPP");
        qunsetenv("CHUI_LSP_INI");
    }
};

// Живой JS/TS-сервер из node_modules дерева. Программа ищется вверх от
// каталога сборки, поэтому путь не зависит от того, куда положен build/:
// глобальная установка в этой среде не нужна (npm-пакет в PATH не попадает,
// его запускают через npx).
inline QString typescriptLiveProgram()
{
    QDir dir(QCoreApplication::applicationDirPath());
    for (int depth = 0; depth < 4; ++depth) {
        const QString candidate =
            dir.absoluteFilePath(QStringLiteral("node_modules/.bin/typescript-language-server"));
        if (QFileInfo(candidate).isExecutable())
            return candidate;
        if (!dir.cdUp())
            break;
    }
    return QString();
}

inline QString liveTypescriptSkipReason()
{
    if (!qEnvironmentVariableIsSet("CHUI_LSP_LIVE"))
        return QStringLiteral("живой прогон выключен: нужен CHUI_LSP_LIVE=1");
    if (typescriptLiveProgram().isEmpty()) {
        return QStringLiteral("typescript-language-server не установлен: "
                              "npm i -D typescript@5 typescript-language-server");
    }
    return QString();
}

// Семейство vscode-*-language-server (json, css, html из пакета
// vscode-langservers-extracted) — единственные живые серверы этой среды,
// объявляющие diagnosticProvider. Оговорка, снятая зондом: обработчик
// textDocument/diagnostic у них включается только у клиента, объявившего
// textDocument.diagnostic в clientCapabilities; без согласия провайдер в
// initialize объявлен, а на запрос приходит -32601 «Unhandled method». Наш
// клиент его объявляет (sendInitialize), иначе ответа не было бы вовсе.
// Программа сервера лежит в node_modules дерева и в PATH не попадает,
// поэтому ищется от каталога сборки вверх (так же — CHUI_LSP_CPP="clangd" —
// подставляют программу другие тесты).
inline QString lspLiveProgram(const QString &program)
{
    QDir dir(QCoreApplication::applicationDirPath());
    for (int depth = 0; depth < 4; ++depth) {
        const QString candidate =
            dir.absoluteFilePath(QStringLiteral("node_modules/.bin/%1").arg(program));
        if (QFileInfo(candidate).isExecutable())
            return candidate;
        if (!dir.cdUp())
            break;
    }
    return QString();
}

inline QString liveLangServerSkipReason(const QString &program)
{
    if (!qEnvironmentVariableIsSet("CHUI_LSP_LIVE"))
        return QStringLiteral("живой прогон выключен: нужен CHUI_LSP_LIVE=1");
    if (lspLiveProgram(program).isEmpty()) {
        return QStringLiteral("%1 не установлен: npm i -D vscode-langservers-extracted")
            .arg(program);
    }
    return QString();
}

inline QString jsonLiveProgram()
{
    return lspLiveProgram(QStringLiteral("vscode-json-language-server"));
}

inline QString liveJsonSkipReason()
{
    return liveLangServerSkipReason(QStringLiteral("vscode-json-language-server"));
}

// Файл и строки — те же, что у clangd-фикстуры: два направления
// call_hierarchy сравниваются на одном и том же коде двух языков.
struct TypescriptLiveFixture
{
    QTemporaryDir project;
    QTemporaryDir config;
    LspManager manager;
    QString source;

    // Строки и колонки — как в редакторе, с 1.
    static constexpr int kTwiceLine = 1;
    static constexpr int kTwiceColumn = 10;

    TypescriptLiveFixture()
    {
        useTempLspSettings(config);
        // Заглушку соседних тестов не тащим: она подменяет программу сервера.
        qunsetenv("CHUI_LSP_STUB");
        const QString program = typescriptLiveProgram();
        qputenv("CHUI_LSP_TYPESCRIPT", (program + QStringLiteral(" --stdio")).toUtf8());
        // preferences — то, без чего сервер молчит про inlayHint (проверено
        // зондом: без них пустой список, с ними две подсказки).
        LspSettings settings = LspSettings::load();
        for (LspServerSettings &server : settings.servers) {
            if (server.language == QLatin1String("typescript"))
                server.initializationOptions = lspInitializationHint(server.language);
        }
        settings.save();
        // Менеджер читает настройки в конструкторе, а фикстура пишет файл
        // позже — поэтому отдаём ему готовые явно, как это делает лист
        // «Языковые серверы» (без этого initializationOptions не доедут).
        manager.setSettings(LspSettings::load());

        source = writeFile(project, QStringLiteral("a.ts"),
                           QByteArrayLiteral("function twice(x: number): number {\n"
                                             "    return value(x) * 2;\n"
                                             "}\n"
                                             "\n"
                                             "function value(x: number): number {\n"
                                             "    return x + 1;\n"
                                             "}\n"
                                             "\n"
                                             "const result = twice(21);\n"));
        manager.setProjectRoot(project.path());
    }

    ~TypescriptLiveFixture()
    {
        manager.stopAll();
        qunsetenv("CHUI_LSP_TYPESCRIPT");
        qunsetenv("CHUI_LSP_INI");
    }
};
} // namespace test_support
