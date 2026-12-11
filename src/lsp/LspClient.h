#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QProcess>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

// LspClient — транспорт и протокол Language Server Protocol поверх stdio
// сервера: рамки Content-Length, JSON-RPC, рукопожатие initialize/initialized,
// уведомления о документах и разбор того, что сервер присылает сам
// (publishDiagnostics, semanticTokens, showMessage).
//
// Клиент намеренно ничего не знает про вкладки, расширения и корень проекта:
// он умеет «открой такой-то документ таким-то текстом» и отдаёт наружу
// диагностику/токены по пути файла. Кто и когда это зовёт — дело LspManager.
//
// Синхронизация идёт по тому режиму, который объявил сервер: если он просит
// TextDocumentSyncKind.Incremental, в didChange уходят диапазоны правок (их
// считает редактор), иначе — полный текст. Семантические токены запрашиваются
// дельтой, когда сервер её умеет: он пересчитывает только изменившиеся строки
// и присылает правку к прошлому набору.
class LspClient : public QObject
{
    Q_OBJECT

public:
    struct ServerConfig
    {
        QString program;
        QStringList arguments;
        // languageId для didOpen: cpp, qml, python (реестр — три языка).
        QString languageId;
        // initialize.initializationOptions: у части серверов без него не
        // включается нужное (проверки clangd, настройки pylsp). Пустой
        // QJsonValue — параметр не отправляется вовсе.
        QJsonValue initializationOptions;
    };

    // Одна правка в координатах документа «на момент её применения»: именно в
    // таком виде их ждёт LSP в contentChanges при инкрементальной
    // синхронизации. position — смещение в UTF-16 (как у QString), removed —
    // сколько символов удалено, text — что вставлено на их место.
    struct TextChange
    {
        int position = 0;
        int removed = 0;
        QString text;
    };

    explicit LspClient(QObject *parent = nullptr);
    ~LspClient() override;

    // Запуск сервера. false — процесс не поднялся (см. statusText), и повторять
    // запуск на каждый документ смысла нет: этим занимается LspManager.
    bool start(const ServerConfig &config, const QString &rootPath);
    void stop();

    bool running() const;
    // initialized отправлен: только после этого можно открывать документы.
    // Имя не ready(): так называется сигнал, одноимённые метод и сигнал moc
    // не разводит.
    bool isReady() const { return m_ready; }
    QString statusText() const { return m_status; }
    // Имя типа токена по индексу легенды сервера — по нему LspManager выбирает
    // цвет. Пусто, если сервер семантических токенов не умеет.
    QStringList tokenTypes() const { return m_tokenTypes; }
    bool supportsSemanticTokens() const { return !m_tokenTypes.isEmpty(); }

