// Инструменты LSP: карта файла, ссылки, диагностика, иерархия
// вызовов, переименование, быстрые правки, формат после правки.
//
// Часть ChatController: см. src/ai/ChatControllerPrivate.h и ChatController.h.

#include "ai/ChatController.h"

#include "ai/ChatControllerPrivate.h"

using namespace chui::ai::chatdetail;

// Агент спрашивает тот же сервер, что и редактор: второй clangd/qmlls на
// проект — лишняя память и расхождение с первым в диагностике.
void ChatController::setLsp(LspManager *lsp)
{
    if (m_lsp == lsp)
        return;
    if (m_lsp)
        disconnect(m_lsp, nullptr, this, nullptr);
    m_lsp = lsp;
    if (!m_lsp)
        return;
    connect(m_lsp, &LspManager::references, this,
            [this](const QString &path, int line, int character, const QVariantList &locations) {
                finishReferences(path, line, character, locations);
            });
    connect(m_lsp, &LspManager::workspaceSymbols, this,
            [this](const QString &query, const QVariantList &items) {
                finishWorkspaceSymbols(query, items);
            });
    // Карта файла: тем же сигналом отвечает сервер и на запрос редактора — свой
    // ответ узнаётся по пути (см. finishDocumentSymbols).
    connect(m_lsp, &LspManager::documentSymbols, this,
            [this](const QString &path, const QVariantList &items) {
                finishDocumentSymbols(path, items);
            });
    connect(m_lsp, &LspManager::callHierarchy, this,
            [this](const QString &path, int line, int character, const QVariantMap &hierarchy) {
                finishCallHierarchy(path, line, character, hierarchy);
            });
    connect(m_lsp, &LspManager::prepareRename, this,
            [this](const QString &path, int line, int character, const QVariantMap &info) {
                finishPrepareRename(path, line, character, info);
            });
    connect(m_lsp, &LspManager::rename, this,
            [this](const QString &path, int line, int character, const QVariantMap &edit) {
                finishRename(path, line, character, edit);
            });
    connect(m_lsp, &LspManager::rangeFormatting, this,
            [this](const QString &path, const QVariantList &edits) { finishFormat(path, edits); });
    // Быстрые правки: тем же сигналом ходит и панель «Проблемы» — по позиции
    // и номеру поколения видно, наш это ответ или чужой.
    connect(m_lsp, &LspManager::codeActions, this,
            [this](const QString &path, int line, int character, const QVariantList &actions) {
                finishCodeActions(path, line, character, actions);
            });
    connect(m_lsp, &LspManager::codeActionEdit, this,
            [this](const QString &path, int line, int character, const QVariantMap &edit) {
                finishCodeActionEdit(path, line, character, edit);
            });
    // Диагностика: push и ответ на запрос приходят разными сигналами (push —
    // в diagnostics(), его читает модель панели), поэтому вызов агента ждёт
    // именно ответ по файлу из m_diagPending (см. finishPullDiagnostics).
    connect(m_lsp, &LspManager::pullDiagnostics, this,
            [this](const QString &path, const QVariantList &items) {
                finishPullDiagnostics(path, items);
            });
}

// Диагностика принадлежит ApplicationController и живёт в UI-потоке; агенту
// нужен только срез, поэтому связи нет — есть указатель, из которого ветка
// `diagnostics` берёт список перед вызовом инструмента.
void ChatController::setDiagnostics(DiagnosticsModel *diagnostics)
{
    m_diagnostics = diagnostics;
}

ChatController::~ChatController()
{
    // Разговор — на диск: закрытие окна не должно стоить последнего хода.
    if (m_threadSaveTimer)
        m_threadSaveTimer->stop();
    saveThread();
    if (m_reply)
        m_reply->abort();
    if (m_balanceReply)
        m_balanceReply->abort();
    abortCommand();
    abortWeb();
    // Браузер агента — процесс Chrome: закрытие окна не должно оставлять его
    // жить в фоне (он держал бы и память, и соединения).
    abortBrowser();
}

// find_references — «кто это использует»: одна позиция вместо чтения кучи
// файлов через search_text (там шум в комментариях и лишние read_file).
// Ответ приходит не сразу, поэтому у вызова свой путь: запрос серверу, затем
// чтение строк-контекста и completeCallAsync, как у остальных инструментов.
void ChatController::startReferences(const QJsonObject &call, const QJsonObject &arguments)
{
    const QString path = arguments.value(QStringLiteral("path")).toString().trimmed();
    // Строка — с 1, как у read_file; колонка — тоже с 1 и необязательна:
    // объявление символа почти всегда одно на строке.
    const int line = arguments.value(QStringLiteral("line")).toInt(0);
    const int character = qMax(1, arguments.value(QStringLiteral("character")).toInt(1));

    bool inside = false;
    const QString absolute = FileTools::resolveInProject(m_projectRoot, path, &inside);
    if (!inside) {
        completeCallAsync(call, QStringLiteral("путь вне проекта: %1").arg(path), 0, false);
        return;
    }
    if (line < 1) {
        completeCallAsync(call,
                          QStringLiteral("нужна строка с 1: find_references ищет символ в позиции"),
                          0, false);
        return;
    }
    if (!m_lsp) {
        completeCallAsync(call,
                          QStringLiteral("языкового сервера нет: кто это использует — ищи "
                                         "search_text"),
                          0, false);
        return;
    }
    // Файл, которого сервер не знает, менеджер откроет сам (этап 0): иначе
    // запрос ушёл бы в пустоту, а «ссылок нет» было бы ложью.
    const QString relative = QDir(m_projectRoot).relativeFilePath(absolute);
    if (!m_lsp->prepareDocument(absolute)) {
        completeCallAsync(
            call,
            QStringLiteral("%1: языкового сервера для файла нет — ищи search_text").arg(relative),
            0, false);
        return;
    }
    // Сервер поднимается отдельным процессом: честнее сказать «повтори», чем
    // выдать «не умеет» на сервер, который ещё не ответил на initialize.
    if (m_lsp->serverState(absolute) == QLatin1String("starting")) {
        completeCallAsync(call,
                          QStringLiteral("сервер ещё запускается: повтори вызов через пару секунд"),
                          0, false);
        return;
    }
    if (!m_lsp->supportsReferences(absolute)) {
        completeCallAsync(call,
                          QStringLiteral("сервер не умеет references: кто это использует — ищи "
                                         "search_text"),
                          0, false);
        return;
    }

    // Ожидание ответа: позиция запоминается (по ней отличаем свой ответ от
    // чужого), номер поколения — чтобы «стоп» или новый ход его отменили.
    m_refCall = call;
    m_refPath = absolute;
    m_refLine = line - 1;
    m_refCharacter = character - 1;
    m_refSeq = ++m_toolSeq;
    m_lsp->requestReferences(absolute, m_refLine, m_refCharacter);
}