    // Что сервер объявил про себя кроме синхронизации и токенов. Агент решает
    // по этим признакам, спрашивать ли вообще («кто это использует», правки,
    // диагностика по запросу): запрос к серверу, который такого не умеет,
    // ушёл бы в пустоту, а молчание вернулось бы как «ничего не найдено».
    // Возможность, объявленная объектом с опциями, считается включённой.
    bool supportsReferences() const { return m_referencesProvider; }
    // Переход к реализации и к типу (Ctrl+F12 / Ctrl+Alt+F12). Признаки
    // отдельные, как у прочих возможностей: сервер вправе уметь определение и
    // не уметь реализацию, а запрос к неумеющему вернулся бы молчанием, и
    // «реализацию не нашли» было бы ложью.
    bool supportsImplementation() const { return m_implementationProvider; }
    bool supportsTypeDefinition() const { return m_typeDefinitionProvider; }
    // Только про диагностику по запросу (textDocument/diagnostic, 3.17).
    // Push-диагностику клиент разбирает всегда: сервер вправе присылать
    // publishDiagnostics, ничего не объявляя, и qmlls 6.12 так и делает.
    bool supportsPullDiagnostics() const { return m_pullDiagnostics; }
    bool supportsSignatureHelp() const { return m_signatureHelpProvider; }
    bool supportsInlayHints() const { return m_inlayHintProvider; }
    bool supportsRename() const { return m_renameProvider; }
    bool supportsRangeFormatting() const { return m_rangeFormattingProvider; }
    // Форматирование всего файла (documentFormattingProvider). Отдельный
    // признак: сервер вправе уметь диапазон и не уметь файл целиком, и
    // наоборот — у clangd есть оба, у части серверов только файл.
    bool supportsFormatting() const { return m_formattingProvider; }
    // Быстрые правки к диагностике. Без объявленного codeActionProvider запрос
    // ушёл бы в пустоту, а агент принял бы молчание за «правок нет».
    bool supportsCodeActions() const { return m_codeActionProvider; }
    // Иерархия вызовов: «кто это зовёт» и обратный ход «кого зовёт». Одного
    // prepareCallHierarchy мало — сервер должен уметь и callHierarchy/incomingCalls
    // (или outgoingCalls), иначе второй запрос уйдёт в пустоту.
    bool supportsCallHierarchy() const { return m_callHierarchyProvider; }
    bool supportsIncomingCalls() const
    {
        return m_callHierarchyProvider && m_incomingCallsProvider;
    }
    bool supportsOutgoingCalls() const
    {
        return m_callHierarchyProvider && m_outgoingCallsProvider;
    }

    // Документы. Путь — локальный файл; версия считается внутри клиента.
    void openDocument(const QString &path, const QString &text);
    // Полная замена содержимого: так уходит didChange, если сервер объявил
    // Full-синхронизацию (или если правки пришли не диапазоном).
    void changeDocument(const QString &path, const QString &text);
    // Инкрементальные правки: диапазоны уходят серверу, если он объявил
    // Incremental; иначе клиент сам применяет их к своему тексту и шлёт его
    // целиком — результат для сервера тот же.
    void changeDocument(const QString &path, const QVector<TextChange> &changes);
    void closeDocument(const QString &path);
    void saveDocument(const QString &path);
    // Файлы изменились мимо сервера (правка агента QSaveFile-ом): серверу
    // уходит workspace/didChangeWatchedFiles с типом Changed. Без этого индекс
    // сервера остаётся от старого текста, и диагностика в панели врёт до
    // перезапуска сервера. Пути — абсолютные; неподнятый сервер их игнорирует.
    void notifyFilesChanged(const QStringList &paths);

    // Запрос семантических токенов. Если сервер умеет delta и у нас есть его
    // previousResultId, уходит full/delta и в ответ приходит правка к прошлому
    // набору. Ответ приходит асинхронно сигналом semanticTokens().
    void requestSemanticTokens(const QString &path);

    // Наведение и переход к определению. Позиция — LSP: строка и колонка
    // с нуля, в UTF-16. Ответ приходит сигналом; если документ успел
    // измениться (версия не та), ответ молча отбрасывается: координаты уже
    // съехали, и подсказка оказалась бы про другое место.
    void requestHover(const QString &path, int line, int character);
    void requestDefinition(const QString &path, int line, int character);
    // Где реализация символа (Ctrl+F12) и где объявлен его тип (Ctrl+Alt+F12):
    // параметры и разбор ответа те же, что у definition, — отличается только
    // метод протокола. Ответ — сигналами implementationResult и
    // typeDefinitionResult; устаревший ответ отбрасывается так же.
    void requestImplementation(const QString &path, int line, int character);
    void requestTypeDefinition(const QString &path, int line, int character);
    // Кто использует символ в этой позиции. Тем же путём, что definition, но
    // с context.includeDeclaration: объявление — тоже место, где имя есть, а
    // без него «кто это использует» теряет саму функцию. Ответ — сигналом
    // referencesResult(), места сводятся тем же locationsFrom.
    void requestReferences(const QString &path, int line, int character);
    // Где объявлен символ: workspace/symbol. В отличие от references позиция не
    // нужна, а открытый документ не обязателен — сервер ищет по своему индексу.
    // Ответ — сигналом workspaceSymbolsResult(); не умеет — supportsWorkspaceSymbols
    // скажет об этом до запроса, чтобы агент шёл в file_skeleton/search_text.
    void requestWorkspaceSymbols(const QString &query);
    bool supportsWorkspaceSymbols() const { return m_workspaceSymbolProvider; }
    // Карта файла: documentSymbol. В отличие от workspace/symbol ни позиции, ни
    // имени не нужно — сервер отдаёт дерево объявлений открытого документа:
    // имя, вид, detail (тип или сигнатура), строки и вложенность. Документ
    // обязан быть открыт (см. LspManager::prepareDocument): без didOpen сервис
    // ответит пустотой. Ответ — сигналом documentSymbolsResult(); не умеет —
    // supportsDocumentSymbol скажет об этом до запроса.
    void requestDocumentSymbol(const QString &path);
    bool supportsDocumentSymbol() const { return m_documentSymbolProvider; }

    // Автодополнение. Параметры те же (документ и позиция каретки), ответ —
    // сигналом completionResult(); устаревший ответ отбрасывается так же, как
    // у наведения: пока сервер думал, текст мог измениться.
    void requestCompletion(const QString &path, int line, int character);
    // Подсказка параметров: сервер отдаёт подписи вызова и номер активного
    // параметра. Спрашивают по '(' и ',' — то есть там, где редактор и так
    // понимает, что каретка внутри вызова. Ответ — сигналом
    // signatureHelpResult().
    void requestSignatureHelp(const QString &path, int line, int character);
    // Подсказки внутри кода (выведенные типы, имена параметров, длина массива).
    // Диапазон — строки с нуля: QML просит только видимую часть, иначе на
    // большом файле сервер считал бы подсказки для всего документа.
    void requestInlayHints(const QString &path, int startLine, int endLine);

    // Переименование символа. Сначала prepareRename — можно ли вообще трогать
    // это место и какое слово сервер считает именем; потом rename с новым
    // именем — он возвращает правки по всему проекту (WorkspaceEdit).
    // Подготовка важна для агента: без неё любая ошибка в позиции выглядела бы
    // как «правок нет», а применять чужие правки вслепую нельзя.
    void requestPrepareRename(const QString &path, int line, int character);
    void requestRename(const QString &path, int line, int character, const QString &newName);
    // Форматирование диапазона: строки и колонки с нуля. Агенту нужно после
    // своей правки — выровнять только тронутое, а не весь файл.
    void requestRangeFormatting(const QString &path, int startLine, int startCharacter, int endLine,
                                int endCharacter);
    // Форматирование всего файла: textDocument/formatting. Диапазон не нужен —
    // нужен открытый документ (см. LspManager::prepareDocument). Ответ —
    // сигналом formattingResult, правки в том же виде, что у диапазона.
    void requestFormatting(const QString &path);
    // Быстрые правки: что сервер предлагает в этой позиции (добавить #include,
    // Q_OBJECT, импорт). diagnostics — те строки панели «Проблемы», что
    // относятся к позиции: по ним сервер и выбирает действия. Ответ — сигналом
    // codeActionsResult(), где у каждого действия есть номер с 1.
    void requestCodeActions(const QString &path, int line, int character,
                            const QVariantList &diagnostics = {});
    // Применить действие с номером index (с 1) из последнего ответа для этой
    // позиции. Правки приходят сигналом codeActionEditResult() в том же виде,
    // что у rename: {available, message, files:[{path, edits}]}. Если у
    // действия нет edit, но есть command — клиент сам зовёт codeAction/resolve
    // или workspace/executeCommand (что объявил сервер).
    void requestApplyCodeAction(const QString &path, int line, int character, int index);
    // «Кто это зовёт» (outgoing=false) и «кого зовёт» (outgoing=true):
    // prepareCallHierarchy по позиции, затем callHierarchy/incomingCalls или
    // outgoingCalls по первому найденному символу — два ответа сервера на один
    // вызов. Ответ — сигналом callHierarchyResult(); у чужих звонков есть
    // диапазон вызова (fromRanges), по нему видно, где именно зовут.
    void requestCallHierarchy(const QString &path, int line, int character, bool outgoing = false);
    // Диагностика по запросу (3.17): push приходит когда захочет сервер, а этот
    // запрос отвечает сразу после правки. Уходит previousResultId прошлого
    // ответа — на него сервер может ответить «unchanged» и не слать список.
    // Ответ приходит и сигналом diagnostics() (модели панели всё равно,
    // откуда взялось), и отдельным pullDiagnostics() — агенту нужно дождаться
    // именно своего ответа, а push он отличить не мог бы.
    void requestDiagnostics(const QString &path);