void ChatController::finishReferences(const QString &path, int line, int character,
                                      const QVariantList &locations)
{
    if (m_refCall.isEmpty() || !m_busy || m_refSeq != m_toolSeq)
        return;
    // Ответ мог прийти на запрос редактора (он спрашивает тем же сигналом) —
    // чужое место вызов агента не завершает.
    if (path != m_refPath || line != m_refLine || character != m_refCharacter)
        return;
    const QJsonObject call = m_refCall;
    m_refCall = QJsonObject();
    const int elapsedMs = int(m_toolClock.elapsed());
    qInfo("[INFO] TOOL find_references ok=1 %dms refs=%d", elapsedMs, int(locations.size()));
    // Карточка готовится в фоне, как у остальных инструментов: шаговый цикл
    // продолжается из её finished.
    completeCallAsync(call, FileTools::formatReferences(m_projectRoot, locations), elapsedMs, true);
}

// find_symbol — «где объявлен»: имя спрашивают у сервера (workspace/symbol),
// а не ищут чтением файлов. Позиция не нужна, документ открывать не надо:
// сервер отвечает по своему индексу проекта.
void ChatController::startFindSymbol(const QJsonObject &call, const QJsonObject &arguments)
{
    const QString query = arguments.value(QStringLiteral("query")).toString().trimmed();
    if (query.isEmpty()) {
        completeCallAsync(call, QStringLiteral("нужно имя: query (например, ChatController::send)"),
                          0, false);
        return;
    }
    if (!m_lsp) {
        completeCallAsync(call,
                          QStringLiteral("языкового сервера нет: где объявлен символ — "
                                         "file_skeleton или search_text"),
                          0, false);
        return;
    }
    // prepare поднимает сервер, если ни один ещё не запущен: без него поиск
    // по имени молчал бы, и «где объявлен» превращалось бы в отказ новичку.
    if (!m_lsp->prepareWorkspaceSymbols()) {
        completeCallAsync(call,
                          QStringLiteral("сервер не ищет по имени (workspace/symbol) или ещё "
                                         "запускается: повтори или ищи file_skeleton/search_text"),
                          0, false);
        return;
    }
    m_symbolCall = call;
    m_symbolQuery = query;
    m_symbolSeq = ++m_toolSeq;
    m_lsp->requestWorkspaceSymbols(query);
}

void ChatController::finishWorkspaceSymbols(const QString &query, const QVariantList &items)
{
    if (m_symbolCall.isEmpty() || !m_busy || m_symbolSeq != m_toolSeq)
        return;
    // Сервер отвечает тем же сигналом на чужие запросы — сверяем имя.
    if (query != m_symbolQuery)
        return;
    const QJsonObject call = m_symbolCall;
    m_symbolCall = QJsonObject();
    const int elapsedMs = int(m_toolClock.elapsed());
    qInfo("[INFO] TOOL find_symbol ok=1 %dms symbols=%d", elapsedMs, int(items.size()));
    completeCallAsync(call, FileTools::formatWorkspaceSymbols(m_projectRoot, query, items),
                      elapsedMs, true);
}

// file_skeleton: карта файла от сервера (documentSymbol) — сигнатуры, типы и
// вложенность по документации сервера, а не по отступам. false — сервера нет,
// файл ему незнаком или он ещё стартует: тогда работает своя карта (Skeleton).
bool ChatController::startSkeletonFromServer(const QJsonObject &call, const QJsonObject &arguments)
{
    if (!m_lsp)
        return false;
    const QString path = arguments.value(QStringLiteral("path")).toString().trimmed();
    if (path.isEmpty())
        return false;
    bool inside = false;
    const QString absolute = FileTools::resolveInProject(m_projectRoot, path, &inside);
    if (!inside)
        return false; // отказ и его текст — те же, что у FileTools
    // prepareDocument и поднимает сервер, и открывает документ: documentSymbol
    // спрашивает открытый документ, а не диск.
    if (!m_lsp->prepareDocument(absolute) || !m_lsp->supportsDocumentSymbol(absolute))
        return false;
    m_skelCall = call;
    m_skelPath = absolute;
    m_skelArguments = arguments;
    m_skelSeq = ++m_toolSeq;
    m_skelTimer->start();
    m_lsp->requestDocumentSymbol(absolute);
    return true;
}

void ChatController::finishDocumentSymbols(const QString &path, const QVariantList &items)
{
    if (m_skelCall.isEmpty() || path != m_skelPath)
        return;
    m_skelTimer->stop();
    const QJsonObject call = m_skelCall;
    m_skelCall = QJsonObject();
    const int elapsedMs = int(m_toolClock.elapsed());
    qInfo("[INFO] TOOL file_skeleton ok=1 %dms server=1 symbols=%d", elapsedMs, int(items.size()));
    // Путь — от корня проекта, как у остальных инструментов: абсолютный путь
    // модели ничего не говорит о проекте.
    const QString relative = QDir(m_projectRoot).relativeFilePath(path);
    completeCallAsync(call, FileTools::formatDocumentSymbols(relative, items), elapsedMs, true);
}

// Сервер промолчал: карту строит своя ветка (FileTools + Skeleton), а не
// пустота. Таймер один — второй вызов шага его перезапускает.
void ChatController::timeoutSkeleton()
{
    if (m_skelCall.isEmpty())
        return;
    const QJsonObject call = m_skelCall;
    const QJsonObject arguments = m_skelArguments;
    m_skelCall = QJsonObject();
    qInfo("[INFO] TOOL file_skeleton server timeout %dms", kSkeletonTimeoutMs);
    startFileTool(call, QStringLiteral("file_skeleton"), arguments);
}