    // Для тестов и лога.
    int receivedCount() const { return m_received; }
    int sentCount() const { return m_sent; }

signals:
    void ready();
    // Сервер не поднялся или сломался: дальше звать его бессмысленно.
    void failed(const QString &reason);
    // Диагностика по файлу: {line, character, endLine, endCharacter, severity,
    // message, source, code} — строки и колонки с нуля, как в LSP.
    void diagnostics(const QString &path, const QVariantList &items);
    // Ответ на requestDiagnostics — тот же список, но отдельным сигналом:
    // по diagnostics() не видно, push это или ответ, а вызов агента должен
    // завершаться ответом, а не срезом, который сервер прислал сам.
    void pullDiagnostics(const QString &path, const QVariantList &items);
    // Семантические токены: {line, character, length, type, modifiers} —
    // type уже имя из легенды, а не индекс.
    void semanticTokens(const QString &path, const QVariantList &tokens);
    // Наведение: text — содержимое contents, уже склеенное в обычный текст.
    // Пустая строка — сервер ничего не сказал (или ответ устарел).
    void hoverResult(const QString &path, int line, int character, const QString &text);
    // Определение: {path, line, character} — целей может быть несколько
    // (перегрузки, объявления в разных файлах).
    void definitionResult(const QString &path, int line, int character,
                          const QVariantList &locations);
    // Реализация и тип: места того же вида, что у definition
    // ({path, line, character, endLine, endCharacter}). Сигналы отдельные:
    // вызывающий должен знать, на что он смотрит, — «перейти к реализации」
    // и «перейти к определению» ведут в разные места одного символа.
    void implementationResult(const QString &path, int line, int character,
                              const QVariantList &locations);
    void typeDefinitionResult(const QString &path, int line, int character,
                              const QVariantList &locations);
    // Ссылки: {path, line, character, endLine, endCharacter} — те же места, что
    // у definition, но их обычно много и они в разных файлах (в том числе
    // в тех, которых сервер не открывал).
    void referencesResult(const QString &path, int line, int character,
                          const QVariantList &locations);
    // Объявления по имени: {name, kindName, container, path, line, character}.
    // Пустой список — сервер ответил «нет такого», а не промолчал: молчание
    // видно по отсутствию сигнала вовсе.
    void workspaceSymbolsResult(const QString &query, const QVariantList &items);
    // Карта файла: {name, kindName, container, detail, depth, line, endLine,
    // blockEndLine} — дерево уже развёрнуто в порядке появления (глубина — в
    // depth, контейнер собран из имён родителей). line — строка имени, а
    // blockEndLine — конец всего объявления: крошки и закреплённая строка
    // живут по второму, переход по палитре — по первому. Пустой список — в
    // файле нет объявлений.
    void documentSymbolsResult(const QString &path, const QVariantList &items);
    // Автодополнение: {label, detail, kind, kindName, sortText, filterText,
    // newText, edit:{line, character, endLine, endCharacter, newText},
    // additionalEdits:[то же]} — уже в порядке выдачи (sortText, затем label).
    // Пустой edit — сервер диапазон не задал, заменять набранный префикс
    // должен интерфейс. Пустой список — вариантов нет.
    void completionResult(const QString &path, int line, int character, const QVariantList &items);
    // Подсказка параметров: {signatures:[{label, documentation,
    // parameters:[{label, documentation}]}], activeSignature, activeParameter}.
    // Пустой signatures — сервер промолчал (каретка не в вызове).
    void signatureHelpResult(const QString &path, int line, int character, const QVariantMap &help);
    // Подсказки в коде: {line, character, label, kindName, paddingLeft,
    // paddingRight} — координаты LSP, строки и колонки с нуля.
    void inlayHintsResult(const QString &path, const QVariantList &hints);
    // Подготовка переименования: {available, line, character, endLine,
    // endCharacter, placeholder, message}. available=false — сервер
    // переименовать не даёт, в message причина.
    void prepareRenameResult(const QString &path, int line, int character, const QVariantMap &info);
    // Правки переименования: {available, message, files:[{path,
    // edits:[{line, character, endLine, endCharacter, newText}]}]}.
    // available=false — правок нет или сервер предложил операции с файлами (их
    // не применяем).
    void renameResult(const QString &path, int line, int character, const QVariantMap &edit);
    // Форматирование диапазона: [{line, character, endLine, endCharacter,
    // newText}].
    void rangeFormattingResult(const QString &path, const QVariantList &edits);
    // Форматирование всего файла — те же правки, что у диапазона, но их может
    // быть много: сервер выравнивает файл целиком.
    void formattingResult(const QString &path, const QVariantList &edits);
    // Быстрые правки: [{index, title, kind, preferred, disabled, hasEdit,
    // command}]. index — с 1, его же ждёт requestApplyCodeAction. disabled —
    // причина, по которой сервер действие не даёт; пусто — доступно. Пустой
    // список — сервер ничего не предложил (диагностики нет или она не исправима
    // автоматически).
    void codeActionsResult(const QString &path, int line, int character,
                           const QVariantList &actions);
    // Результат применения действия: {available, message, files:[...]} — как у
    // renameResult, плюс applied=true, если сервер выполнил команду сам и
    // править файлы нечего (executeCommand вернул null).
    void codeActionEditResult(const QString &path, int line, int character,
                              const QVariantMap &edit);
    // Иерархия вызовов: {available, message, direction:"incoming"/"outgoing",
    // item:{name, kindName, path, line, character}, calls:[{name, kindName, path,
    // line, character, fromRanges:[{line, character, endLine, endCharacter}]}]}.
    // available=false — сервер не умеет или символа в позиции нет, причина в
    // message. Пустой calls — символ есть, но его никто не зовёт (incoming) или
    // он сам никого не зовёт (outgoing).
    void callHierarchyResult(const QString &path, int line, int character,
                             const QVariantMap &hierarchy);
    void message(const QString &text);

private:
    void onReadyRead();
    void onProcessError(QProcess::ProcessError error);
    void onFinished(int exitCode, QProcess::ExitStatus status);

    void sendMessage(const QJsonObject &message);
    void sendNotification(const QString &method, const QJsonObject &params = QJsonObject());
    void sendRequest(const QString &method, const QJsonObject &params, int id);

    void handleMessage(const QJsonObject &message);
    void handleResponse(const QJsonObject &response);
    void handleNotification(const QJsonObject &notification);
    void handleServerRequest(const QJsonObject &request);
    void handleInitializeResult(const QJsonObject &result);
    void handleSemanticTokensResponse(int id, const QJsonObject &result);
    // data → {line, character, length, type, modifiers}: индексы легенды
    // разворачиваются в имена, дельты строк и колонок — в абсолютные позиции.
    QVariantList decodeSemanticData(const QJsonArray &data) const;
    // LSP-позиция смещения внутри текста: {line, character} с нуля.
    static QJsonObject positionAt(const QString &text, int offset);
    // Общий хвост didChange: версия, contentChanges и запомненный текст.
    void sendChange(const QString &path, const QJsonArray &contentChanges, const QString &text);
    void handleHoverResponse(int id, const QJsonValue &result);
    void handleDefinitionResponse(int id, const QJsonValue &result);
    void handleImplementationResponse(int id, const QJsonValue &result);
    void handleTypeDefinitionResponse(int id, const QJsonValue &result);
    // Общий разбор ответа «где объявлено или где реализовано»: definition,
    // implementation и typeDefinition отвечают одинаково
    // (Location | Location[] | LocationLink[]) и отличаются только сигналом.
    // false — ответ устарел или спрошен не про этот документ: сигнала не будет.
    bool takeLocationAnswer(int id, const QJsonValue &result, QString *path, int *line,
                            int *character, QVariantList *locations);
    void handleReferencesResponse(int id, const QJsonValue &result);
    void handleCompletionResponse(int id, const QJsonValue &result);
    void handleSignatureHelpResponse(int id, const QJsonValue &result);
    void handleInlayHintsResponse(int id, const QJsonValue &result);
    void handlePrepareRenameResponse(int id, const QJsonValue &result);
    void handleRenameResponse(int id, const QJsonValue &result);
    void handleRangeFormattingResponse(int id, const QJsonValue &result);
    void handleFormattingResponse(int id, const QJsonValue &result);
    void handleCodeActionsResponse(int id, const QJsonValue &result);
    void handleCallHierarchyPrepareResponse(int id, const QJsonValue &result);
    // Разбор incomingCalls и outgoingCalls: поля ответа одни и те же, разница
    // только в ключе item — from у входящих, to у исходящих.
    void handleCallsResponse(int id, const QJsonValue &result, bool outgoing);
    // Общий хвост применения действия: у resolved-действия и у ответа
    // workspace/executeCommand приходит один и тот же WorkspaceEdit.
    void handleCodeActionEditResponse(int id, const QString &method, const QJsonValue &result);
    // Отправить правки действия: edit — сразу, иначе resolve (если сервер
    // объявил resolveProvider), иначе executeCommand. allowResolve=false во
    // второй заход: resolved-действие без edit дальше идёт в команду.
    void sendCodeActionEdit(const QString &path, int line, int character, const QJsonObject &action,
                            bool allowResolve = true);
    void handleDiagnostics(const QJsonObject &params);
    // Ответ на textDocument/diagnostic: kind «full» — список, «unchanged» —
    // ничего не изменилось с прошлого resultId (сигнала не будет).
    void handleDiagnosticsResponse(int id, const QJsonValue &result);
    // Разбор items диагностики: общий для push и pull — поля одни и те же.
    QVariantList diagnosticItems(const QJsonArray &entries) const;
    // Хвост запроса диагностики: снять пометку «в полёте» и, если просили
    // обновление, пока сервер думал, спросить снова.
    void finishDiagnosticsRequest(int id, bool dropResultId);
    // Общий путь запросов с позицией:
    // textDocument/{hover,definition,references, completion,signatureHelp}.
    // extra — дополнительные поля params (у references это context),
    // contextExtra — что запомнить про запрос сверх позиции (у иерархии
    // вызовов — направление).
    void requestAtPosition(const QString &method, const QString &path, int line, int character,
                           const QJsonObject &extra = QJsonObject(),
                           const QVariantMap &contextExtra = QVariantMap());
    // Версия документа та же, что была при запросе: иначе ответ устарел.
    bool responseIsFresh(int id, const QString &path) const;
    // Забыть всё, что в полёте: сервер остановлен или упал.
    void clearPendingRequests();