// call_hierarchy — «кто это зовёт» и обратный ход «кого зовёт»: уводит вверх
// или вниз по символу. Путь тот же: запрос серверу, два его ответа
// (prepareCallHierarchy, затем incomingCalls/outgoingCalls) и completeCallAsync
// с готовым списком — без чтения файлов моделью.
void ChatController::startCallHierarchy(const QJsonObject &call, const QJsonObject &arguments)
{
    const QString path = arguments.value(QStringLiteral("path")).toString().trimmed();
    const int line = arguments.value(QStringLiteral("line")).toInt(0);
    const int character = qMax(1, arguments.value(QStringLiteral("character")).toInt(1));
    // Направление — одна строка в аргументах, а не второй инструмент: протокол
    // тот же, и второй инструмент стоил бы ~100 токенов схемы на каждом шаге.
    // Пусто — привычное «кто зовёт»: так велит себя call_hierarchy в правиле.
    const QString direction =
        arguments.value(QStringLiteral("direction")).toString().trimmed().toLower();
    const bool outgoing =
        direction == QLatin1String("outgoing") || direction == QLatin1String("out");
    if (!direction.isEmpty() && !outgoing && direction != QLatin1String("incoming") &&
        direction != QLatin1String("in")) {
        completeCallAsync(call,
                          QStringLiteral("direction: incoming (кто зовёт) или outgoing "
                                         "(кого зовёт), а не «%1»")
                              .arg(direction),
                          0, false);
        return;
    }

    bool inside = false;
    const QString absolute = FileTools::resolveInProject(m_projectRoot, path, &inside);
    if (!inside) {
        completeCallAsync(call, QStringLiteral("путь вне проекта: %1").arg(path), 0, false);
        return;
    }
    if (line < 1) {
        completeCallAsync(call,
                          QStringLiteral("нужна строка с 1: call_hierarchy ищет символ в позиции"),
                          0, false);
        return;
    }
    if (!m_lsp) {
        completeCallAsync(call,
                          outgoing ? QStringLiteral("языкового сервера нет: кого зовёт символ — "
                                                    "ищи search_text")
                                   : QStringLiteral("языкового сервера нет: кто это зовёт — ищи "
                                                    "search_text"),
                          0, false);
        return;
    }
    const QString relative = QDir(m_projectRoot).relativeFilePath(absolute);
    if (!m_lsp->prepareDocument(absolute)) {
        completeCallAsync(
            call,
            QStringLiteral("%1: языкового сервера для файла нет — ищи search_text").arg(relative),
            0, false);
        return;
    }
    if (m_lsp->serverState(absolute) == QLatin1String("starting")) {
        completeCallAsync(call,
                          QStringLiteral("сервер ещё запускается: повтори вызов через пару секунд"),
                          0, false);
        return;
    }
    // Направления проверяются отдельно: сервер вправе объявить один ход и не
    // объявить другой, и молчание вернулось бы как «вызовов нет».
    const bool supported =
        outgoing ? m_lsp->supportsOutgoingCalls(absolute) : m_lsp->supportsIncomingCalls(absolute);
    if (!supported) {
        completeCallAsync(
            call,
            outgoing ? QStringLiteral("сервер не умеет искать исходящие вызовы "
                                      "(callHierarchy/outgoingCalls): кого зовёт символ — ищи "
                                      "search_text")
                     : QStringLiteral("сервер не умеет искать вызовы "
                                      "(callHierarchy/incomingCalls): кто это зовёт — ищи "
                                      "search_text"),
            0, false);
        return;
    }

    m_callCall = call;
    m_callPath = absolute;
    m_callLine = line - 1;
    m_callCharacter = character - 1;
    m_callOutgoing = outgoing;
    m_callSeq = ++m_toolSeq;
    m_lsp->requestCallHierarchy(absolute, m_callLine, m_callCharacter, m_callOutgoing);
}

void ChatController::finishCallHierarchy(const QString &path, int line, int character,
                                         const QVariantMap &hierarchy)
{
    if (m_callCall.isEmpty() || !m_busy || m_callSeq != m_toolSeq)
        return;
    // Тем же сигналом отвечает сервер и на запрос редактора — чужое место
    // вызов агента не завершает.
    if (path != m_callPath || line != m_callLine || character != m_callCharacter)
        return;
    const QJsonObject call = m_callCall;
    m_callCall = QJsonObject();
    const int elapsedMs = int(m_toolClock.elapsed());
    const bool available = hierarchy.value(QStringLiteral("available")).toBool();
    const int count = hierarchy.value(QStringLiteral("calls")).toList().size();
    qInfo("[INFO] TOOL call_hierarchy ok=%d %dms calls=%d direction=%s", int(available), elapsedMs,
          count, m_callOutgoing ? "outgoing" : "incoming");
    // available=false — вызов закрывается ошибкой с причиной в тексте: модель
    // должна знать, что ответа нет, а не считать пустой список «никто не зовёт».
    completeCallAsync(call, FileTools::formatCallHierarchy(m_projectRoot, hierarchy), elapsedMs,
                      available);
}

// diagnostics — срез модели панели «Проблемы». Push-диагностика приходит когда
// захочет сервер, а агент пишет файлы мимо редактора: у clangd 3.17 после такой
// правки шаг видел бы прежнее «чисто». Поэтому сначала спрашиваем сервер сами
// (textDocument/diagnostic), и только потом берём срез — ждём не дольше
// kDiagnosticsTimeoutMs, без сервера ответ тот же, что раньше.
void ChatController::startDiagnostics(const QJsonObject &call, const QJsonObject &arguments)
{
    const QString path = arguments.value(QStringLiteral("path")).toString().trimmed();
    QString filter;
    if (!path.isEmpty()) {
        bool inside = false;
        filter = FileTools::resolveInProject(m_projectRoot, path, &inside);
        if (!inside) {
            completeCallAsync(call, QStringLiteral("путь вне проекта: %1").arg(path), 0, false);
            return;
        }
    }
    if (!m_diagnostics) {
        completeCallAsync(call, QStringLiteral("диагностики нет: панель «Проблемы» не подключена"),
                          0, false);
        return;
    }

    // Кого спрашивать: конкретный файл или всё, что сервер держит открытым.
    // Закрытые файлы спросить нельзя — их у сервера нет, и это честно.
    QStringList targets;
    if (m_lsp)
        targets = filter.isEmpty() ? m_lsp->openDocuments() : QStringList{filter};

    QSet<QString> pending;
    for (const QString &target : std::as_const(targets)) {
        // prepareDocument открывает файл у сервера (или говорит, что языка
        // без сервера нет) — без этого запрос ушёл бы в пустоту.
        if (!m_lsp->prepareDocument(target))
            continue;
        if (!m_lsp->supportsPullDiagnostics(target))
            continue;
        pending.insert(target);
    }

    m_diagCall = call;
    m_diagFilter = filter;
    m_diagPending.clear();
    if (pending.isEmpty()) {
        // Спрашивать некого: сервера нет, он ещё поднимается или не умеет pull.
        completeDiagnostics();
        return;
    }
    for (const QString &target : std::as_const(pending))
        m_lsp->requestDiagnostics(target);
    m_diagPending = pending;
    m_diagSeq = ++m_toolSeq;
    m_diagTimer->start();
}

void ChatController::finishPullDiagnostics(const QString &path, const QVariantList &items)
{
    Q_UNUSED(items)
    // Автопроверка правки ждёт ответа по своему файлу и живёт вне вызова
    // `diagnostics`: свой хвост, свой таймер (см. startPostEditCheck).
    if (!m_checkPath.isEmpty() && path == m_checkPath) {
        // Модель панели обновляется сигналом diagnostics — он идёт раньше
        // pullDiagnostics, но полагаться на порядок подключений не будем:
        // срез читаем следующим витком, когда модель уже обновлена.
        QTimer::singleShot(0, this, [this, path]() {
            if (m_checkPath == path)
                completePostEditCheck();
        });
        return;
    }
    if (m_diagCall.isEmpty() || m_diagSeq != m_toolSeq)
        return;
    // Ответ мог прийти на запрос редактора — он идёт тем же путём
    // (`LspManager::pullDiagnostics`), поэтому чужой файл вызов не завершает.
    // Push сюда не попадает вовсе: он приходит в `diagnostics()`.
    if (!m_diagPending.remove(path))
        return;
    if (!m_diagPending.isEmpty())
        return;
    // Модель панели обновляется тем же сигналом (ApplicationController подключён
    // раньше), но полагаться на порядок подключений не будем: срез берём
    // следующим витком цикла, когда обработчики сигнала уже отработали.
    const quint64 seq = m_diagSeq;
    QTimer::singleShot(0, this, [this, seq]() {
        if (m_diagSeq == seq && m_toolSeq == seq)
            completeDiagnostics();
    });
}

void ChatController::completeDiagnostics()
{
    m_diagTimer->stop();
    m_diagPending.clear();
    const QJsonObject call = m_diagCall;
    m_diagCall = QJsonObject();
    if (call.isEmpty() || !m_diagnostics)
        return;
    const QVariantList all = m_diagnostics->allDiagnostics();
    const int elapsedMs = int(m_toolClock.elapsed());
    qInfo("[INFO] TOOL diagnostics ok=1 %dms items=%d file=%s", elapsedMs, int(all.size()),
          m_diagFilter.isEmpty() ? "project" : qUtf8Printable(QFileInfo(m_diagFilter).fileName()));
    completeCallAsync(call, FileTools::formatDiagnostics(m_projectRoot, m_diagFilter, all),
                      elapsedMs, true);
}

void ChatController::timeoutPullDiagnostics()
{
    if (m_diagCall.isEmpty() || m_diagSeq != m_toolSeq)
        return;
    // Сервер молчит: отдаём то, что уже есть в модели. «Пусто» лучше висящего
    // шага — агент хотя бы увидит, что сервер не ответил вовремя (в логе).
    qInfo("[INFO] TOOL diagnostics pull timeout %dms pending=%d", kDiagnosticsTimeoutMs,
          int(m_diagPending.size()));
    completeDiagnostics();
}

// Журнал чтения после вызова: обзор по маске приносит отпечатки сразу по
// многим файлам, остальные вызовы — один (stampPath/stamp). Запись на диск ещё
// и сбрасывает индекс проекта: search_text должен видеть файлы как есть.
void ChatController::mergeReadStamps(const QHash<QString, QString> &stamps, bool wrote)
{
    if (stamps.isEmpty())
        return;
    for (auto it = stamps.constBegin(); it != stamps.constEnd(); ++it) {
        // Журнал не растёт бесконечно: длинный ход читает десятки файлов, а
        // старые записи уже не спасают ни от чего — история чтения
        // восстанавливается по требованию.
        if (m_readStamps.size() >= kReadStampsMax && !m_readStamps.contains(it.key()))
            m_readStamps.clear();
        m_readStamps.insert(it.key(), it.value());
    }
    if (wrote)
        ProjectIndex::invalidate(m_projectRoot);
}

void ChatController::notifyLspFilesChanged(const QStringList &paths)
{
    if (!m_lsp || paths.isEmpty())
        return;
    // Список может прийти и от отменённого вызова: запись на диск уже была,
    // и сервер обязан её увидеть. Поэтому вызов не сверяется с m_toolSeq.
    m_lsp->notifyFilesChanged(paths);
}