    void sendInitialize();
    void fail(const QString &reason);

    QProcess *m_process = nullptr;
    ServerConfig m_config;
    QString m_rootPath;
    QString m_rootUri;

    QByteArray m_buffer;
    // Плановое завершение: QProcess и в этот момент шлёт finished, и без флага
    // штатный выход выглядел бы в логе как падение сервера.
    bool m_stopping = false;
    int m_nextId = 1;
    int m_received = 0;
    int m_sent = 0;
    bool m_ready = false;
    QString m_status;

    // Легенда сервера: по индексу в данных токенов берутся имена.
    QStringList m_tokenTypes;
    QStringList m_tokenModifiers;
    // Умеет ли сервер semanticTokens/full/delta (объявлено в initialize).
    bool m_semanticDelta = false;
    // Возможности из initialize (см. supportsReferences и соседние): bool или
    // объект с опциями — для клиента это одно «умеет».
    bool m_referencesProvider = false;
    bool m_implementationProvider = false;
    bool m_typeDefinitionProvider = false;
    bool m_workspaceSymbolProvider = false;
    bool m_documentSymbolProvider = false;
    // Имя, которое искали: сервер его не возвращает, а вызывающему нужно
    // отличать свой ответ от чужого запроса.
    QString m_symbolQuery;
    bool m_pullDiagnostics = false;
    bool m_signatureHelpProvider = false;
    bool m_inlayHintProvider = false;
    bool m_renameProvider = false;
    bool m_rangeFormattingProvider = false;
    bool m_formattingProvider = false;
    bool m_codeActionProvider = false;
    // codeActionProvider.resolveProvider: сервер доскажет edit по запросу
    // codeAction/resolve (у clangd edit приходит сразу, у части серверов —
    // нет).
    bool m_codeActionResolve = false;
    bool m_executeCommandProvider = false;
    bool m_callHierarchyProvider = false;
    bool m_incomingCallsProvider = false;
    bool m_outgoingCallsProvider = false;
    // Символ, про который спросили incomingCalls (по id запроса): сервер ждёт
    // его обратно целиком в поле item, а взять его можно только из ответа на
    // prepareCallHierarchy.
    QHash<int, QJsonObject> m_callItems;
    // Последний набор действий по позиции (ключ — path, строка, колонка): по
    // нему requestApplyCodeAction берёт действие с нужным номером. Действие
    // целиком нужно, чтобы отправить его в resolve — там повторяют объект как
    // есть.
    QHash<QString, QVector<QJsonObject>> m_codeActions;
    // Последний набор токенов по файлу: сырой data (пятёрки чисел) и resultId.
    // Дельта правит именно data, поэтому разобранный список для этого не
    // годится.
    QHash<QString, QJsonArray> m_tokenData;
    QHash<QString, QString> m_tokenResultIds;
    // Запрос токенов в полёте (path → id): второй запрос до ответа отправлять
    // нельзя — обе дельты легли бы на один и тот же previousResultId.
    QHash<QString, int> m_tokenRequests;
    // Просили обновить токены, пока запрос был в полёте: повторим после ответа.
    QSet<QString> m_tokenRefetch;
    // Диагностика по запросу: resultId прошлого ответа (path → id) и запрос
    // в полёте. Второй запрос до ответа отправлять нельзя: сервер ответил бы
    // «unchanged» на устаревший resultId, и свежая диагностика потерялась бы.
    QHash<QString, QString> m_diagResultIds;
    QHash<QString, int> m_diagRequests;
    QSet<QString> m_diagRefetch;

    // Версии открытых документов (didOpen=1, дальше +1 на didChange).
    QHash<QString, int> m_versions;
    // textDocumentSync.change, как его объявил сервер: 1 — Full, 2 — Incremental.
    int m_syncKind = 1;
    // Текст, который сервер считает текущим у себя. Нужен, чтобы считать
    // диапазоны правок: они задаются в координатах до этой правки.
    QHash<QString, QString> m_documentText;
    // Запросы в полёте: id → метод. По методу решается, что делать с ответом.
    QHash<int, QString> m_requests;
    // Запросы в полёте: id → путь файла и версия документа на момент запроса.
    // Путь нужен всем ответам (токены, наведение, определение), версия — для
    // отбрасывания устаревших.
    QHash<int, QString> m_requestPaths;
    QHash<int, int> m_requestVersions;
    // Позиция запроса (line, character): ответ несёт её обратно, чтобы QML
    // сопоставил подсказку с тем местом, где сейчас мышь, а не с тем, где она
    // была на момент отправки.
    QHash<int, QVariantMap> m_requestContexts;
};