// Форматирование сразу после своей правки. Диапазон приходит из FileTools
// (общий префикс/суффикс двух версий текста), а применяет его сервер: своё
// форматирование уже есть у clang-format, которое агент и так зовёт через
// run_command, а серверное знает стиль проекта.
//
// Сначала документ переоткрывается: агент пишет файл мимо редактора, и сервер
// иначе считал бы диапазоны по старому тексту (и выровнял бы не то).
bool ChatController::startFormatAfterEdit(const QJsonObject &call, const QString &output,
                                          const QString &stampPath, int startLine, int endLine,
                                          const UndoInfo &undo)
{
    if (!m_lsp || stampPath.isEmpty() || startLine < 0)
        return false;
    const QString absolute = QDir(m_projectRoot).absoluteFilePath(stampPath);
    // Сервер ещё поднимается: запрос ушёл бы в пустоту, и шаг агента ждал бы
    // таймаут. Правка уже на диске — завершаем без форматирования.
    if (m_lsp->serverState(absolute) == QLatin1String("starting"))
        return false;
    m_lsp->closeDocument(absolute);
    // prepareDocument читает файл с диска: это уже новый текст (правка только
    // что легла). false — языка без сервера нет, форматировать некому.
    if (!m_lsp->prepareDocument(absolute))
        return false;
    if (!m_lsp->supportsRangeFormatting(absolute))
        return false;

    m_formatCall = call;
    m_formatPath = absolute;
    m_formatOutput = output;
    m_formatUndo = undo;
    m_formatOk = true;
    m_formatElapsedMs = int(m_toolClock.elapsed());
    m_formatSeq = ++m_toolSeq;
    m_formatTimer->start();
    // Конец диапазона — начало строки после изменённой: так сервер видит
    // последнюю строку целиком, а не до её начала. Если такая строка уже за
    // концом файла, сервер ответит null — тогда форматирования не будет.
    m_lsp->requestRangeFormatting(absolute, startLine, 0, endLine + 1, 0);
    return true;
}

void ChatController::finishFormat(const QString &path, const QVariantList &edits)
{
    if (m_formatCall.isEmpty() || path != m_formatPath)
        return;
    m_formatTimer->stop();
    const QJsonObject call = m_formatCall;
    m_formatCall = QJsonObject();
    const QString output = m_formatOutput;
    const int elapsedMs = m_formatElapsedMs;
    const bool ok = m_formatOk;

    // Сервер промолчал (null): выравнивать нечего, вызов завершается как обычно.
    if (edits.isEmpty()) {
        const UndoInfo undo = m_formatUndo;
        m_formatUndo = UndoInfo();
        // Файл уже записан — автопроверка правки всё равно нужна.
        if (!startPostEditCheck(call, output, elapsedMs, ok, undo, path))
            completeCallAsync(call, output, elapsedMs, ok, undo);
        return;
    }

    // Правки форматирования пишутся тем же путём, что переименование:
    // проверка диапазонов, QSaveFile, отпечатки в журнал чтения. Неудача
    // форматирования не делает вызов ошибочным: правка уже на диске.
    FileTools::Context context{m_projectRoot, m_settings.access};
    context.readStamps = m_readStamps;
    const QVariantList files{
        QVariantMap{{QStringLiteral("path"), QDir(m_projectRoot).relativeFilePath(m_formatPath)},
                    {QStringLiteral("edits"), edits}}};

    auto *watcher = new QFutureWatcher<FileTools::Result>(this);
    connect(
        watcher, &QFutureWatcher<FileTools::Result>::finished, this,
        [this, watcher, call, output, elapsedMs, ok, path, count = int(edits.size())] {
            const FileTools::Result formatted = watcher->result();
            watcher->deleteLater();
            mergeReadStamps(formatted.stamps, !formatted.stamps.isEmpty());
            notifyLspFilesChanged(formatted.writtenPaths);
            const QString text =
                formatted.ok
                    ? output + QStringLiteral("\nотформатировано сервером")
                    : output +
                          QStringLiteral("\nформатирование пропущено: %1").arg(formatted.output);
            qInfo("[INFO] TOOL format ok=%d edits=%d", int(formatted.ok), count);
            if (!m_busy)
                return;
            // Сервер переписал файл ещё раз: откат сверяется с тем, что
            // лежит на диске теперь, иначе он всегда отказывал бы «файл
            // изменён после правки». Снимок при этом тот же — текст до
            // правки агента, а не после форматирования.
            if (formatted.ok && !formatted.stamp.isEmpty())
                m_formatUndo.stamp = formatted.stamp;
            const int doneMs = int(m_toolClock.elapsed());
            const UndoInfo undo = m_formatUndo;
            m_formatUndo = UndoInfo();
            // Форматирование переписало файл ещё раз — проверку делаем
            // после него: иначе ошибки считались бы по другому тексту.
            if (!startPostEditCheck(call, text, doneMs, ok, undo, path))
                completeCallAsync(call, text, doneMs, ok, undo);
        });
    watcher->setFuture(QtConcurrent::run(
        m_agentPool, [context, files]() { return FileTools::applyServerEdits(context, files); }));
}

// Сервер не ответил за kFormatTimeoutMs: вызов завершается без выравнивания,
// с пометкой в выводе — иначе шаг агента висел бы на упавшем сервере.
void ChatController::timeoutFormat()
{
    if (m_formatCall.isEmpty())
        return;
    const QJsonObject call = m_formatCall;
    const QString path = m_formatPath;
    const QString output = m_formatOutput + QStringLiteral("\nформатирование: сервер не ответил");
    const int elapsedMs = m_formatElapsedMs;
    const bool ok = m_formatOk;
    const UndoInfo undo = m_formatUndo;
    m_formatCall = QJsonObject();
    m_formatUndo = UndoInfo();
    // Файл записан — автопроверка правки нужна и без форматирования.
    if (!startPostEditCheck(call, output, elapsedMs, ok, undo, path))
        completeCallAsync(call, output, elapsedMs, ok, undo);
}

// Автопроверка правки: после edit_file/write_file модель видит ошибки файла
// в том же ответе инструмента. Раньше о сломанном коде она узнавала только
// следующим `diagnostics` — отдельным шагом, которого могло и не быть.
// Спрашиваем сервер тем же pull-запросом, что и инструмент `diagnostics`:
// push после чужой записи приходит не всегда, а ждать его внутри шага нечем.
bool ChatController::startPostEditCheck(const QJsonObject &call, const QString &output,
                                        int elapsedMs, bool ok, const UndoInfo &undo,
                                        const QString &absolutePath)
{
    if (!ok || absolutePath.isEmpty() || !m_diagnostics)
        return false;

    // Сервер ещё поднимается или не умеет pull: спрашивать некого — берём
    // готовый срез модели и не держим шаг таймаутом.
    bool pull = false;
    if (m_lsp && m_lsp->prepareDocument(absolutePath) &&
        m_lsp->serverState(absolutePath) != QLatin1String("starting") &&
        m_lsp->supportsPullDiagnostics(absolutePath))
        pull = true;

    m_checkCall = call;
    m_checkOutput = output;
    m_checkElapsedMs = elapsedMs;
    m_checkOk = ok;
    m_checkUndo = undo;
    m_checkPath = absolutePath;
    // -1 — до правки было неизвестно (панель файла ещё не видела): считаем, что
    // ошибок не было, и честно отдаём все сегодняшние как «новые».
    m_checkBefore = qMax(0, m_editBaseline);
    m_editBaseline = -1;
    if (!pull) {
        completePostEditCheck();
        return true;
    }
    m_checkTimer->start();
    m_lsp->requestDiagnostics(absolutePath);
    return true;
}

// Строка проверки — в тексте ответа, а не отдельной карточкой: модель читает
// тот же tool-вывод, что и раньше, только со свежими ошибками файла.
void ChatController::completePostEditCheck()
{
    m_checkTimer->stop();
    if (m_checkPath.isEmpty())
        return;
    const QJsonObject call = m_checkCall;
    QString text = m_checkOutput;
    const int elapsedMs = m_checkElapsedMs;
    const bool ok = m_checkOk;
    const UndoInfo undo = m_checkUndo;
    const QString absolute = m_checkPath;
    const int before = m_checkBefore;
    m_checkPath.clear();
    m_checkCall = QJsonObject();
    m_checkOutput.clear();
    m_checkUndo = UndoInfo();
    m_checkBefore = 0;

    const QString relative = QDir(m_projectRoot).relativeFilePath(absolute);
    // Счёт — в модели: у неё записи под рукой и сверка каноническая.
    const int after = m_diagnostics ? m_diagnostics->errorCountFor(absolute) : 0;
    const int added = after > before ? after - before : 0;
    if (after == 0) {
        text += QStringLiteral("\nпроверка: ошибок в %1 нет").arg(relative);
    } else if (added == 0) {
        text += QStringLiteral("\nпроверка: новых ошибок нет (в файле %1)").arg(after);
    } else {
        text += QStringLiteral("\nпроверка: новых ошибок %1 (в %2 — всего %3)")
                    .arg(added)
                    .arg(relative)
                    .arg(after);
    }
    qInfo("[INFO] TOOL check ok=%d errors=%d new=%d file=%s", int(ok), after, added,
          qUtf8Printable(relative));
    completeCallAsync(call, text, elapsedMs, ok, undo);
}

void ChatController::dropPostEditCheck()
{
    m_checkTimer->stop();
    m_checkPath.clear();
    m_checkCall = QJsonObject();
    m_checkOutput.clear();
    m_checkUndo = UndoInfo();
    m_checkBefore = 0;
    m_editBaseline = -1;
}

void ChatController::resetPendingCalls()
{
    // Ответ старого запроса в чужой шаг не пишется: поколение сдвинуто, а
    // сам вызов забыт. Таймеры гасим: сработав, они искали бы ответ на
    // вызов, которого уже нет.
    m_refCall = QJsonObject();
    m_skelCall = QJsonObject();
    m_skelTimer->stop();
    m_callCall = QJsonObject();
    m_renameCall = QJsonObject();
    m_renamePrepared = false;
    m_diagCall = QJsonObject();
    m_diagPending.clear();
    m_diagTimer->stop();
}

// rename_symbol — переименование символа по всему проекту средствами сервера.
// Своими силами это была бы серия edit_file, и одноимённые чужие символы
// переименовались бы заодно; сервер знает, где именно тот же символ.
// Шагов три: подготовка (можно ли и какое слово имя), правки, запись.
void ChatController::startRename(const QJsonObject &call, const QJsonObject &arguments)
{
    const QString path = arguments.value(QStringLiteral("path")).toString().trimmed();
    // Строка и колонка — с 1, как у read_file и find_references: колонка
    // здесь нужнее, чем там — по ней сервер отличает одноимённые символы.
    const int line = arguments.value(QStringLiteral("line")).toInt(0);
    const int character = qMax(1, arguments.value(QStringLiteral("character")).toInt(1));
    const QString newName = arguments.value(QStringLiteral("new_name")).toString().trimmed();

    bool inside = false;
    const QString absolute = FileTools::resolveInProject(m_projectRoot, path, &inside);
    if (!inside) {
        completeCallAsync(call, QStringLiteral("путь вне проекта: %1").arg(path), 0, false);
        return;
    }
    if (line < 1) {
        completeCallAsync(call,
                          QStringLiteral("нужна строка с 1: переименование ищет символ в позиции"),
                          0, false);
        return;
    }
    if (newName.isEmpty()) {
        completeCallAsync(call, QStringLiteral("пустое new_name: нужно новое имя символа"), 0,
                          false);
        return;
    }
    if (!m_lsp) {
        completeCallAsync(call,
                          QStringLiteral("языкового сервера нет: переименование — через "
                                         "edit_file с точными вхождениями"),
                          0, false);
        return;
    }
    const QString relative = QDir(m_projectRoot).relativeFilePath(absolute);
    if (!m_lsp->prepareDocument(absolute)) {
        completeCallAsync(call,
                          QStringLiteral("%1: языкового сервера для файла нет — переименование "
                                         "через edit_file")
                              .arg(relative),
                          0, false);
        return;
    }
    if (m_lsp->serverState(absolute) == QLatin1String("starting")) {
        completeCallAsync(call,
                          QStringLiteral("сервер ещё запускается: повтори вызов через пару секунд"),
                          0, false);
        return;
    }
    if (!m_lsp->supportsRename(absolute)) {
        completeCallAsync(call,
                          QStringLiteral("%1: сервер не умеет переименование — правь через "
                                         "edit_file")
                              .arg(relative),
                          0, false);
        return;
    }

    m_renameCall = call;
    m_renamePath = absolute;
    m_renameLine = line - 1;
    m_renameCharacter = character - 1;
    m_renameNewName = newName;
    m_renamePrepared = false;
    m_renameSeq = ++m_toolSeq;
    m_lsp->requestPrepareRename(absolute, m_renameLine, m_renameCharacter);
}

void ChatController::finishPrepareRename(const QString &path, int line, int character,
                                         const QVariantMap &info)
{
    if (m_renameCall.isEmpty() || !m_busy || m_renamePrepared || m_renameSeq != m_toolSeq)
        return;
    // Чужой ответ (этим сигналом может пользоваться и редактор) вызов не завершает.
    if (path != m_renamePath || line != m_renameLine || character != m_renameCharacter)
        return;

    if (!info.value(QStringLiteral("available")).toBool()) {
        const QJsonObject call = m_renameCall;
        m_renameCall = QJsonObject();
        QString message = info.value(QStringLiteral("message")).toString();
        if (message.isEmpty())
            message = QStringLiteral("в этой позиции переименовать нельзя");
        const QString relative = QDir(m_projectRoot).relativeFilePath(path);
        completeCallAsync(call, QStringLiteral("%1: %2").arg(relative, message),
                          int(m_toolClock.elapsed()), false);
        return;
    }

    // Позиция годная — просим сами правки. m_renamePrepared отличает ответ
    // rename от ответа подготовки: сигналом приходят оба и подряд.
    m_renamePrepared = true;
    m_lsp->requestRename(m_renamePath, m_renameLine, m_renameCharacter, m_renameNewName);
}

void ChatController::finishRename(const QString &path, int line, int character,
                                  const QVariantMap &edit)
{
    if (m_renameCall.isEmpty() || !m_busy || !m_renamePrepared || m_renameSeq != m_toolSeq)
        return;
    if (path != m_renamePath || line != m_renameLine || character != m_renameCharacter)
        return;

    const QJsonObject call = m_renameCall;
    m_renameCall = QJsonObject();
    m_renamePrepared = false;

    if (!edit.value(QStringLiteral("available")).toBool()) {
        QString message = edit.value(QStringLiteral("message")).toString();
        if (message.isEmpty())
            message = QStringLiteral("сервер не вернул правок");
        const QString relative = QDir(m_projectRoot).relativeFilePath(path);
        completeCallAsync(call, QStringLiteral("%1: %2").arg(relative, message),
                          int(m_toolClock.elapsed()), false);
        return;
    }

    // Правки по десяткам файлов: чтение, проверка диапазонов и запись — в пуле
    // агента, как у edit_file. Пути приходят абсолютные — их проверит
    // applyServerEdits (границы проекта и размеры файлов).
    const QVariantList files = edit.value(QStringLiteral("files")).toList();
    const QString newName = m_renameNewName;
    FileTools::Context context{m_projectRoot, m_settings.access};
    context.readStamps = m_readStamps;

    auto *watcher = new QFutureWatcher<FileTools::Result>(this);
    connect(watcher, &QFutureWatcher<FileTools::Result>::finished, this,
            [this, watcher, call, newName] {
                const FileTools::Result result = watcher->result();
                watcher->deleteLater();
                // Запись могла состояться и у отменённого вызова: журнал чтения
                // обновляем до проверки состояния.
                mergeReadStamps(result.stamps, !result.stamps.isEmpty());
                notifyLspFilesChanged(result.writtenPaths);
                const int elapsedMs = int(m_toolClock.elapsed());
                qInfo("[INFO] TOOL rename_symbol ok=%d %dms name=%s", int(result.ok), elapsedMs,
                      qUtf8Printable(newName));
                if (!m_busy) {
                    ToolFeed stopped;
                    stopped.text = QStringLiteral("```\n[остановлено]\n```");
                    stopped.blocks = Markdown::blocks(stopped.text);
                    appendToolCard(QStringLiteral("rename_symbol"), stopped, elapsedMs, false);
                    return;
                }
                completeCallAsync(call, result.output, elapsedMs, result.ok);
            });
    watcher->setFuture(QtConcurrent::run(m_agentPool, [context, files, newName]() {
        FileTools::Result result = FileTools::applyServerEdits(context, files);
        if (result.ok)
            result.output = QStringLiteral("переименовано в %1: %2").arg(newName, result.output);
        return result;
    }));
}

// code_action — быстрые правки, которые сервер предлагает к диагностике:
// добавить #include, импорт, Q_OBJECT. Своими силами это угадывание: сервер
// знает и вид ошибки, и что именно он умеет исправить.
//
// Два ответа подряд, как у rename: сначала список действий, затем правки
// выбранного. Модель номеров не знает, поэтому вызов без index возвращает
// список с номерами, а второй вызов (с index) применяет выбранное.
void ChatController::startCodeAction(const QJsonObject &call, const QJsonObject &arguments)
{
    const QString path = arguments.value(QStringLiteral("path")).toString().trimmed();
    // Строка и колонка — с 1, как у read_file и find_references.
    const int line = arguments.value(QStringLiteral("line")).toInt(0);
    const int character = qMax(1, arguments.value(QStringLiteral("character")).toInt(1));
    const int index = arguments.value(QStringLiteral("index")).toInt(0);

    bool inside = false;
    const QString absolute = FileTools::resolveInProject(m_projectRoot, path, &inside);
    if (!inside) {
        completeCallAsync(call, QStringLiteral("путь вне проекта: %1").arg(path), 0, false);
        return;
    }
    if (line <= 0) {
        completeCallAsync(call, QStringLiteral("нужна строка с 1: у диагностики есть позиция"), 0,
                          false);
        return;
    }
    const QString relative = QDir(m_projectRoot).relativeFilePath(absolute);
    if (!m_lsp || !m_lsp->prepareDocument(absolute)) {
        completeCallAsync(
            call,
            QStringLiteral("%1: языкового сервера для файла нет — править вручную").arg(relative),
            0, false);
        return;
    }
    if (m_lsp->serverState(absolute) == QLatin1String("starting")) {
        completeCallAsync(call,
                          QStringLiteral("сервер ещё запускается: повтори вызов через пару секунд"),
                          0, false);
        return;
    }
    if (!m_lsp->supportsCodeActions(absolute)) {
        completeCallAsync(call, QStringLiteral("%1: сервер не умеет быстрые правки").arg(relative),
                          0, false);
        return;
    }

    // Диагностика этой строки: по ней сервер выбирает действия (без неё многие
    // отвечают пустым списком). Модель хранит строки панели, а сервер ждёт
    // LSP-диагностику — перевод в его форму живёт в модели, чтобы им
    // пользовалась и панель «Проблемы».
    const QVariantList diagnostics =
        m_diagnostics ? m_diagnostics->codeActionContext(absolute, line - 1) : QVariantList();

    m_actionCall = call;
    m_actionPath = absolute;
    m_actionLine = line - 1;
    m_actionCharacter = character - 1;
    m_actionIndex = index;
    m_actionApplied = false;
    m_actionSeq = ++m_toolSeq;
    m_actionTimer->start();
    m_lsp->requestCodeActions(absolute, m_actionLine, m_actionCharacter, diagnostics);
}

void ChatController::finishCodeActions(const QString &path, int line, int character,
                                       const QVariantList &actions)
{
    if (m_actionCall.isEmpty() || !m_busy || m_actionApplied || m_actionSeq != m_toolSeq)
        return;
    // Чужой ответ (этим сигналом может пользоваться и редактор) вызов не завершает.
    if (path != m_actionPath || line != m_actionLine || character != m_actionCharacter)
        return;

    const QString relative = QDir(m_projectRoot).relativeFilePath(path);
    if (m_actionIndex <= 0) {
        m_actionTimer->stop();
        const QJsonObject call = m_actionCall;
        m_actionCall = QJsonObject();
        const int elapsedMs = int(m_toolClock.elapsed());
        if (actions.isEmpty()) {
            completeCallAsync(call,
                              QStringLiteral("%1:%2 — сервер не предложил быстрых правок")
                                  .arg(relative)
                                  .arg(m_actionLine + 1),
                              elapsedMs, false);
            return;
        }
        QStringList lines;
        for (const QVariant &entry : actions) {
            const QVariantMap map = entry.toMap();
            QString text = QStringLiteral("%1. %2")
                               .arg(map.value(QStringLiteral("index")).toInt())
                               .arg(map.value(QStringLiteral("title")).toString());
            const QString kind = map.value(QStringLiteral("kind")).toString();
            if (!kind.isEmpty())
                text += QStringLiteral(" [%1]").arg(kind);
            const QString disabled = map.value(QStringLiteral("disabled")).toString();
            if (!disabled.isEmpty())
                text += QStringLiteral(" — недоступно: %1").arg(disabled);
            lines.append(text);
        }
        completeCallAsync(call,
                          QStringLiteral("%1:%2 — быстрые правки:\n%3\n"
                                         "повтори вызов с index, чтобы применить выбранное")
                              .arg(relative)
                              .arg(m_actionLine + 1)
                              .arg(lines.join(QLatin1Char('\n'))),
                          elapsedMs, true);
        return;
    }

    // Номер выбран — просим сами правки. m_actionApplied отличает ответ
    // применения от списка: сигналы разные, а проверка позиции у них общая.
    m_actionApplied = true;
    m_actionTimer->start();
    m_lsp->requestApplyCodeAction(m_actionPath, m_actionLine, m_actionCharacter, m_actionIndex);
}

void ChatController::finishCodeActionEdit(const QString &path, int line, int character,
                                          const QVariantMap &edit)
{
    if (m_actionCall.isEmpty() || !m_busy || !m_actionApplied || m_actionSeq != m_toolSeq)
        return;
    if (path != m_actionPath || line != m_actionLine || character != m_actionCharacter)
        return;

    m_actionTimer->stop();
    const QJsonObject call = m_actionCall;
    m_actionCall = QJsonObject();
    m_actionApplied = false;

    const QString relative = QDir(m_projectRoot).relativeFilePath(path);
    if (!edit.value(QStringLiteral("available")).toBool()) {
        QString message = edit.value(QStringLiteral("message")).toString();
        if (message.isEmpty())
            message = QStringLiteral("сервер не вернул правок");
        completeCallAsync(call, QStringLiteral("%1: %2").arg(relative, message),
                          int(m_toolClock.elapsed()), false);
        return;
    }

    const QVariantList files = edit.value(QStringLiteral("files")).toList();
    // Сервер выполнил команду сам (executeCommand вернул null): править файлы
    // нечего, но действие состоялось.
    if (files.isEmpty()) {
        QString message = edit.value(QStringLiteral("message")).toString();
        if (message.isEmpty())
            message = QStringLiteral("сервер выполнил действие сам");
        completeCallAsync(call, QStringLiteral("%1: %2").arg(relative, message),
                          int(m_toolClock.elapsed()), true);
        return;
    }

    // Правки пишутся тем же путём, что переименование: проверка диапазонов,
    // QSaveFile, отпечатки в журнал чтения — в пуле агента.
    FileTools::Context context{m_projectRoot, m_settings.access};
    context.readStamps = m_readStamps;

    auto *watcher = new QFutureWatcher<FileTools::Result>(this);
    connect(watcher, &QFutureWatcher<FileTools::Result>::finished, this, [this, watcher, call] {
        const FileTools::Result result = watcher->result();
        watcher->deleteLater();
        // Запись могла состояться и у отменённого вызова: журнал чтения
        // обновляем до проверки состояния.
        mergeReadStamps(result.stamps, !result.stamps.isEmpty());
        notifyLspFilesChanged(result.writtenPaths);
        const int elapsedMs = int(m_toolClock.elapsed());
        qInfo("[INFO] TOOL code_action ok=%d %dms", int(result.ok), elapsedMs);
        if (!m_busy)
            return;
        completeCallAsync(call, result.output, elapsedMs, result.ok);
    });
    watcher->setFuture(QtConcurrent::run(
        m_agentPool, [context, files]() { return FileTools::applyServerEdits(context, files); }));
}

// Сервер не ответил за kCodeActionTimeoutMs: вызов завершается без правки —
// иначе шаг агента висел бы на промолчавшем сервере.
void ChatController::timeoutCodeAction()
{
    if (m_actionCall.isEmpty())
        return;
    const QJsonObject call = m_actionCall;
    m_actionCall = QJsonObject();
    m_actionApplied = false;
    completeCallAsync(
        call,
        QStringLiteral("быстрые правки: сервер не ответил за %1 мс").arg(kCodeActionTimeoutMs),
        int(m_toolClock.elapsed()), false);
}
