#include "app/ApplicationController.h"
#include "ai/FileTools.h"
#include "ai/ProjectIndex.h"
#include "ai/Skeleton.h"
#include "app/OutputLinks.h"
#include "document/CodeDocument.h"
#include "editor/CppHighlighter.h"
#include "editor/DocumentEdits.h"
#include "editor/EditorSettings.h"
#include "editor/FormatRange.h"
#include "lsp/LspManager.h"
#include "lsp/LspSettings.h"
#include "lsp/ReferencesModel.h"
#include "project/FileTreeModel.h"
#include "project/ProjectPath.h"
#include "python/PythonSettings.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextDocument>
#include <QThreadPool>
#include <QTimer>

#include <QtConcurrent/QtConcurrentMap>

// Сколько ждём ответ textDocument/formatting. У агента свой, короткий сторож
// (ChatController::kFormatTimeoutMs): там правка уже на диске и выравнивание —
// украшение, а здесь форматирование и есть само действие, и clang-format на
// большом файле думает дольше.
constexpr int kFormatTimeoutMs = 5000;

// Сколько ждём форматирование при сохранении (editor.ini, formatOnSave).
// Меньше, чем у команды форматирования: Ctrl+S значит «запиши», и человек ждёт
// файл на диске, а не выравнивание, — молчащий сервер не должен задерживать
// запись дольше пары секунд.
constexpr int kSaveFormatTimeoutMs = 2000;

// Как часто пишется снимок сессии. Двадцать секунд — плата за падение окна
// в размере набранного за этот отрезок; чаще — лишние записи на диск на
// каждую правку в буфере.
constexpr int kSessionSnapshotMs = 20000;

namespace {
// Слово под позицией — по границам идентификатора. По нему панель подписывает,
// про что спрашивали; сам запрос идёт по позиции, слово ему не нужно.
QString wordAtPosition(const QString &text, int position)
{
    const int size = int(text.size());
    int start = qBound(0, position, size);
    while (start > 0) {
        const QChar c = text.at(start - 1);
        if (!c.isLetterOrNumber() && c != QLatin1Char('_'))
            break;
        --start;
    }
    int end = qBound(0, position, size);
    while (end < size) {
        const QChar c = text.at(end);
        if (!c.isLetterOrNumber() && c != QLatin1Char('_'))
            break;
        ++end;
    }
    return text.mid(start, end - start);
}
} // namespace

ApplicationController::ApplicationController(QObject *parent)
    : QObject(parent), m_fileTree(new FileTreeModel(this)), m_python(new PythonRunner(this)),
      m_node(new NodeRunner(this)), m_projectSearch(new ProjectSearchModel(this)),
      m_paletteSearch(new ProjectSearchModel(this)), m_filePalette(new FilePaletteModel(this)),
      m_recent(new RecentFilesModel(this)), m_diskDiff(new DiskDiffModel(this)),
      m_lsp(new LspManager(this)), m_diagnostics(new DiagnosticsModel(this)),
      m_diagnosticGroups(new DiagnosticsGroupsModel(m_diagnostics, this)),
      m_fileSymbols(new FileSymbolsModel(this)), m_references(new ReferencesModel(this)),
      m_peek(new DefinitionPeekModel(this)), m_documents(new DocumentModel(this)),
      m_fileWatcher(new QFileSystemWatcher(this))
{
    // Пока ничего не запускали, панель «Вывод» показывает Python: она же и
    // раньше была его панелью, и подсказка в ней — про pytest и ruff.
    m_activeRunner = m_python;
    // Проверка интерпретаторов — свой пул на два потока: каждый кандидат — это
    // три-четыре процесса python, и в UI-потоке они держали бы весь лист
    // настроек, а в глобальном пуле QtConcurrent ждали бы чужих задач.
    m_pythonCheckPool = new QThreadPool(this);
    m_pythonCheckPool->setMaxThreadCount(2);
    m_pythonCheckPool->setObjectName(QStringLiteral("python-check"));
    // Файлы открытых вкладок: изменение снаружи (git checkout, генератор,
    // другой редактор) должно доехать до буфера, а не ждать переоткрытия.
    connect(m_fileWatcher, &QFileSystemWatcher::fileChanged, this,
            &ApplicationController::onWatchedFileChanged);
    connect(m_fileTree, &FileTreeModel::fileActivated, this,
            [this](const QString &path) { openPath(path); });
    // Операции дерева меняют дерево и содержимое: вкладки и индекс проекта
    // должны узнать об этом сразу, а не после TTL.
    connect(m_fileTree, &FileTreeModel::itemCreated, this,
            &ApplicationController::onTreeItemCreated);
    connect(m_fileTree, &FileTreeModel::itemRenamed, this,
            &ApplicationController::onTreeItemRenamed);
    connect(m_fileTree, &FileTreeModel::itemRemoved, this,
            &ApplicationController::onTreeItemRemoved);
    connect(m_fileTree, &FileTreeModel::rootPathChanged, this, [this]() {
        // Панель поиска смотрит в тот же корень, что и дерево: путь живёт в
        // контроллере, а модель результатов получает его здесь — тогда смена
        // проекта не оставляет в панели совпадения прежнего.
        if (m_projectSearch)
            m_projectSearch->setRootPath(m_projectPath);
        // У палитры своя модель того же индекса: запрос одного не должен
        // подменять результат другого.
        if (m_paletteSearch)
            m_paletteSearch->setRootPath(m_projectPath);
        emit projectPathChanged();
    });
    connect(m_documents, &DocumentModel::countChanged, this, &ApplicationController::tabsChanged);

    // Палитра файлов: строки файлов и поиска — ей, карта файла — сюда. `:` и `@`
    // смотрят на активную вкладку, поэтому её путь едет в палитру сам: в QML
    // за этим никто не следит и следить не должен.
    m_paletteSearch->setLimit(60);
    m_filePalette->setTree(m_fileTree);
    m_filePalette->setSearch(m_paletteSearch);
    connect(m_filePalette, &FilePaletteModel::symbolsNeeded, this,
            &ApplicationController::requestPaletteSymbols);
    connect(this, &ApplicationController::activeDocumentChanged, this, [this]() {
        m_filePalette->setActivePath(m_activeDocument ? m_activeDocument->filePath() : QString());
        // Карта файла — тоже на смену вкладки: крошки и закреплённая строка
        // живут над текстом, и ждать, пока их попросят, им нечем.
        refreshFileSymbols();
    });
    // Ответ сервера на карту файла — тому, кто её спрашивал, и островку:
    // карта одна на палитру (@символ), островок, крошки и закреплённую строку.
    // Тем же сигналом пользуется агент (file_skeleton), поэтому чужой путь
    // отсеивается.
    connect(m_lsp, &LspManager::documentSymbols, this,
            [this](const QString &path, const QVariantList &items) {
                if (path != m_symbolsPath)
                    return;
                if (m_filePalette->activePath() == path)
                    m_filePalette->applySymbols(items, true);
                m_fileSymbols->applySymbols(path, items, true);
            });

    // Python-инструменты: итог прогона — одной строкой в статусбар, а файл,
    // переписанный ruff format, надо перечитать в открытой вкладке: иначе она
    // покажет старое и следующим Ctrl+S вернула бы его обратно.
    connect(m_python, &PythonRunner::finished, this, [this](int) {
        if (!m_python->summary().isEmpty())
            postStatus(QStringLiteral("Python: %1").arg(m_python->summary()));
    });
    // Node: итог прогона — такой же строкой в статусбар (упавший скрипт иначе
    // заметен только пока открыта панель).
    connect(m_node, &NodeRunner::finished, this, [this](int) {
        if (!m_node->summary().isEmpty())
            postStatus(QStringLiteral("Node: %1").arg(m_node->summary()));
    });
    connect(m_python, &PythonRunner::filePossiblyChanged, this, [this](const QString &path) {
        CodeDocument *document = documentByPath(path);
        if (!document)
            return;
        QString error;
        if (document->reloadIfChanged(&error))
            postStatus(
                QStringLiteral("%1 перечитан после ruff format").arg(QFileInfo(path).fileName()));
        else if (!error.isEmpty())
            postStatus(error);
    });

    // Диагностика сервера — в модель панели «Проблемы». Пустой список по файлу
    // означает «файл чист»: сервер сам присылает его после исправления.
    connect(m_lsp, &LspManager::diagnostics, this,
            [this](const QString &path, const QVariantList &items) {
                m_diagnostics->setFileDiagnostics(path, items);
                // Панель и редактор — одно и то же событие: без этого волны
                // в документе отставали бы на один приход сервера.
                applyDiagnostics(documentByPath(path), items);
            });
    // Семантические токены — поверх подсветки документа. Документа может уже
    // не быть: ответ пришёл после закрытия вкладки — молча забываем.
    connect(m_lsp, &LspManager::semanticTokens, this,
            [this](const QString &path, const QVariantList &items) {
                CodeDocument *doc = documentByPath(path);
                if (!doc || !doc->highlighter())
                    return;
                QVector<CppHighlighter::SemanticToken> tokens;
                tokens.reserve(items.size());
                for (const QVariant &value : items) {
                    const QVariantMap item = value.toMap();
                    CppHighlighter::SemanticToken token;
                    token.line = item.value(QStringLiteral("line")).toInt();
                    token.character = item.value(QStringLiteral("character")).toInt();
                    token.length = item.value(QStringLiteral("length")).toInt();
                    token.type = item.value(QStringLiteral("type")).toString();
                    tokens.append(token);
                }
                doc->highlighter()->setSemanticTokens(tokens);
            });
    // Островок просмотра определения (Alt+F12) читает файл цели из открытой
    // вкладки, а не с диска: в буфере может быть несохранённое, и превью
    // показывало бы не тот текст, что перед глазами.
    m_peek->setReader([this](const QString &path) {
        if (CodeDocument *document = documentByPath(path))
            return document->contents();
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            return QString();
        return QString::fromUtf8(file.readAll());
    });
    // Наведение и переход к определению — только по активной вкладке: ответ по
    // другому файлу всплывал бы над чужим текстом.
    connect(m_lsp, &LspManager::hover, this,
            [this](const QString &path, int line, int character, const QString &text) {
                if (m_activeDocument && m_activeDocument->filePath() == path)
                    emit hoverInfo(text, line, character);
            });
    // Ответ на Shift+F12: фильтр тот же, что у наведения, — панель принадлежит
    // активной вкладке, а ответ по другому файлу всплыл бы над чужим кодом.
    connect(m_lsp, &LspManager::references, this,
            [this](const QString &path, int line, int character, const QVariantList &locations) {
                if (!m_activeDocument || m_activeDocument->filePath() != path)
                    return;
                // Спросили про одно место, ответ пришёл про другое — это чужой
                // ответ (Shift+F12 нажали ещё раз), и панель он бы обманул.
                if (path != m_referencesPath || line != m_referencesLine ||
                    character != m_referencesCharacter) {
                    return;
                }
                m_references->setResults(m_projectPath, m_references->symbol(), locations);
            });
    connect(m_lsp, &LspManager::definition, this,
            [this](const QString &path, int line, int character, const QVariantList &locations) {
                if (!m_activeDocument || m_activeDocument->filePath() != path)
                    return;
                // Alt+F12: ответ на просмотр уходит в островок, а не переходом.
                // Место сверяется целиком: без этого запоздавший ответ на
                // прежний Alt+F12 подменил бы уже открытую панель.
                if (path == m_peekPath && line == m_peekLine && character == m_peekCharacter) {
                    m_peekPath.clear();
                    m_peekLine = -1;
                    m_peekCharacter = -1;
                    m_peek->setResults(m_projectPath, m_peek->symbol(), locations);
                    return;
                }
                gotoLocation(locations);
            });
    // Ctrl+F12 и Ctrl+Alt+F12: тот же переход, но к другому месту символа.
    // Активная вкладка сверяется так же — иначе переход увёл бы из файла, о
    // котором спрашивали другим нажатием.
    connect(m_lsp, &LspManager::implementation, this,
            [this](const QString &path, int, int, const QVariantList &locations) {
                if (!m_activeDocument || m_activeDocument->filePath() != path)
                    return;
                if (locations.isEmpty()) {
                    postStatus(
                        QStringLiteral("%1: реализаций не найдено").arg(relativeToProject(path)));
                    return;
                }
                gotoLocation(locations);
            });
    connect(m_lsp, &LspManager::typeDefinition, this,
            [this](const QString &path, int, int, const QVariantList &locations) {
                if (!m_activeDocument || m_activeDocument->filePath() != path)
                    return;
                if (locations.isEmpty()) {
                    postStatus(QStringLiteral("%1: тип не объявлен — переходить некуда")
                                   .arg(relativeToProject(path)));
                    return;
                }
                gotoLocation(locations);
            });
    // Автодополнение — тоже только по активной вкладке: попап принадлежит тому
    // редактору, где его открыли. Позиция возвращается как смещение в документе:
    // QML от неё отсчитывает набранный префикс.
    connect(m_lsp, &LspManager::completion, this,
            [this](const QString &path, int line, int character, const QVariantList &items) {
                if (!m_activeDocument || m_activeDocument->filePath() != path)
                    return;
                emit completionReady(offsetAtLsp(line, character), items);
            });
    // Подсказка параметров — тоже только по активной вкладке: попап принадлежит
    // тому редактору, в котором набирают вызов. Позиция возвращается смещением:
    // QML сам решает, жив ли ещé попап.
    connect(m_lsp, &LspManager::signatureHelp, this,
            [this](const QString &path, int line, int character, const QVariantMap &help) {
                if (!m_activeDocument || m_activeDocument->filePath() != path)
                    return;
                emit signatureHelpReady(offsetAtLsp(line, character), help);
            });
    // Подсказки в коде: путь в сигнале не нужен — попап один на активную вкладку,
    // а ответ по другому файлу в этот момент уже устарел.
    connect(m_lsp, &LspManager::inlayHints, this,
            [this](const QString &path, const QVariantList &hints) {
                if (!m_activeDocument || m_activeDocument->filePath() != path)
                    return;
                emit inlayHintsReady(hints);
            });
    // Статус сервера — в строку состояния: без этого «почему нет диагностики»
    // не отличить от «всё чисто».
    connect(m_lsp, &LspManager::statusChanged, this,
            [this](const QString &text) { postStatus(text); });
    // Быстрые правки из панели «Проблемы»: тем же сигналом пользуется агент,
    // поэтому ответ фильтруется по месту в finish*.
    connect(m_lsp, &LspManager::codeActions, this, &ApplicationController::finishCodeActions);
    connect(m_lsp, &LspManager::codeActionEdit, this, &ApplicationController::finishCodeActionEdit);
    // Форматирование файла и выделения: ответ приходит сигналом (у них разные
    // сигналы — и это же отличие отсеивает чужой ответ), а молчание сервера
    // обрывается сторожем — иначе команда осталась бы «в работе» навсегда.
    connect(m_lsp, &LspManager::formatting, this,
            [this](const QString &path, const QVariantList &edits) {
                // Сначала сохранение: если файл ждёт выравнивания перед
                // записью, ответ принадлежит ему, а не команде «Форматировать».
                if (!m_saveFormatPath.isEmpty() && path == m_saveFormatPath) {
                    finishSaveFormatting(path, edits, false);
                    return;
                }
                finishFormatting(path, edits, false);
            });
    connect(m_lsp, &LspManager::rangeFormatting, this,
            [this](const QString &path, const QVariantList &edits) {
                finishFormatting(path, edits, true);
            });
    m_formatTimer = new QTimer(this);
    m_formatTimer->setSingleShot(true);
    m_formatTimer->setInterval(kFormatTimeoutMs);
    connect(m_formatTimer, &QTimer::timeout, this, [this]() {
        if (m_formatPath.isEmpty())
            return;
        const QString relative = relativeToProject(m_formatPath);
        m_formatPath.clear();
        m_formatRange = false;
        postStatus(QStringLiteral("%1: сервер не ответил на форматирование").arg(relative));
    });
    // Сторож сохранения: сервер объявил форматирование и промолчал — файл всё
    // равно пишется, только без выравнивания.
    m_saveFormatTimer = new QTimer(this);
    m_saveFormatTimer->setSingleShot(true);
    m_saveFormatTimer->setInterval(kSaveFormatTimeoutMs);
    connect(m_saveFormatTimer, &QTimer::timeout, this, [this]() {
        const QString path = m_saveFormatPath;
        if (path.isEmpty())
            return;
        finishSaveFormatting(path, QVariantList(), true);
    });

    // Снимок сессии: падение окна не должно уносить несохранённые вкладки.
    // Отдельный таймер, а не правка: снимок нужен и когда ничего не правят
    // (вкладки открывают и закрывают), а содержимое сравнивается с прошлым
    // записанным, чтобы не писать на диск одно и то же.
    m_sessionTimer = new QTimer(this);
    m_sessionTimer->setInterval(kSessionSnapshotMs);
    connect(m_sessionTimer, &QTimer::timeout, this, [this]() { saveSession(); });
    m_sessionTimer->start();

    loadStartingProject();
}

CodeDocument *ApplicationController::documentByPath(const QString &path) const
{
    for (CodeDocument *doc : m_ownedDocuments) {
        if (doc && doc->filePath() == path)
            return doc;
    }
    return nullptr;
}

void ApplicationController::attachLsp(CodeDocument *document)
{
    if (!document || document->filePath().isEmpty())
        return;
    const QString path = document->filePath();
    m_lsp->openDocument(path, document->contents());
    // Файл открывают после того, как сервер уже прислал по нему диагностику
    // (переключение вкладок): рисуем волны сразу, а не ждём следующей паузы.
    applyDiagnostics(document, m_diagnostics->diagnosticsFor(path));
    // Правки уходят с паузой внутри менеджера: сервер разбирает целый документ,
    // и didChange на каждый символ был бы лишней работой. Диапазон берётся из
    // документа: если сервер просит инкрементальную синхронизацию, в didChange
    // уйдёт только изменённый кусок, а не весь текст.
    // Путь берём у документа, а не из захваченной переменной: «Сохранить как…»
    // переименовывает файл, и правки должны уходить уже под новым путём.
    connect(document, &CodeDocument::contentsEdited, this,
            [this, document](int position, int removed, const QString &inserted) {
                m_lsp->updateDocument(document->filePath(), position, removed, inserted);
            });
    connect(document, &CodeDocument::saved, this,
            [this, document]() { m_lsp->saveDocument(document->filePath()); });
}

void ApplicationController::applyDiagnostics(CodeDocument *document, const QVariantList &items)
{
    if (!document)
        return;
    CppHighlighter *highlighter = document->highlighter();
    if (!highlighter)
        return;

    QVector<CppHighlighter::DiagnosticSpan> spans;
    spans.reserve(items.size());
    for (const QVariant &value : items) {
        const QVariantMap item = value.toMap();
        CppHighlighter::DiagnosticSpan span;
        span.line = item.value(QStringLiteral("line")).toInt();
        span.character = item.value(QStringLiteral("character")).toInt();
        span.endLine = item.value(QStringLiteral("endLine"), span.line).toInt();
        span.endCharacter = item.value(QStringLiteral("endCharacter"), span.character).toInt();
        span.severity = item.value(QStringLiteral("severity"), 3).toInt();
        spans.append(span);
    }
    // setDiagnostics с пустым списком сам снимет прежние волны.
    highlighter->setDiagnostics(spans);
}

int ApplicationController::offsetAtLsp(int line, int character) const
{
    if (!m_activeDocument)
        return -1;
    QTextDocument *document = m_activeDocument->textDocument();
    if (!document)
        return -1;
    const QTextBlock block = document->findBlockByNumber(line);
    if (!block.isValid())
        return -1;
    return qBound(0, block.position() + character, document->characterCount() - 1);
}

QVariantMap ApplicationController::lspPosition(int position) const
{
    if (!m_activeDocument)
        return {};
    QTextDocument *document = m_activeDocument->textDocument();
    if (!document)
        return {};
    // characterCount включает служебный параграф в конце: за его край не пускаем.
    const int clamped = qBound(0, position, qMax(0, document->characterCount() - 1));
    const QTextBlock block = document->findBlock(clamped);
    if (!block.isValid())
        return {};
    return {
        {QStringLiteral("path"), m_activeDocument->filePath()},
        {QStringLiteral("line"), block.blockNumber()},
        {QStringLiteral("character"), clamped - block.position()},
    };
}

void ApplicationController::requestHover(int position)
{
    const QVariantMap at = lspPosition(position);
    if (at.isEmpty())
        return;
    m_lsp->requestHover(at.value(QStringLiteral("path")).toString(),
                        at.value(QStringLiteral("line")).toInt(),
                        at.value(QStringLiteral("character")).toInt());
}

void ApplicationController::requestDefinition(int position)
{
    const QVariantMap at = lspPosition(position);
    if (at.isEmpty())
        return;
    // Обычный F12 отменяет ждущий ответ для просмотра: он пришёл бы тем же
    // сигналом, и островок Alt+F12 подменил бы переход, которого ждут.
    m_peekPath.clear();
    m_peekLine = -1;
    m_peekCharacter = -1;
    m_lsp->requestDefinition(at.value(QStringLiteral("path")).toString(),
                             at.value(QStringLiteral("line")).toInt(),
                             at.value(QStringLiteral("character")).toInt());
}

// Цель из ответа сервера: у definition, implementation и typeDefinition ответ
// один и тот же ({path, line, ...}), и переход один — к первому месту.
void ApplicationController::gotoLocation(const QVariantList &locations)
{
    if (locations.isEmpty())
        return;
    // Целей может быть несколько (перегрузки, объявление и реализация): идём к
    // первой — это та, что в самом ответе.
    const QVariantMap target = locations.first().toMap();
    const QString path = target.value(QStringLiteral("path")).toString();
    if (path.isEmpty())
        return;
    emit definitionTarget(path, target.value(QStringLiteral("line")).toInt());
}

void ApplicationController::requestImplementation(int position)
{
    requestNavigation(position, Navigation::Implementation);
}

void ApplicationController::requestTypeDefinition(int position)
{
    requestNavigation(position, Navigation::Type);
}

void ApplicationController::requestNavigation(int position, Navigation kind)
{
    const QVariantMap at = lspPosition(position);
    if (at.isEmpty())
        return;
    const QString path = at.value(QStringLiteral("path")).toString();
    const int line = at.value(QStringLiteral("line")).toInt();
    const int character = at.value(QStringLiteral("character")).toInt();
    // Переход отменяет ждущий ответ для просмотра: он пришёл бы тем же
    // сигналом definition, и островок Alt+F12 подменил бы переход.
    m_peekPath.clear();
    m_peekLine = -1;
    m_peekCharacter = -1;

    const bool implementation = kind == Navigation::Implementation;
    const QString what = implementation ? QStringLiteral("реализации") : QStringLiteral("типа");
    // Сервер поднимаем заранее: у неумеющего спрашивать нечего, а молчание
    // человек прочитал бы как поломку.
    if (!m_lsp->prepareDocument(path)) {
        postStatus(QStringLiteral("%1: языкового сервера нет — не найти %2")
                       .arg(relativeToProject(path), what));
        return;
    }
    if (m_lsp->serverState(path) == QLatin1String("starting")) {
        postStatus(QStringLiteral("%1: сервер ещё запускается — повторите через пару секунд")
                       .arg(relativeToProject(path)));
        return;
    }
    const bool supported =
        implementation ? m_lsp->supportsImplementation(path) : m_lsp->supportsTypeDefinition(path);
    if (!supported) {
        postStatus(QStringLiteral("%1: сервер не ищет %2").arg(relativeToProject(path), what));
        return;
    }
    if (implementation)
        m_lsp->requestImplementation(path, line, character);
    else
        m_lsp->requestTypeDefinition(path, line, character);
}

void ApplicationController::requestPeekDefinition(int position)
{
    if (!m_activeDocument) {
        m_peek->setNote(QString(), QStringLiteral("нет активного файла"));
        return;
    }
    const QVariantMap at = lspPosition(position);
    if (at.isEmpty()) {
        m_peek->setNote(QString(), QStringLiteral("нет активного файла"));
        return;
    }
    const QString path = at.value(QStringLiteral("path")).toString();
    const QString symbol = wordAtPosition(m_activeDocument->contents(), position);

    m_peekPath.clear();
    m_peekLine = -1;
    m_peekCharacter = -1;
    // Цели прошлого ответа к новому месту не относятся; слово — подпись
    // островка, оно нужно и тогда, когда сервер ответить не сможет.
    m_peek->clear(symbol);

    if (!m_lsp->prepareDocument(path)) {
        m_peek->setNote(
            symbol,
            QStringLiteral("%1: языкового сервера для файла нет").arg(relativeToProject(path)));
        return;
    }
    if (m_lsp->serverState(path) == QLatin1String("starting")) {
        m_peek->setNote(symbol, QStringLiteral("%1: сервер ещё запускается — "
                                               "повторите через пару секунд")
                                    .arg(relativeToProject(path)));
        return;
    }

    m_peekPath = path;
    m_peekLine = at.value(QStringLiteral("line")).toInt();
    m_peekCharacter = at.value(QStringLiteral("character")).toInt();
    // Пока ответа нет, табличка пустая: островок сам пишет «спрашиваю сервер»
    // и не выдаёт молчание за «объявления нет».
    m_lsp->requestDefinition(path, m_peekLine, m_peekCharacter);
}

void ApplicationController::clearPeek()
{
    m_peekPath.clear();
    m_peekLine = -1;
    m_peekCharacter = -1;
    m_peek->clear();
}

void ApplicationController::requestReferencesAt(int position)
{
    if (!m_activeDocument) {
        m_references->setNote(QString(), QStringLiteral("нет активного файла"));
        return;
    }
    const QVariantMap at = lspPosition(position);
    if (at.isEmpty()) {
        m_references->setNote(QString(), QStringLiteral("нет активного файла"));
        return;
    }
    const QString path = at.value(QStringLiteral("path")).toString();
    const QString symbol = wordAtPosition(m_activeDocument->contents(), position);

    m_referencesPath.clear();
    m_referencesLine = -1;
    m_referencesCharacter = -1;
    // Строки прошлого ответа к новому вопросу не относятся; имя символа —
    // подпись панели, оно нужно и тогда, когда сервер ответить не сможет.
    m_references->clear(symbol);

    if (!m_lsp->prepareDocument(path)) {
        m_references->setNote(
            symbol,
            QStringLiteral("%1: языкового сервера для файла нет").arg(relativeToProject(path)));
        return;
    }
    if (m_lsp->serverState(path) == QLatin1String("starting")) {
        m_references->setNote(symbol, QStringLiteral("%1: сервер ещё запускается — "
                                                     "повторите через пару секунд")
                                          .arg(relativeToProject(path)));
        return;
    }
    if (!m_lsp->supportsReferences(path)) {
        m_references->setNote(
            symbol,
            QStringLiteral("%1: сервер не умеет список ссылок").arg(relativeToProject(path)));
        return;
    }

    m_referencesPath = path;
    m_referencesLine = at.value(QStringLiteral("line")).toInt();
    m_referencesCharacter = at.value(QStringLiteral("character")).toInt();
    // Пока ответа нет, заметка пустая: панель сама пишет «спрашиваю сервер»
    // и не выдаёт молчание за «никто не использует».
    m_lsp->requestReferences(path, m_referencesLine, m_referencesCharacter);
}

void ApplicationController::clearReferences()
{
    m_referencesPath.clear();
    m_referencesLine = -1;
    m_referencesCharacter = -1;
    m_references->clear();
}

void ApplicationController::requestCompletion(int position)
{
    const QVariantMap at = lspPosition(position);
    if (at.isEmpty())
        return;
    m_lsp->requestCompletion(at.value(QStringLiteral("path")).toString(),
                             at.value(QStringLiteral("line")).toInt(),
                             at.value(QStringLiteral("character")).toInt());
}

void ApplicationController::requestSignatureHelp(int position)
{
    const QVariantMap at = lspPosition(position);
    if (at.isEmpty())
        return;
    m_lsp->requestSignatureHelp(at.value(QStringLiteral("path")).toString(),
                                at.value(QStringLiteral("line")).toInt(),
                                at.value(QStringLiteral("character")).toInt());
}

void ApplicationController::requestInlayHints(int fromPosition, int toPosition)
{
    if (!m_activeDocument)
        return;
    const QVariantMap from = lspPosition(qMin(fromPosition, toPosition));
    const QVariantMap to = lspPosition(qMax(fromPosition, toPosition));
    if (from.isEmpty() || to.isEmpty())
        return;
    m_lsp->requestInlayHints(from.value(QStringLiteral("path")).toString(),
                             from.value(QStringLiteral("line")).toInt(),
                             to.value(QStringLiteral("line")).toInt());
}

QVariantList ApplicationController::lspServers() const
{
    const LspSettings settings = m_lsp->settings();
    QVariantList rows;
    rows.reserve(settings.servers.size());
    for (const LspServerSettings &server : settings.servers) {
        QString title = server.language;
        QString defaultProgram;
        QString defaultArguments;
        QStringList candidates = {server.program};
        for (const LspLanguageDefaults &defaults : lspDefaultLanguages()) {
            if (defaults.language != server.language)
                continue;
            title = defaults.title;
            defaultProgram = defaults.programs.value(0);
            defaultArguments = defaults.arguments.join(QLatin1Char(' '));
            // Пустая программа и подставленный реестром первый кандидат —
            // это «по реестру»: проверяем весь список, как и менеджер.
            candidates = lspProgramCandidates(server);
            if (candidates.isEmpty())
                candidates = QStringList{server.program};
            break;
        }
        // Локальный npm-пакет сервера лежит в node_modules/.bin корня проекта:
        // без этой проверки «найден» врал бы для обычной установки JS/TS.
        const QString root = m_lsp->projectRoot();
        bool found = false;
        for (const QString &candidate : std::as_const(candidates))
            found = found || lspProgramAvailable(candidate, root);

        QVariantMap row;
        row.insert(QStringLiteral("language"), server.language);
        row.insert(QStringLiteral("title"), title);
        row.insert(QStringLiteral("enabled"), server.enabled);
        row.insert(QStringLiteral("program"), server.program);
        // Аргументы — одной строкой, как их вводят в командной строке.
        row.insert(QStringLiteral("arguments"), server.arguments.join(QLatin1Char(' ')));
        row.insert(QStringLiteral("initializationOptions"), server.initializationOptions);
        row.insert(QStringLiteral("root"), server.root);
        row.insert(QStringLiteral("found"), found);
        // Команда установки — для языков, которых нет в дистрибутиве.
        row.insert(QStringLiteral("installHint"), lspInstallHint(server.language));
        // Готовая строка initializationOptions для серверов, которым без неё
        // не включить нужное (у TS — подсказки в коде). Лист предлагает её
        // кнопкой: набрать JSON по пустому полю человек не догадается.
        row.insert(QStringLiteral("initHint"), lspInitializationHint(server.language));
        // Что было бы без настроек: по этой паре кнопка «Сбросить» возвращает
        // сервер к реестру.
        row.insert(QStringLiteral("defaultProgram"), defaultProgram);
        row.insert(QStringLiteral("defaultArguments"), defaultArguments);
        rows.append(row);
    }
    return rows;
}

bool ApplicationController::saveLspServers(const QVariantList &rows)
{
    LspSettings settings = m_lsp->settings();
    for (const QVariant &value : rows) {
        const QVariantMap row = value.toMap();
        const QString language = row.value(QStringLiteral("language")).toString();
        for (LspServerSettings &server : settings.servers) {
            if (server.language != language)
                continue;
            server.enabled = row.value(QStringLiteral("enabled"), true).toBool();
            server.program = row.value(QStringLiteral("program")).toString().trimmed();
            server.arguments =
                QProcess::splitCommand(row.value(QStringLiteral("arguments")).toString());
            server.initializationOptions =
                row.value(QStringLiteral("initializationOptions")).toString().trimmed();
            server.root = row.value(QStringLiteral("root")).toString().trimmed();
            break;
        }
    }

    // Битый JSON лучше поймать здесь: сервер на строку вместо объекта отвечает
    // отказом initialize, и разбираться пришлось бы по логу stderr.
    for (const LspServerSettings &server : std::as_const(settings.servers)) {
        if (server.initializationOptions.isEmpty())
            continue;
        QJsonParseError parseError{};
        const QJsonDocument doc =
            QJsonDocument::fromJson(server.initializationOptions.toUtf8(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !(doc.isObject() || doc.isArray())) {
            postStatus(
                QStringLiteral("LSP %1: initializationOptions — не JSON").arg(server.language));
            return false;
        }
    }

    QString error;
    if (!settings.save(&error)) {
        postStatus(error);
        return false;
    }
    m_lsp->setSettings(settings);
    postStatus(QStringLiteral("LSP: настройки сохранены"));
    return true;
}

QString ApplicationController::lspSettingsPath() const
{
    return LspSettings::filePath();
}

// Путь от корня проекта — так его видно и в панели, и в статусбаре.
QString ApplicationController::relativeToProject(const QString &path) const
{
    if (m_projectPath.isEmpty())
        return path;
    return QDir(m_projectPath).relativeFilePath(path);
}

void ApplicationController::requestCodeActionsAt(int row)
{
    const QVariantMap info = m_diagnostics ? m_diagnostics->rowInfo(row) : QVariantMap();
    const QString path = info.value(QStringLiteral("path")).toString();
    clearCodeActions();
    if (path.isEmpty()) {
        m_codeActionsNote = QStringLiteral("строка проблем пропала: список обновился");
        emit codeActionsChanged();
        return;
    }
    requestCodeActions(path, info.value(QStringLiteral("line")).toInt(),
                       info.value(QStringLiteral("column")).toInt());
}

// Каретка в редакторе (Ctrl+.): место берётся из позиции в документе, а
// контекст диагностики — по её строке. Диагностики на строке может не быть
// вовсе: серверу такой контекст не мешает (список просто пустой), а refactor
// и «извлечь функцию» работают именно так.
void ApplicationController::requestCodeActionsAtCursor(int position)
{
    const QVariantMap at = lspPosition(position);
    const QString path = at.value(QStringLiteral("path")).toString();
    clearCodeActions();
    if (path.isEmpty()) {
        m_codeActionsNote = QStringLiteral("нет активного файла");
        emit codeActionsChanged();
        return;
    }
    requestCodeActions(path, at.value(QStringLiteral("line")).toInt(),
                       at.value(QStringLiteral("character")).toInt());
}

void ApplicationController::clearCodeActions()
{
    // Прежний ответ к новому месту не относится: меню могло остаться открытым,
    // а список — от прошлого клика.
    m_codeActions.clear();
    m_codeActionsNote.clear();
    m_codeActionPath.clear();
    m_codeActionLine = 0;
    m_codeActionCharacter = 0;
}

// Общий путь запроса: панель «Проблемы» знает номер плоской строки, редактор —
// позицию каретки, а дальше всё одинаково.
void ApplicationController::requestCodeActions(const QString &path, int line, int character)
{
    const QString relative = relativeToProject(path);
    if (!m_lsp->prepareDocument(path)) {
        m_codeActionsNote =
            QStringLiteral("%1: языкового сервера для файла нет — править вручную").arg(relative);
        emit codeActionsChanged();
        return;
    }
    if (m_lsp->serverState(path) == QLatin1String("starting")) {
        m_codeActionsNote =
            QStringLiteral("%1: сервер ещё запускается — повторите через пару секунд")
                .arg(relative);
        emit codeActionsChanged();
        return;
    }
    if (!m_lsp->supportsCodeActions(path)) {
        m_codeActionsNote = QStringLiteral("%1: сервер не умеет быстрые правки").arg(relative);
        emit codeActionsChanged();
        return;
    }

    m_codeActionPath = path;
    m_codeActionLine = line;
    m_codeActionCharacter = character;
    // Пока ответа нет, заметка пустая: панель подписывает такое меню сама
    // («спрашиваем сервер…») и не выдаёт молчание за «правок нет».
    m_lsp->requestCodeActions(path, line, character, m_diagnostics->codeActionContext(path, line));
    emit codeActionsChanged();
}

void ApplicationController::applyCodeAction(int index)
{
    if (m_codeActionPath.isEmpty() || index <= 0) {
        m_codeActionsNote = QStringLiteral("список быстрых правок устарел: откройте его заново");
        emit codeActionsChanged();
        return;
    }
    m_codeActionsNote = QStringLiteral("применяем правку…");
    emit codeActionsChanged();
    m_lsp->requestApplyCodeAction(m_codeActionPath, m_codeActionLine, m_codeActionCharacter, index);
}

void ApplicationController::finishCodeActions(const QString &path, int line, int character,
                                              const QVariantList &actions)
{
    // Этим же сигналом пользуется агент (`code_action`): чужой ответ меню не
    // наполняет — иначе в панели оказался бы список от другого места.
    if (path != m_codeActionPath || line != m_codeActionLine || character != m_codeActionCharacter)
        return;
    m_codeActions = actions;
    if (actions.isEmpty()) {
        m_codeActionsNote = QStringLiteral("%1:%2 — сервер не предложил быстрых правок")
                                .arg(relativeToProject(path))
                                .arg(line + 1);
    } else {
        m_codeActionsNote.clear();
    }
    emit codeActionsChanged();
}

void ApplicationController::finishCodeActionEdit(const QString &path, int line, int character,
                                                 const QVariantMap &edit)
{
    if (path != m_codeActionPath || line != m_codeActionLine || character != m_codeActionCharacter)
        return;

    const QString relative = relativeToProject(path);
    if (!edit.value(QStringLiteral("available")).toBool()) {
        QString message = edit.value(QStringLiteral("message")).toString();
        if (message.isEmpty())
            message = QStringLiteral("сервер не вернул правок");
        m_codeActionsNote = QStringLiteral("%1: %2").arg(relative, message);
        postStatus(m_codeActionsNote);
        emit codeActionsChanged();
        return;
    }

    const QVariantList files = edit.value(QStringLiteral("files")).toList();
    if (files.isEmpty()) {
        // Сервер выполнил команду сам (executeCommand): править файлы нечего,
        // но действие состоялось.
        QString message = edit.value(QStringLiteral("message")).toString();
        if (message.isEmpty())
            message = QStringLiteral("сервер выполнил действие сам");
        m_codeActionsNote = QStringLiteral("%1: %2").arg(relative, message);
        postStatus(m_codeActionsNote);
        emit codeActionsChanged();
        return;
    }

    // Правка сервера пишется сразу: подтверждения у панели нет — так же, как
    // у edit_file у агента. applyServerEdits применяет диапазоны от конца
    // к началу и отказывается целиком, если они пересекаются.
    FileTools::Context context{m_projectPath, QStringLiteral("full"), {}};
    const FileTools::Result result = FileTools::applyServerEdits(context, files);

    QStringList written;
    for (const QVariant &entry : files)
        written.append(entry.toMap().value(QStringLiteral("path")).toString());
    if (result.ok)
        reloadAfterServerEdit(written);

    // Список закрывается в любом случае: действие одноразовое, а второй клик
    // по тому же пункту применял бы его к уже сдвинутому тексту.
    m_codeActions.clear();
    m_codeActionsNote = QStringLiteral("%1: %2").arg(relative, result.output);
    postStatus(m_codeActionsNote);
    emit codeActionsChanged();
}

void ApplicationController::reloadAfterServerEdit(const QStringList &paths)
{
    // Индекс держит текст файлов в памяти целиком, а не по файлу: сбрасываем
    // его один раз на всю пачку правок.
    if (!paths.isEmpty())
        ProjectIndex::invalidate(m_projectPath);
    // Файлы, которых нет во вкладках: сервер узнает о них событием файловой
    // системы. Открытые получают didChange ниже — по тексту документа.
    QStringList closed;
    for (const QString &path : paths) {
        if (path.isEmpty())
            continue;
        CodeDocument *document = documentByPath(path);
        if (!document) {
            closed.append(path);
            continue;
        }
        if (!document->isModified()) {
            QString error;
            if (!document->reloadIfChanged(&error) && !error.isEmpty())
                postStatus(error);
        }
        // У сервера своя версия документа: правка пришла от него, но текст он
        // помнит прежний, и следующая пауза набора вернула бы старый.
        m_lsp->updateDocument(path, document->contents());
        // Перезапись через QSaveFile (новый inode) выбивает путь из наблюдения.
        m_fileWatcher->addPath(path);
    }
    // Неоткрытые: без события сервер ругался бы на старый текст (правка
    // заголовка не видна в .cpp, который сервер держит открытым).
    m_lsp->notifyFilesChanged(closed);
}

QStringList ApplicationController::dirtyPaths() const
{
    QStringList paths;
    if (!m_documents)
        return paths;
    for (int row = 0; row < m_documents->count(); ++row) {
        const CodeDocument *document = m_documents->documentAt(row);
        if (document && document->isModified() && !document->filePath().isEmpty())
            paths.append(document->filePath());
    }
    return paths;
}

// Область замены: либо весь текущий результат поиска, либо один файл
// («только в этом файле» в панели — обычно активный документ).
QStringList ApplicationController::replaceScope(const QString &onlyPath) const
{
    if (!onlyPath.isEmpty())
        return {onlyPath};
    return m_projectSearch ? m_projectSearch->resultPaths() : QStringList();
}

QVariantMap ApplicationController::replacePreview(const QString &needle, const QString &replacement,
                                                  bool caseSensitive, bool wholeWord, bool regex,
                                                  const QString &onlyPath) const
{
    QVariantMap answer;
    if (!m_projectSearch || needle.isEmpty())
        return answer;

    ProjectReplace::Options options;
    options.caseSensitive = caseSensitive;
    options.wholeWord = wholeWord;
    options.regex = regex;

    // Битый шаблон — пустой план и причина в skipped: панель покажет её вместо
    // «заменять нечего», иначе человек правит не тот тумблер.
    if (regex && !QRegularExpression(needle).isValid()) {
        answer.insert(QStringLiteral("rows"), QVariantList());
        answer.insert(
            QStringLiteral("skipped"),
            QStringList{
                QStringLiteral("битый шаблон: %1").arg(QRegularExpression(needle).errorString())});
        answer.insert(QStringLiteral("files"), 0);
        answer.insert(QStringLiteral("total"), 0);
        return answer;
    }

    // Файлы — из текущего результата поиска, а не обход проекта заново:
    // человек видит список до замены и точно знает, что попадает под неё.
    const ProjectReplace::Plan plan = ProjectReplace::plan(
        m_projectPath, replaceScope(onlyPath), needle, replacement, options, dirtyPaths());

    QVariantList rows;
    rows.reserve(plan.files.size());
    for (const ProjectReplace::FileChange &change : plan.files) {
        rows.append(QVariantMap{
            {QStringLiteral("file"), change.file},
            {QStringLiteral("path"), change.path},
            {QStringLiteral("line"), change.line},
            {QStringLiteral("count"), change.count},
            {QStringLiteral("before"), change.before},
            {QStringLiteral("after"), change.after},
        });
    }

    answer.insert(QStringLiteral("rows"), rows);
    answer.insert(QStringLiteral("skipped"), QStringList(plan.skipped));
    answer.insert(QStringLiteral("files"), int(plan.files.size()));
    answer.insert(QStringLiteral("total"), plan.total);
    return answer;
}

QVariantMap ApplicationController::replaceInFound(const QString &needle, const QString &replacement,
                                                  bool caseSensitive, bool wholeWord, bool regex,
                                                  const QString &onlyPath)
{
    QVariantMap answer;
    if (!m_projectSearch || needle.isEmpty())
        return answer;

    ProjectReplace::Options options;
    options.caseSensitive = caseSensitive;
    options.wholeWord = wholeWord;
    options.regex = regex;

    const ProjectReplace::Plan plan = ProjectReplace::plan(
        m_projectPath, replaceScope(onlyPath), needle, replacement, options, dirtyPaths());
    const ProjectReplace::Report report = ProjectReplace::apply(plan);

    // Индекс держит текст файлов в памяти: без сброса следующий поиск
    // показывал бы строки, которых на диске уже нет.
    ProjectIndex::invalidate(m_projectPath);

    // Журнал отката — снимки записанных файлов. Пустой ответ журнал не трогает:
    // если писать было нечего, откатывать всё ещё есть что (прошлую пачку).
    if (!report.snapshots.isEmpty()) {
        m_replaceUndo = report.snapshots;
        emit canUndoReplaceChanged();
    }

    // Открытые вкладки: в план не попали файлы с несохранёнными правками, поэтому
    // перечитать остальные безопасно — иначе редактор показывал бы старый текст.
    for (const QString &path : report.written) {
        if (CodeDocument *document = documentByPath(path)) {
            document->reload();
            // Сервер держит свой текст: без didChange он отвечал бы по старой
            // версии файла до следующей правки в редакторе.
            m_lsp->updateDocument(path, document->contents());
        }
    }
    // Запись файлов меняет рабочее дерево — буквы в проводнике должны совпасть.
    if (m_fileTree)
        m_fileTree->refreshGitStatus();

    QString summary;
    if (report.replaced == 0 && report.failed.isEmpty())
        summary = QStringLiteral("заменять было нечего");
    else
        summary = QStringLiteral("заменено %1 в %2 файлах").arg(report.replaced).arg(report.files);
    if (!report.failed.isEmpty()) {
        summary += QStringLiteral(" · не вышло: %1").arg(report.failed.join(QStringLiteral("; ")));
    }
    postStatus(summary);

    answer.insert(QStringLiteral("files"), report.files);
    answer.insert(QStringLiteral("replaced"), report.replaced);
    answer.insert(QStringLiteral("failed"), QStringList(report.failed));
    answer.insert(QStringLiteral("summary"), summary);

    // Строки результата после замены устарели: свежий проход покажет, что
    // действительно осталось в файлах.
    m_projectSearch->search();
    return answer;
}

QVariantMap ApplicationController::undoReplace()
{
    QVariantMap answer;
    if (m_replaceUndo.isEmpty()) {
        answer.insert(QStringLiteral("files"), 0);
        answer.insert(QStringLiteral("restored"), QStringList());
        answer.insert(QStringLiteral("skipped"), QStringList());
        answer.insert(QStringLiteral("summary"), QStringLiteral("отменять нечего"));
        return answer;
    }

    const ProjectReplace::UndoReport report = ProjectReplace::undo(m_replaceUndo, dirtyPaths());
    // Журнал одноразовый: после откатa файлы снова «до», и повторный откат
    // вернул бы «до» поверх чего-то другого — это уже не отмена.
    m_replaceUndo.clear();
    emit canUndoReplaceChanged();

    // Индекс держит текст файлов в памяти — без сброса следующий поиск
    // показывал бы строки, которых на диске уже нет.
    ProjectIndex::invalidate(m_projectPath);
    for (const QString &path : report.restored) {
        if (CodeDocument *document = documentByPath(path)) {
            document->reload();
            m_lsp->updateDocument(path, document->contents());
        }
    }
    if (m_fileTree)
        m_fileTree->refreshGitStatus();

    QString summary;
    if (report.files == 0)
        summary = QStringLiteral("откат невозможен: файлы изменились после замены");
    else
        summary = QStringLiteral("откат: возвращено файлов — %1").arg(report.files);
    if (!report.skipped.isEmpty())
        summary +=
            QStringLiteral(" · не тронуто: %1").arg(report.skipped.join(QStringLiteral("; ")));
    postStatus(summary);

    answer.insert(QStringLiteral("files"), report.files);
    answer.insert(QStringLiteral("restored"), QStringList(report.restored));
    answer.insert(QStringLiteral("skipped"), QStringList(report.skipped));
    answer.insert(QStringLiteral("summary"), summary);

    // Строки результата после отката устарели.
    if (m_projectSearch)
        m_projectSearch->search();
    return answer;
}

ApplicationController::~ApplicationController() = default;

int ApplicationController::indexOf(CodeDocument *doc) const
{
    return m_documents->indexOfDocument(doc);
}

void ApplicationController::setActiveIndexInternal(int index, bool fromMru)
{
    if (index < 0 || index >= m_documents->count())
        return;
    CodeDocument *doc = m_documents->documentAt(index);
    if (m_activeDocument == doc)
        return;
    m_activeDocument = doc;
    m_activeIndex = index;
    m_documents->setActiveIndex(index);
    // История активаций — до сигналов: тот, кто перерисует полосу, увидит уже
    // новый порядок, и соседний Ctrl+Tab сразу пойдёт верно.
    m_documents->noteActivated(doc, fromMru);

    emit activeDocumentChanged();
    emit activeIndexChanged();
}

void ApplicationController::cycleTab(int step)
{
    const int row = m_documents->nextMruRow(step);
    if (row < 0)
        return;
    // Обход вернулся к текущей вкладке — следующий Ctrl+Tab начнёт заново.
    if (row == m_activeIndex) {
        m_documents->resetMruCycle();
        return;
    }
    setActiveIndexInternal(row, true);
}

void ApplicationController::activateTabNumber(int number)
{
    if (number < 1 || number > 9)
        return;
    const int count = m_documents->count();
    if (count == 0)
        return;
    int row = number - 1;
    // Девятка — крайняя вкладка (VS Code): при десяти вкладках это десятая.
    if (row >= count) {
        if (number != 9)
            return;
        row = count - 1;
    }
    setActiveIndexInternal(row);
}

void ApplicationController::openFile(const QUrl &url)
{
    if (!url.isValid())
        return;
    openPath(url.isLocalFile() ? url.toLocalFile() : url.toString());
}

QVariantMap ApplicationController::outputLinkAt(const QString &text, int position) const
{
    const OutputLinks::Link link = OutputLinks::at(text, position);
    if (!link.isValid())
        return {};
    const QString absolute = OutputLinks::absolute(link, m_projectPath);
    if (absolute.isEmpty())
        return {};
    QString label = QFileInfo(absolute).fileName();
    if (link.line > 0)
        label += QStringLiteral(":%1").arg(link.line);
    if (link.column > 0)
        label += QStringLiteral(":%1").arg(link.column);
    QVariantMap map;
    map.insert(QStringLiteral("path"), absolute);
    map.insert(QStringLiteral("line"), link.line);
    map.insert(QStringLiteral("column"), link.column);
    // Подпись — для подсказки при наведении: полный путь в строке вывода
    // бывает втрое длиннее видимой части.
    map.insert(QStringLiteral("label"), label);
    return map;
}

void ApplicationController::openPath(const QString &path)
{
    // Путь из строки: абсолютный берётся как есть — файл вправе быть вне
    // проекта (свой заголовок, файл из /tmp), и открыть его надо, а не
    // потерять на границе; относительный считается от корня проекта, а не от
    // рабочего каталога программы (ProjectPath::absolute).
    const QString abs = ProjectPath::absolute(m_projectPath, path);
    if (abs.isEmpty())
        return;

    for (int i = 0; i < m_documents->count(); ++i) {
        CodeDocument *doc = m_documents->documentAt(i);
        if (doc && doc->filePath() == abs) {
            setActiveIndexInternal(i);
            // Открытие уже открытого — тоже «недавний»: вкладка становится
            // текущей, и по истории к ней вернутся снова.
            m_recent->noteOpened(abs);
            return;
        }
    }

    auto *doc = new CodeDocument(this);
    // Через load, а не setFileContent: только он ловит CRLF и BOM и отказывает
    // двоичному файлу или файлу больше потолка. Иначе первый Ctrl+S переписал бы
    // CRLF-файл целиком, а бинарник в буфере превратился бы в мусор.
    QString error;
    if (!doc->load(abs, &error)) {
        delete doc;
        postStatus(error.isEmpty() ? QStringLiteral("Не удалось открыть: %1").arg(abs) : error);
        // Файл не открылся (двоичный, больше потолка, нет прав) — из истории его
        // убираем: строка списка иначе вела бы в ту же ошибку.
        m_recent->forget(abs);
        return;
    }

    const int index = adoptDocument(doc);
    setActiveIndexInternal(index);
    postStatus(QStringLiteral("Открыт: %1").arg(abs));
}

int ApplicationController::adoptDocument(CodeDocument *doc)
{
    m_ownedDocuments.append(doc);
    // История сессии: файл открыт — он первый в «недавних» и больше не считается
    // закрытым (Ctrl+Shift+E и Ctrl+Shift+U берут строки оттуда).
    if (!doc->filePath().isEmpty())
        m_recent->noteOpened(doc->filePath());
    const int index = m_documents->append(doc);
    connect(doc, &CodeDocument::saved, this, [this, doc]() {
        // При автосохранении строку в статусе даёт сам проход по вкладкам:
        // иначе каждый файл писал бы «Сохранено: …» в одиночку.
        if (!m_autosaving)
            postStatus(QStringLiteral("Сохранено: %1").arg(doc->filePath()));
        // QSaveFile пишет через переименование, а наблюдатель перестаёт следить
        // за переименованным файлом — возвращаем путь под наблюдение.
        watchDocument(doc);
        // Карта файла пересобирается на сохранении: правки сдвигают строки, а
        // крошки и закреплённая строка живут по её границам. На каждое нажатие
        // клавиши этого не делается — разбор файла на паузе набора стоил бы
        // столько же, сколько подсветка по дереву, и это уже было бы заметно.
        if (doc == m_activeDocument)
            refreshFileSymbols();
    });
    // Путь меняется при «Сохранить как…»: наблюдение идёт за новым.
    connect(doc, &CodeDocument::filePathChanged, this, [this, doc]() { watchDocument(doc); });
    // Языковой сервер узнаёт о файле только сейчас: до этого документа нет.
    attachLsp(doc);
    watchDocument(doc);

    emit documentAdded(index);
    return index;
}

void ApplicationController::watchDocument(CodeDocument *document)
{
    if (!document || !m_fileWatcher)
        return;
    const QString path = document->filePath();
    // «Сохранить как…» перевело документ на другой файл: за старым больше не
    // следим (вкладка на путь одна, другой документ его не держит).
    const QString previous = m_watchedPaths.take(document);
    if (!previous.isEmpty() && previous != path)
        m_fileWatcher->removePath(previous);
    if (path.isEmpty())
        return;
    m_fileWatcher->addPath(path);
    m_watchedPaths.insert(document, path);
}

void ApplicationController::unwatchDocument(CodeDocument *document)
{
    if (!document || !m_fileWatcher)
        return;
    const QString path = m_watchedPaths.take(document);
    if (!path.isEmpty())
        m_fileWatcher->removePath(path);
}

void ApplicationController::onWatchedFileChanged(const QString &path)
{
    CodeDocument *document = nullptr;
    for (auto it = m_watchedPaths.constBegin(); it != m_watchedPaths.constEnd(); ++it) {
        if (it.value() == path) {
            document = it.key();
            break;
        }
    }
    if (!document) {
        // Вкладку уже закрыли — путь просто снимаем.
        m_fileWatcher->removePath(path);
        return;
    }

    const QString name = QFileInfo(path).fileName();
    if (!QFileInfo::exists(path)) {
        // Переименование или удаление: дальше наблюдать не за чем.
        postStatus(QStringLiteral("%1 удалён на диске — буфер остался открыт").arg(name));
        m_fileWatcher->removePath(path);
        return;
    }

    // Собственное сохранение тоже приходит сюда: его отсекает reloadIfChanged
    // (сравнение с буфером), иначе каждый Ctrl+S сбрасывал бы undo.
    if (document->isModified()) {
        postStatus(QStringLiteral("%1 изменён на диске; в буфере есть правки — "
                                  "сохранение перезапишет файл")
                       .arg(name));
        return;
    }

    QString error;
    if (document->reloadIfChanged(&error)) {
        postStatus(QStringLiteral("%1 перечитан: файл изменён на диске").arg(name));
        // Индекс держит текст файлов в памяти, а сервер — свою версию документа.
        ProjectIndex::invalidate(m_projectPath);
        m_lsp->updateDocument(document->filePath(), document->contents());
        if (m_fileTree)
            m_fileTree->refreshGitStatus();
    } else if (!error.isEmpty()) {
        postStatus(error);
    }
    // После переименования файл мог выпасть из наблюдения — возвращаем.
    m_fileWatcher->addPath(path);
}

void ApplicationController::onTreeItemCreated(const QString &path)
{
    Q_UNUSED(path)
    // Новый файл в списке путей: без сброса следующий search_text и палитра
    // не увидели бы его до TTL.
    ProjectIndex::invalidate(m_projectPath);
}

void ApplicationController::onTreeItemRenamed(const QString &oldPath, const QString &newPath)
{
    ProjectIndex::invalidate(m_projectPath);

    // Переезжает не только сам файл, но и открытые вкладки из переименованной
    // папки: путь прежнего каталога после rename уже не существует.
    const QString prefix = oldPath + QLatin1Char('/');
    for (int i = 0; i < m_documents->count(); ++i) {
        CodeDocument *document = m_documents->documentAt(i);
        if (!document)
            continue;
        const QString path = document->filePath();
        QString target;
        if (path == oldPath)
            target = newPath;
        else if (path.startsWith(prefix))
            target = newPath + path.mid(oldPath.size());
        if (target.isEmpty())
            continue;

        // Сервер держит документ под старым путём: закрываем его и открываем
        // под новым — иначе диагностика и правки уходили бы в никуда.
        m_lsp->closeDocument(path);
        // filePathChanged внутри сам вернёт наблюдение за файлом на новый путь.
        document->retargetPath(target);
        m_lsp->openDocument(target, document->contents());
    }

    if (m_projectSearch)
        m_projectSearch->search();
}

void ApplicationController::onTreeItemRemoved(const QString &path)
{
    ProjectIndex::invalidate(m_projectPath);

    // Буфер не закрываем и текст не теряем: удаление могло быть промахом, а
    // вернуть из корзины — одна кнопка. Наблюдение за файлом само скажет
    // «удалён на диске — буфер остался открыт» (onWatchedFileChanged).
    const QString prefix = path + QLatin1Char('/');
    for (int i = 0; i < m_documents->count(); ++i) {
        CodeDocument *document = m_documents->documentAt(i);
        if (!document)
            continue;
        const QString filePath = document->filePath();
        if (filePath == path || filePath.startsWith(prefix))
            m_lsp->closeDocument(filePath);
    }

    if (m_projectSearch)
        m_projectSearch->search();
}

void ApplicationController::setProjectPath(const QString &path)
{
    const QString abs = QDir(path).absolutePath();
    if (abs == m_projectPath)
        return;
    m_projectPath = abs;
    m_fileTree->setRootPath(abs);
    // Наблюдение за деревом нужно не только агенту: без него панель поиска
    // узнаёт о новых файлах только по запасному TTL (3 с). Зовётся из UI-потока
    // (контроллер живёт в нём), поэтому QFileSystemWatcher создать можно.
    ProjectIndex::attachWatcher();
    // Python-инструменты смотрят в тот же корень: из него берётся venv
    // проекта и рабочий каталог запуска.
    m_python->setProjectRoot(abs);
    m_node->setProjectRoot(abs);
    // Корень — и для языковых серверов (rootUri), и для путей в диагностике.
    m_lsp->setProjectRoot(abs);
    m_diagnostics->setRootPath(abs);
    // Уже после setProjectRoot: только тут pylsp узнаёт, какой venv считать
    // своим, и подпись его запуска считается по новому корню.
    applyPythonSettings();
    emit projectPathChanged();
}

void ApplicationController::closeTab(int index)
{
    if (index < 0 || index >= m_documents->count())
        return;
    CodeDocument *doc = m_documents->takeDocument(index);
    if (!doc)
        return;
    // В историю — до удаления документа: место каретки живёт в нём, его пишет
    // редактор (CodeEditorView.rememberCaret) на каждое движение. Вкладка без
    // файла не запоминается — это решает модель.
    m_recent->noteClosed(doc->filePath(), doc->caretLine(), doc->caretColumn());
    const bool wasActive = (doc == m_activeDocument);
    // Сервер должен узнать о закрытии до того, как документ исчезнет: иначе
    // он будет держать в памяти его текст, а диагностика останется в панели.
    m_lsp->closeDocument(doc->filePath());
    m_diagnostics->clearFile(doc->filePath());
    unwatchDocument(doc);
    m_ownedDocuments.removeAll(doc);
    doc->deleteLater();

    emit documentRemoved(index);

    if (wasActive) {
        m_activeDocument = nullptr;
        m_activeIndex = -1;
        if (m_documents->count() > 0)
            setActiveIndexInternal(qBound(0, index - 1, m_documents->count() - 1));
        else
            emit activeDocumentChanged();
    } else if (index < m_activeIndex) {
        // Закрыли вкладку левее активной — она сдвинулась на одну влево.
        m_activeIndex = m_documents->activeIndex();
        emit activeIndexChanged();
    }
}

// Сколько вкладок закрылось и сколько оставлено: один текст на все три
// команды — иначе «Закрыть все» молча оставило бы изменённые вкладки.
void ApplicationController::reportClosedTabs(int closed, int skipped)
{
    if (skipped > 0) {
        postStatus(QStringLiteral("Закрыто вкладок: %1; изменённые оставлены: %2")
                       .arg(closed)
                       .arg(skipped));
        return;
    }
    if (closed > 0)
        postStatus(QStringLiteral("Закрыто вкладок: %1").arg(closed));
}

int ApplicationController::closeOtherTabs(int index)
{
    if (index < 0 || index >= m_documents->count())
        return 0;
    // Вкладка, по которой щёлкнули, остаётся активной: закрытие соседей
    // сдвигает её номер, поэтому помним документ, а не строку.
    CodeDocument *kept = m_documents->documentAt(index);
    int closed = 0;
    int skipped = 0;
    // С конца: номера закрытых вкладок уже позади, а индексы впереди не едут.
    for (int i = m_documents->count() - 1; i >= 0; --i) {
        CodeDocument *doc = m_documents->documentAt(i);
        if (!doc || doc == kept)
            continue;
        if (doc->isModified()) {
            ++skipped;
            continue;
        }
        closeTab(i);
        ++closed;
    }
    const int row = m_documents->indexOfDocument(kept);
    if (row >= 0)
        setActiveIndexInternal(row);
    reportClosedTabs(closed, skipped);
    return closed;
}

int ApplicationController::closeSavedTabs()
{
    int closed = 0;
    // Сохранённые — те, что совпадают с диском: у вкладки без пути без правок
    // терять тоже нечего.
    for (int i = m_documents->count() - 1; i >= 0; --i) {
        CodeDocument *doc = m_documents->documentAt(i);
        if (!doc || doc->isModified())
            continue;
        closeTab(i);
        ++closed;
    }
    reportClosedTabs(closed, 0);
    return closed;
}

int ApplicationController::closeAllTabs()
{
    int closed = 0;
    int skipped = 0;
    // Изменённые остаются: правки не теряются без спроса. Диалог подтверждения
    // живёт в полосе вкладок и показывается по одной вкладке — пачкой его не
    // зовут, иначе вопросы шли бы очередью на каждую.
    for (int i = m_documents->count() - 1; i >= 0; --i) {
        CodeDocument *doc = m_documents->documentAt(i);
        if (!doc)
            continue;
        if (doc->isModified()) {
            ++skipped;
            continue;
        }
        closeTab(i);
        ++closed;
    }
    reportClosedTabs(closed, skipped);
    return closed;
}

int ApplicationController::saveAll()
{
    int saved = 0;
    int failed = 0;
    int skipped = 0;
    for (CodeDocument *doc : std::as_const(m_ownedDocuments)) {
        if (!doc || !doc->isModified())
            continue;
        if (doc->filePath().isEmpty() || doc->isReadOnly()) {
            ++skipped;
            continue;
        }
        // Выравнивание перед записью тут не ждётся: Ctrl+S на одной вкладке
        // может подождать сервер, а десять одновременных запросов — нет (так же
        // поступает автосохранение).
        if (writeDocument(doc))
            ++saved;
        else
            ++failed;
    }

    QStringList parts;
    if (saved > 0)
        parts.append(QStringLiteral("сохранено: %1").arg(saved));
    if (failed > 0)
        parts.append(QStringLiteral("не записалось: %1").arg(failed));
    if (skipped > 0)
        parts.append(QStringLiteral("без пути или только на чтение: %1").arg(skipped));
    if (parts.isEmpty())
        postStatus(QStringLiteral("Сохранять нечего: изменённых вкладок нет"));
    else
        postStatus(QStringLiteral("Сохранение всех: %1").arg(parts.join(QStringLiteral("; "))));
    return saved;
}

bool ApplicationController::moveTab(int from, int to)
{
    if (!m_documents->moveRow(from, to))
        return false;
    // Номер активной вкладки модель уже пересчитала: забираем его, чтобы
    // контроллер не держал свой счёт отдельно от неё.
    const int active = m_documents->activeIndex();
    if (active != m_activeIndex) {
        m_activeIndex = active;
        emit activeIndexChanged();
    }
    return true;
}

void ApplicationController::compareWithDisk()
{
    if (!m_activeDocument) {
        m_diskDiff->clear();
        return;
    }
    // Текст — из буфера (там несохранённое), файл читает модель: у неё тот же
    // путь чтения, что у открытия (BOM снят, CRLF → \n).
    m_diskDiff->compare(m_activeDocument->filePath(), m_activeDocument->contents());
}

bool ApplicationController::revertToDisk()
{
    if (!m_activeDocument)
        return false;
    CodeDocument *document = m_activeDocument;
    const QString path = document->filePath();
    if (path.isEmpty()) {
        postStatus(QStringLiteral("Вкладка без файла: возвращать нечего"));
        return false;
    }
    if (!QFileInfo::exists(path)) {
        postStatus(QStringLiteral("Файла на диске нет: %1").arg(path));
        return false;
    }

    // load, а не reload: у reload ошибки теряются молча, и "вернул" было бы
    // сказано и тогда, когда файл не прочитался. undo и каретка при этом
    // сбрасываются — это и есть цена возврата к диску.
    QString error;
    if (!document->load(path, &error)) {
        postStatus(error);
        return false;
    }
    // Индекс держит текст файлов в памяти, а сервер — свою версию документа.
    ProjectIndex::invalidate(m_projectPath);
    m_lsp->updateDocument(path, document->contents());
    if (m_fileTree)
        m_fileTree->refreshGitStatus();
    // Окно больше не врёт: сравниваем заново — оно покажет «одно и то же».
    m_diskDiff->compare(path, document->contents());
    postStatus(QStringLiteral("%1 возвращён к состоянию на диске").arg(QFileInfo(path).fileName()));
    return true;
}

bool ApplicationController::setActiveEol(bool crlf)
{
    CodeDocument *doc = m_activeDocument;
    if (!doc) {
        postStatus(QStringLiteral("Нет активной вкладки: перевод строки не переключить"));
        return false;
    }
    if (doc->isReadOnly()) {
        postStatus(
            QStringLiteral("%1 только для чтения: вид записи не переключить").arg(doc->fileName()));
        return false;
    }
    if (!doc->setCrlf(crlf)) {
        postStatus(crlf ? QStringLiteral("Перевод строки уже CRLF")
                        : QStringLiteral("Перевод строки уже LF"));
        return false;
    }
    // Говорим не «переключено», а что будет на диске: до сохранения файл
    // прежний, и обещание «уже CRLF» было бы неправдой.
    postStatus(QStringLiteral("%1: сохранение запишет %2")
                   .arg(doc->fileName(), crlf ? QStringLiteral("с CRLF") : QStringLiteral("с LF")));
    return true;
}

bool ApplicationController::setActiveBom(bool on)
{
    CodeDocument *doc = m_activeDocument;
    if (!doc) {
        postStatus(QStringLiteral("Нет активной вкладки: BOM не переключить"));
        return false;
    }
    if (doc->isReadOnly()) {
        postStatus(QStringLiteral("%1 только для чтения: BOM не переключить").arg(doc->fileName()));
        return false;
    }
    if (!doc->setBom(on)) {
        postStatus(on ? QStringLiteral("BOM уже записывается")
                      : QStringLiteral("Файл уже без BOM"));
        return false;
    }
    postStatus(on ? QStringLiteral("%1: сохранение запишет файл с BOM").arg(doc->fileName())
                  : QStringLiteral("%1: сохранение запишет файл без BOM").arg(doc->fileName()));
    return true;
}

QVariantMap ApplicationController::reopenClosed()
{
    const QVariantMap entry = m_recent->takeClosed();
    const QString path = entry.value(QStringLiteral("path")).toString();
    if (path.isEmpty()) {
        postStatus(QStringLiteral("Закрытых вкладок нет"));
        return {};
    }
    // Файл могли удалить или переименовать снаружи, пока вкладка была закрыта:
    // открывать нечего, а строка истории осталась бы с ошибкой навсегда.
    if (!QFileInfo::exists(path)) {
        m_recent->forget(path);
        postStatus(QStringLiteral("Файл не найден: %1").arg(path));
        return {};
    }
    openPath(path);
    // Место каретки ставит Main.qml (editorPane.gotoPlace): у контроллера нет
    // редактора, а pendingLine редактор ждёт только после привязки документа.
    return entry;
}

SessionSnapshot::Session ApplicationController::currentSession() const
{
    SessionSnapshot::Session session;
    session.projectPath = m_projectPath;
    // Строка активной вкладки — тем же числом, что и в полосе: так
    // восстановление найдёт её без пересчёта.
    session.activeIndex = m_activeIndex;
    for (int i = 0; i < m_documents->count(); ++i) {
        CodeDocument *doc = m_documents->documentAt(i);
        if (!doc)
            continue;
        SessionSnapshot::Entry entry;
        entry.path = doc->filePath();
        // Имя есть только у вкладки без файла: у остальных оно берётся из пути.
        if (entry.path.isEmpty())
            entry.displayName = doc->fileName();
        entry.bom = doc->hasBom();
        entry.crlf = doc->hasCrlf();
        entry.modified = doc->isModified();
        entry.line = doc->caretLine();
        entry.column = doc->caretColumn();
        if (SessionSnapshot::needsText(entry.path, entry.modified)) {
            entry.text = doc->contents();
            entry.hasText = true;
        }
        session.entries.append(entry);
    }
    return session;
}

QString ApplicationController::saveSession()
{
    // Смоук вёрстки не трогает боевой снимок: свои вкладки он открывает сам, а
    // чужую сессию разработчика ему видеть нечего. Свой файл у сценария session
    // есть (CHUI_SESSION_JSON), его писать можно.
#if defined(CHUI_DEBUG_HOOKS)
    const QString debugUi = qEnvironmentVariable("CHUI_DEBUG_UI");
    if (!debugUi.isEmpty() && !qEnvironmentVariableIsSet("CHUI_SESSION_JSON"))
        return {};
#endif

    const SessionSnapshot::Session session = currentSession();
    const QString json = SessionSnapshot::toJson(session);
    // Сравнение с прошлым записанным: таймер стучит каждые двадцать секунд, а
    // вкладки и текст между ними чаще всего те же — переписывать мегабайты
    // незачем.
    if (json == m_lastSessionJson)
        return {};

    QString error;
    if (!SessionSnapshot::write(json, &error)) {
        postStatus(error);
        return error;
    }
    m_lastSessionJson = json;
    return {};
}

// --- состояние дерева проводника -------------------------------------------

QVariantMap ApplicationController::treeState(const QString &root) const
{
    // Состояния нет (или файл испорчен) — пустой словарь: дерево откроется как
    // раньше. Говорить об этом в статусе нечего: человек не делал ничего, что
    // могло бы не получиться.
    TreeRestoreState state;
    if (!TreeState::load(root, &state, nullptr))
        return {};

    QVariantMap out;
    out.insert(QStringLiteral("expanded"), state.expanded);
    out.insert(QStringLiteral("selected"), state.selected);
    out.insert(QStringLiteral("scrollRow"), state.scrollRow);
    return out;
}

bool ApplicationController::saveTreeState(const QString &root, const QVariantMap &state)
{
    TreeRestoreState restored;
    // Из QML приходит массив строк: QVariantList терпит и его, и QStringList.
    const QVariantList expanded = state.value(QStringLiteral("expanded")).toList();
    for (const QVariant &value : expanded) {
        const QString path = value.toString();
        if (!path.isEmpty())
            restored.expanded.append(path);
    }
    restored.selected = state.value(QStringLiteral("selected")).toString();
    restored.scrollRow = qMax(0, state.value(QStringLiteral("scrollRow")).toInt());

    QString error;
    if (!TreeState::save(root, restored, &error)) {
        postStatus(error);
        return false;
    }
    return true;
}

// Обе истории лежат в одном файле, поэтому читаются одной загрузкой: два
// отдельных load на каждое открытие панели — это два чтения find.json ради
// строк, которые нужны вместе.
static FindHistory::Lists readFindHistory()
{
    FindHistory::Lists lists;
    // Истории ещё нет или файл испорчен — пустые списки: панель откроется с
    // пустым полем. Говорить об этом в статусе нечего, человек ничего не терял.
    FindHistory::load(&lists, nullptr);
    return lists;
}

QStringList ApplicationController::findHistory() const
{
    return readFindHistory().searches;
}

QStringList ApplicationController::findReplaceHistory() const
{
    return readFindHistory().replacements;
}

void ApplicationController::rememberFind(const QString &needle)
{
    if (needle.trimmed().isEmpty())
        return;
    const FindHistory::Lists kept = FindHistory::remember(readFindHistory(), needle);
    // История — удобство, а не данные: сбой записи (нет прав, диск) не должен
    // ни всплывать в статусе, ни мешать поиску, который уже нашёл вхождения.
    FindHistory::save(kept, nullptr);
}

void ApplicationController::rememberReplace(const QString &replacement)
{
    // Полностью пустую замену не запоминаем: подставлять в поле нечего, а место
    // в списке она бы заняла (строка из пробелов — другое дело, это правка).
    if (replacement.isEmpty())
        return;
    const FindHistory::Lists kept = FindHistory::rememberReplace(readFindHistory(), replacement);
    FindHistory::save(kept, nullptr);
}

void ApplicationController::clearFindHistory()
{
    // Пустой файл вместо удаления: путь остаётся прежним, и следующий запрос
    // просто ляжет на место прежних. Оба списка — это одна история.
    FindHistory::save(FindHistory::Lists{}, nullptr);
}

void ApplicationController::restoreSession()
{
    // Сценарии смоука готовят своё окно сами: чужая сессия сдвигала бы им числа
    // (вкладок, строк), а сценарий session свой снимок пишет сам — до загрузки QML.
#if defined(CHUI_DEBUG_HOOKS)
    const QString debugUi = qEnvironmentVariable("CHUI_DEBUG_UI");
    if (!debugUi.isEmpty() && debugUi != QLatin1String("session"))
        return;
#endif

    SessionSnapshot::Session session;
    QString error;
    if (!SessionSnapshot::load(&session, &error)) {
        if (!error.isEmpty()) {
            postStatus(error);
            // Испорченный снимок больше не с чем сверять: повторять ошибку на
            // каждом старте нельзя, а пользы от него уже нет.
            QFile::remove(SessionSnapshot::filePath());
        }
        return;
    }
    if (session.isEmpty())
        return;

    int missing = 0;
    int lostText = 0;
    // Строки вкладок по строкам снимка: открытые ранее вкладки (и пропущенные
    // строки) сдвигают нумерацию, и номер активной вкладки из снимка сам по
    // себе уже ничего не значит.
    QVector<int> rows(session.entries.size(), -1);
    for (int i = 0; i < session.entries.size(); ++i) {
        const SessionSnapshot::Entry &entry = session.entries[i];
        // Файл уже открыт — второй вкладки на тот же путь не бывает.
        if (!entry.path.isEmpty() && documentByPath(entry.path))
            continue;
        // Файл удалили, пока окно было закрыто: открывать нечего.
        if (!entry.path.isEmpty() && !QFileInfo::exists(entry.path)) {
            ++missing;
            continue;
        }

        auto *doc = new CodeDocument(this);
        if (entry.hasText && (entry.modified || entry.path.isEmpty())) {
            // Текст из снимка — и без чтения файла: на диске может быть старая
            // версия, а в буфере несохранённое.
            doc->restoreFromSnapshot(entry.path, entry.displayName, entry.text, entry.bom,
                                     entry.crlf, entry.modified);
        } else {
            QString why;
            if (entry.path.isEmpty() || !doc->load(entry.path, &why)) {
                delete doc;
                ++missing;
                continue;
            }
        }
        if (entry.textDropped)
            ++lostText;
        doc->noteCaret(entry.line, entry.column);
        rows[i] = adoptDocument(doc);
    }

    int restored = 0;
    for (int row : std::as_const(rows)) {
        if (row >= 0)
            ++restored;
    }
    if (restored == 0) {
        // Восстанавливать было нечего: об этом стоит сказать, иначе снимок
        // выглядит как потерянная сессия.
        const int skipped = session.entries.size() + session.droppedEntries;
        postStatus(
            QStringLiteral("Снимок сессии: вкладок не восстановлено (записей: %1)").arg(skipped));
        return;
    }

    // Активная вкладка — та, что была активной; если её файла нет — последняя.
    const int wanted = (session.activeIndex >= 0 && session.activeIndex < rows.size())
                           ? rows[session.activeIndex]
                           : -1;
    const int activeRow = wanted >= 0 ? wanted : m_documents->count() - 1;
    setActiveIndexInternal(activeRow);

    QStringList parts;
    parts.append(QStringLiteral("Восстановлено вкладок: %1").arg(restored));
    if (missing > 0)
        parts.append(QStringLiteral("не найдено: %1").arg(missing));
    if (session.droppedEntries > 0)
        parts.append(QStringLiteral("не влезло в снимок: %1").arg(session.droppedEntries));
    if (lostText > 0)
        parts.append(QStringLiteral("правки не сохранены: %1").arg(lostText));
    postStatus(parts.join(QStringLiteral("; ")));
}

void ApplicationController::setActiveIndex(int index)
{
    setActiveIndexInternal(index);
}

CodeDocument *ApplicationController::documentAt(int index) const
{
    return m_documents->documentAt(index);
}

QString ApplicationController::fileNameAt(int index) const
{
    CodeDocument *doc = m_documents->documentAt(index);
    return doc ? doc->fileName() : QString();
}

bool ApplicationController::isModifiedAt(int index) const
{
    CodeDocument *doc = m_documents->documentAt(index);
    return doc && doc->isModified();
}

void ApplicationController::newUntitled()
{
    auto *doc = new CodeDocument(this);
    doc->setFileContent(QString(), QString());
    doc->setDisplayName(QStringLiteral("Без имени %1").arg(++m_untitledCounter));

    m_ownedDocuments.append(doc);
    const int index = m_documents->append(doc);

    emit documentAdded(index);
    setActiveIndexInternal(index);
}

void ApplicationController::postStatus(const QString &text)
{
    m_statusText = text;
    emit statusTextChanged();
    emit statusMessage(text);
}

void ApplicationController::quitApplication()
{
    QCoreApplication::quit();
}

bool ApplicationController::save()
{
    CodeDocument *doc = m_activeDocument;
    if (!doc) {
        postStatus(QStringLiteral("Нет активного документа"));
        return false;
    }
    if (doc->filePath().isEmpty()) {
        postStatus(QStringLiteral("У документа нет пути — используйте «Сохранить как…»"));
        return false;
    }
    // Форматирование перед записью (editor.ini): файл пишется только после
    // ответа сервера или сторожа, поэтому true здесь — «принято к записи».
    if (startFormattingBeforeSave(doc))
        return true;
    return writeDocument(doc);
}

// Запись файла без форматирования: сюда приходят и Ctrl+S при выключенной
// настройке, и запуск/линт/форматирование — им ждать выравнивания незачем,
// а файл на диске должен совпасть с буфером.
bool ApplicationController::writeDocument(CodeDocument *document)
{
    if (!document)
        return false;
    if (!document->save()) {
        postStatus(QStringLiteral("Не удалось сохранить: %1").arg(document->filePath()));
        return false;
    }
    // QSaveFile пишет через переименование: наблюдатель мог потерять файл.
    watchDocument(document);
    return true;
}

// Стоит ли ждать форматирования перед записью. false — писать сейчас: настройка
// выключена, сервер не умеет или не жив, язык выравнивает не он, либо другое
// форматирование уже в работе.
bool ApplicationController::startFormattingBeforeSave(CodeDocument *document)
{
    if (!document || document->filePath().isEmpty())
        return false;
    if (!EditorSettings::load().formatOnSave)
        return false;
    const QString path = document->filePath();
    // Этот же файл уже ждёт ответа: второй Ctrl+S не должен слать второй
    // запрос — ответы пришли бы на оба, и файл записался бы дважды.
    if (m_saveFormatPath == path)
        return true;
    // Команда «Форматировать» уже спрашивает сервер про тот же файл: второй
    // запрос дал бы два ответа на один путь.
    if (!m_formatPath.isEmpty())
        return false;
    // Python выравнивает ruff (внешний процесс), а не сервер, — как и у
    // команды форматирования.
    if (path.endsWith(QLatin1String(".py")))
        return false;
    // Сервер ради сохранения не поднимаем: Ctrl+S не должен ждать индексации
    // clangd. Нет живого сервера — пишем файл как есть.
    if (!m_lsp->supportsFormatting(path))
        return false;

    m_saveFormatPath = path;
    m_saveFormatTimer->start();
    // Правки последних 120 мс ещё не ушли серверу: без этого сброса он считал бы
    // координаты по старому тексту, и выравнивание легло бы не туда.
    m_lsp->flushPendingChanges(path);
    m_lsp->requestFormatting(path);
    return true;
}

void ApplicationController::finishSaveFormatting(const QString &path, const QVariantList &edits,
                                                 bool timedOut)
{
    // Ответ на чужой файл (или от прежнего сохранения) — не наш.
    if (m_saveFormatPath.isEmpty() || path != m_saveFormatPath)
        return;
    m_saveFormatPath.clear();
    m_saveFormatTimer->stop();
    const QString relative = relativeToProject(path);

    CodeDocument *document = documentByPath(path);
    if (!document) {
        postStatus(QStringLiteral("%1: сохранить не удалось — вкладка закрыта").arg(relative));
        return;
    }
    if (timedOut) {
        // Файл всё равно пишется: несохранённое не должно висеть из-за
        // молчащего сервера — но и молчание не выдаём за успех.
        if (writeDocument(document))
            postStatus(QStringLiteral("%1: сервер не ответил — сохранили без форматирования")
                           .arg(relative));
        return;
    }
    // null/пустой список — серверу менять нечего: файл уже выровнен.
    if (!edits.isEmpty()) {
        // Правки посчитаны по тексту, который видел сервер, то есть по буферу:
        // на диске текст старее, и писать правки туда нельзя.
        QString error;
        if (applyLspEditsToBuffer(document->textDocument(), edits, &error)) {
            postStatus(QStringLiteral("%1: отформатировано перед записью (правок %2)")
                           .arg(relative)
                           .arg(edits.size()));
        } else {
            postStatus(QStringLiteral("%1: форматирование пропущено — %2").arg(relative, error));
        }
    }
    writeDocument(document);
}

int ApplicationController::autosaveModified()
{
    int saved = 0;
    // Пишутся все изменённые вкладки, а не только активная: человек мог уйти
    // в чат или в терминал, бросив правку в другой вкладке.
    m_autosaving = true;
    for (CodeDocument *doc : std::as_const(m_ownedDocuments)) {
        if (!doc || !doc->isModified() || doc->filePath().isEmpty() || doc->isReadOnly())
            continue;
        if (doc->save()) {
            // QSaveFile пишет через переименование — наблюдение возвращаем.
            watchDocument(doc);
            ++saved;
        }
    }
    m_autosaving = false;
    if (saved > 0)
        postStatus(QStringLiteral("Автосохранение: файлов — %1").arg(saved));
    return saved;
}

bool ApplicationController::saveAs(const QUrl &url)
{
    CodeDocument *doc = m_activeDocument;
    if (!doc) {
        postStatus(QStringLiteral("Нет активного документа"));
        return false;
    }
    const QString local = url.isLocalFile() ? url.toLocalFile() : url.toString();
    if (local.isEmpty())
        return false;
    const QString before = doc->filePath();
    if (!doc->saveAs(local)) {
        postStatus(QStringLiteral("Не удалось сохранить: %1").arg(local));
        return false;
    }
    // Файл переехал: для сервера это другой документ — старый закрываем,
    // новый открываем ровно в тот момент, когда он появился на диске.
    if (doc->filePath() != before) {
        m_lsp->closeDocument(before);
        m_lsp->openDocument(doc->filePath(), doc->contents());
        m_diagnostics->clearFile(before);
        // Новый путь появился на диске — за ним надо следить (filePathChanged
        // мог пройти раньше, чем файл был создан).
        watchDocument(doc);
        ProjectIndex::invalidate(m_projectPath);
    }
    return true;
}

// ----------------------------------------------------------------
// Python: интерпретатор, запуск, тесты, линт/формат
// ----------------------------------------------------------------
void ApplicationController::applyPythonSettings()
{
    const PythonSettings settings = PythonSettings::load();
    m_python->setInterpreter(pythonResolveInterpreter(settings, m_projectPath));
    m_python->setTestArguments(settings.testArguments);
    // pylsp поднимается тем же интерпретатором: если выбор изменился,
    // setSettings увидит другую подпись запуска и перезапустит только python,
    // не задевая clangd с его индексом.
    m_lsp->setSettings(m_lsp->settings());
}

bool ApplicationController::isNodePath(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("js") || suffix == QLatin1String("mjs") ||
           suffix == QLatin1String("cjs");
}

void ApplicationController::runActiveFile()
{
    if (!m_activeDocument || m_activeDocument->filePath().isEmpty()) {
        postStatus(QStringLiteral("Запускать нечего: нет активного файла"));
        return;
    }
    const QString path = m_activeDocument->filePath();
    const QString suffix = QFileInfo(path).suffix().toLower();
    // TypeScript без флагов node не разбирает: запуск был бы потоком чужих
    // синтаксических ошибок вместо ответа на F5 — говорим об этом прямо.
    if (suffix == QLatin1String("ts") || suffix == QLatin1String("mts") ||
        suffix == QLatin1String("cts") || suffix == QLatin1String("tsx")) {
        postStatus(QStringLiteral(
            "TypeScript: node запускает .ts через tsx или node --experimental-strip-types"));
        return;
    }
    // Запускается то, что на диске: несохранённая правка иначе не видна,
    // и человек смотрел бы вывод старой версии.
    if (m_activeDocument->isModified() && !writeDocument(m_activeDocument))
        return;
    if (isNodePath(path)) {
        setActiveRunner(m_node);
        m_node->runFile(path);
        return;
    }
    setActiveRunner(m_python);
    m_python->runFile(path);
}

void ApplicationController::runNodeFile()
{
    if (!m_activeDocument || m_activeDocument->filePath().isEmpty()) {
        postStatus(QStringLiteral("Запускать нечего: нет активного файла"));
        return;
    }
    const QString path = m_activeDocument->filePath();
    if (!isNodePath(path)) {
        postStatus(QStringLiteral("node запускает .js/.mjs/.cjs: %1 не подходит")
                       .arg(QFileInfo(path).fileName()));
        return;
    }
    if (m_activeDocument->isModified() && !writeDocument(m_activeDocument))
        return;
    setActiveRunner(m_node);
    m_node->runFile(path);
}

void ApplicationController::setActiveRunner(QObject *runner)
{
    if (m_activeRunner == runner)
        return;
    m_activeRunner = runner;
    emit activeRunnerChanged();
}

void ApplicationController::stopRun()
{
    // Остановить надо тот, что работает: панель одна на оба раннера, и
    // «Стоп» не должен зависеть от того, какой из них попал в панель.
    m_python->stop();
    m_node->stop();
}

void ApplicationController::runTests(const QString &path)
{
    setActiveRunner(m_python);
    m_python->runTests(path);
}

void ApplicationController::lintActive()
{
    if (!m_activeDocument || m_activeDocument->filePath().isEmpty()) {
        postStatus(QStringLiteral("Линт: нет активного файла"));
        return;
    }
    setActiveRunner(m_python);
    m_python->lint(m_activeDocument->filePath());
}

void ApplicationController::formatActive()
{
    if (!m_activeDocument || m_activeDocument->filePath().isEmpty()) {
        postStatus(QStringLiteral("Формат: нет активного файла"));
        return;
    }
    const QString path = m_activeDocument->filePath();
    // И ruff, и сервер форматируют файл на диске: несохранённый буфер после
    // этого разошёлся бы с диском и следующим Ctrl+S затёр бы форматирование.
    if (m_activeDocument->isModified() && !writeDocument(m_activeDocument))
        return;

    // Python — ruff, как и раньше: он есть везде, где есть интерпретатор, а
    // кнопка панели «Вывод» обещает именно его.
    if (path.endsWith(QLatin1String(".py"))) {
        setActiveRunner(m_python);
        m_python->format(path);
        return;
    }

    // Остальные языки — сервер (textDocument/formatting): своего инструмента
    // для них у нас нет (clangd зовёт clang-format, qmlls — qmllintfmt).
    const QString relative = relativeToProject(path);
    // prepareDocument заодно поднимает сервер и читает файл с диска: правка
    // только что легла, и сервер иначе считал бы координаты по старому тексту.
    if (!m_lsp->prepareDocument(path)) {
        postStatus(QStringLiteral("%1: языкового сервера нет — форматировать нечем").arg(relative));
        return;
    }
    // Сервер ещё не ответил на initialize: признаков его возможностей мы не
    // знаем, и «не умеет» было бы враньём.
    if (m_lsp->serverState(path) == QLatin1String("starting")) {
        postStatus(QStringLiteral("%1: сервер ещё запускается — повторите через пару секунд")
                       .arg(relative));
        return;
    }
    if (!m_lsp->supportsFormatting(path)) {
        postStatus(QStringLiteral("%1: сервер форматирование не объявил").arg(relative));
        return;
    }
    // Правки из редактора уходят серверу с паузой; без этой переотправки
    // сервер посчитал бы файл по старому тексту, и правки легли бы не туда.
    m_lsp->notifyFilesChanged(QStringList{path});

    m_formatPath = path;
    m_formatRange = false;
    m_formatTimer->start();
    postStatus(QStringLiteral("%1: форматируем сервером…").arg(relative));
    m_lsp->requestFormatting(path);
}

void ApplicationController::formatSelection(int fromPosition, int toPosition)
{
    if (!m_activeDocument || m_activeDocument->filePath().isEmpty()) {
        postStatus(QStringLiteral("Формат: нет активного файла"));
        return;
    }
    // Что уйдёт серверу — считает FormatRange: выделение расширяется до целых
    // строк, а конец в нулевой колонке строку под курсором не забирает.
    const FormatRange::Range range =
        FormatRange::fromSelection(m_activeDocument->textDocument(), fromPosition, toPosition);
    // Выделения нет — это та же клавиша без выделения, то есть файл целиком.
    if (!range.valid) {
        formatActive();
        return;
    }

    const QString path = m_activeDocument->filePath();
    const QString relative = relativeToProject(path);
    // ruff знает только файл целиком. Выровнять весь файл вместо выделенного
    // куска — не то, о чём просили, а сказать «сделано» — врать: человек
    // увидел бы чужие правки там, куда не указывал.
    if (path.endsWith(QLatin1String(".py"))) {
        postStatus(
            QStringLiteral("%1: ruff форматирует файл целиком — снимите выделение").arg(relative));
        return;
    }
    // Как и у файла целиком: сервер считает координаты по тому тексту, который
    // видел, а видел он буфер после save — иначе правки легли бы не туда.
    if (m_activeDocument->isModified() && !writeDocument(m_activeDocument))
        return;

    if (!m_lsp->prepareDocument(path)) {
        postStatus(QStringLiteral("%1: языкового сервера нет — форматировать нечем").arg(relative));
        return;
    }
    if (m_lsp->serverState(path) == QLatin1String("starting")) {
        postStatus(QStringLiteral("%1: сервер ещё запускается — повторите через пару секунд")
                       .arg(relative));
        return;
    }
    if (!m_lsp->supportsRangeFormatting(path)) {
        postStatus(QStringLiteral("%1: сервер не форматирует выделение — только файл целиком")
                       .arg(relative));
        return;
    }
    // Правки из редактора уходят серверу с паузой: без этой переотправки
    // сервер посчитал бы выделение по старому тексту.
    m_lsp->notifyFilesChanged(QStringList{path});

    m_formatPath = path;
    m_formatRange = true;
    m_formatTimer->start();
    postStatus(QStringLiteral("%1: форматируем выделение (строки %2–%3)…")
                   .arg(relative)
                   .arg(range.firstLine)
                   .arg(range.lastLine));
    m_lsp->requestRangeFormatting(path, range.startLine, range.startCharacter, range.endLine,
                                  range.endCharacter);
}

void ApplicationController::finishFormatting(const QString &path, const QVariantList &edits,
                                             bool range)
{
    // Этим же сигналом отвечает сервер на любой свой запрос форматирования:
    // ответ по чужому файлу (или от прошлой команды) не наш.
    if (m_formatPath.isEmpty() || path != m_formatPath)
        return;
    // Файл и выделение — разные вопросы, и ответ не взаимозаменяем: правки
    // диапазона, принятые за правки файла (так отвечает агент после своей
    // правки), выровняли бы только кусок и сказали бы «файл отформатирован».
    if (range != m_formatRange)
        return;
    m_formatTimer->stop();
    m_formatPath.clear();
    const bool wasRange = m_formatRange;
    m_formatRange = false;
    const QString relative = relativeToProject(path);

    // null или пустой список — сервер нечего менять: файл уже выровнен.
    if (edits.isEmpty()) {
        postStatus(QStringLiteral("%1: форматировать нечего").arg(relative));
        return;
    }

    // Правки сервера пишутся сразу, без подтверждения — тем же путём, что у
    // быстрых правок и у агента: applyServerEdits проверяет границы проекта и
    // диапазоны и падает целиком, если они пересекаются.
    FileTools::Context context{m_projectPath, QStringLiteral("full"), {}};
    const QVariantList files{
        QVariantMap{{QStringLiteral("path"), relative}, {QStringLiteral("edits"), edits}}};
    const FileTools::Result result = FileTools::applyServerEdits(context, files);
    if (!result.ok) {
        postStatus(
            QStringLiteral("%1: форматирование пропущено — %2").arg(relative, result.output));
        return;
    }

    // Вкладка перечитывает файл сама (наблюдатель и didChange — в
    // reloadAfterServerEdit), иначе буфер и сервер остались бы на старом тексте.
    reloadAfterServerEdit(QStringList{path});
    postStatus(wasRange ? QStringLiteral("%1: выделение отформатировано сервером (правок %2)")
                              .arg(relative)
                              .arg(edits.size())
                        : QStringLiteral("%1: отформатировано сервером (правок %2)")
                              .arg(relative)
                              .arg(edits.size()));
}

void ApplicationController::stopPython()
{
    m_python->stop();
}

QVariantList ApplicationController::pythonInterpreters() const
{
    QVariantList rows;
    const PythonSettings settings = PythonSettings::load();
    const QString current = pythonResolveInterpreter(settings, m_projectPath);
    // Версию здесь не спрашиваем — это запуск процесса на кандидата, а список
    // открывается сразу. Готовые версии берём из последней проверки
    // (checkPythonInterpreters); до неё в подписи только источник и путь.
    QHash<QString, QString> versions;
    for (const QVariant &item : m_pythonChecks) {
        const QVariantMap check = item.toMap();
        versions.insert(check.value(QStringLiteral("path")).toString(),
                        check.value(QStringLiteral("version")).toString());
    }
    for (const PythonInterpreter &entry : ::pythonInterpreters(m_projectPath)) {
        QVariantMap row;
        const QString version = versions.value(entry.path);
        row.insert(QStringLiteral("path"), entry.path);
        row.insert(QStringLiteral("version"), version);
        row.insert(QStringLiteral("source"), entry.source);
        row.insert(QStringLiteral("exists"), entry.exists);
        // Подпись для списка: «3.12.3 · .venv проекта · /путь».
        QStringList parts;
        if (!version.isEmpty())
            parts.append(version);
        parts.append(entry.source);
        parts.append(entry.path);
        row.insert(QStringLiteral("label"), parts.join(QStringLiteral(" · ")));
        row.insert(QStringLiteral("current"), entry.path == current);
        rows.append(row);
    }
    return rows;
}

void ApplicationController::checkPythonInterpreters()
{
    // Два счёта одного и того же ссорились бы за результат: второй отменял бы
    // первый, а его сигнал приходил бы уже на чужой список. Ждём текущий.
    if (m_pythonChecksRunning)
        return;

    // Кого проверять: кандидатов проекта и PATH плюс выбранный вручную путь —
    // его в списке может не быть, а узнать про него хочется тоже.
    QStringList paths;
    for (const PythonInterpreter &entry : ::pythonInterpreters(m_projectPath))
        paths.append(entry.path);
    const QString resolved = pythonResolveInterpreter(PythonSettings::load(), m_projectPath);
    if (!resolved.isEmpty() && !paths.contains(resolved))
        paths.append(resolved);
    if (paths.isEmpty())
        return;

    m_pythonChecksRunning = true;
    emit pythonChecksChanged();

    auto *watcher = new QFutureWatcher<PythonInterpreterCheck>(this);
    connect(watcher, &QFutureWatcher<PythonInterpreterCheck>::finished, this, [this, watcher] {
        const QFuture<PythonInterpreterCheck> future = watcher->future();
        QVariantList rows;
        for (int i = 0; i < future.resultCount(); ++i) {
            const PythonInterpreterCheck check = future.resultAt(i);
            QVariantMap row;
            row.insert(QStringLiteral("path"), check.path);
            row.insert(QStringLiteral("version"), check.version);
            row.insert(QStringLiteral("pylsp"), check.pylsp);
            row.insert(QStringLiteral("pyflakes"), check.pyflakes);
            row.insert(QStringLiteral("pytest"), check.pytest);
            rows.append(row);
        }
        m_pythonChecks = rows;
        m_pythonChecksRunning = false;
        watcher->deleteLater();
        emit pythonChecksChanged();
    });
    // mapped, а не run: кандидаты не ждут друг друга, но пул держит два потока —
    // десяток процессов python разом не нужен ни машине, ни человеку.
    watcher->setFuture(QtConcurrent::mapped(m_pythonCheckPool, paths, [](const QString &path) {
        return pythonCheckInterpreter(path);
    }));
}

QVariantMap ApplicationController::pythonSettings() const
{
    const PythonSettings settings = PythonSettings::load();
    QVariantMap map;
    map.insert(QStringLiteral("interpreter"), settings.interpreter);
    map.insert(QStringLiteral("testArguments"), settings.testArguments);
    map.insert(QStringLiteral("resolved"), pythonResolveInterpreter(settings, m_projectPath));
    map.insert(QStringLiteral("path"), PythonSettings::filePath());
    return map;
}

bool ApplicationController::savePythonSettings(const QVariantMap &values)
{
    PythonSettings settings = PythonSettings::load();
    if (values.contains(QStringLiteral("interpreter")))
        settings.interpreter = values.value(QStringLiteral("interpreter")).toString().trimmed();
    if (values.contains(QStringLiteral("testArguments")))
        settings.testArguments = values.value(QStringLiteral("testArguments")).toString().trimmed();

    QString error;
    if (!settings.save(&error)) {
        postStatus(error);
        return false;
    }
    applyPythonSettings();
    postStatus(QStringLiteral("Python: %1").arg(m_python->interpreter()));
    return true;
}

QString ApplicationController::pythonSettingsPath() const
{
    return PythonSettings::filePath();
}

QVariantMap ApplicationController::editorSettings() const
{
    const EditorSettings settings = EditorSettings::load();
    QVariantMap map;
    map.insert(QStringLiteral("fontSize"), settings.fontSize);
    map.insert(QStringLiteral("wrapLines"), settings.wrapLines);
    map.insert(QStringLiteral("indentWidth"), settings.indentWidth);
    map.insert(QStringLiteral("autoClosingBrackets"), settings.autoClosingBrackets);
    map.insert(QStringLiteral("trimTrailingWhitespace"), settings.trimTrailingWhitespace);
    map.insert(QStringLiteral("insertFinalNewline"), settings.insertFinalNewline);
    map.insert(QStringLiteral("formatOnSave"), settings.formatOnSave);
    map.insert(QStringLiteral("autosaveSeconds"), settings.autosaveSeconds);
    map.insert(QStringLiteral("path"), EditorSettings::filePath());
    return map;
}

bool ApplicationController::saveEditorSettings(const QVariantMap &values)
{
    // Загрузка-правка-запись, как у прочих настроек: незнакомые ключи черновика
    // не затирают то, чего в окне нет.
    EditorSettings settings = EditorSettings::load();
    if (values.contains(QStringLiteral("fontSize")))
        settings.fontSize = values.value(QStringLiteral("fontSize")).toInt();
    if (values.contains(QStringLiteral("wrapLines")))
        settings.wrapLines = values.value(QStringLiteral("wrapLines")).toBool();
    if (values.contains(QStringLiteral("indentWidth")))
        settings.indentWidth = values.value(QStringLiteral("indentWidth")).toInt();
    if (values.contains(QStringLiteral("autoClosingBrackets")))
        settings.autoClosingBrackets = values.value(QStringLiteral("autoClosingBrackets")).toBool();
    if (values.contains(QStringLiteral("trimTrailingWhitespace")))
        settings.trimTrailingWhitespace =
            values.value(QStringLiteral("trimTrailingWhitespace")).toBool();
    if (values.contains(QStringLiteral("insertFinalNewline")))
        settings.insertFinalNewline = values.value(QStringLiteral("insertFinalNewline")).toBool();
    if (values.contains(QStringLiteral("formatOnSave")))
        settings.formatOnSave = values.value(QStringLiteral("formatOnSave")).toBool();
    if (values.contains(QStringLiteral("autosaveSeconds")))
        settings.autosaveSeconds = values.value(QStringLiteral("autosaveSeconds")).toInt();

    QString error;
    if (!settings.save(&error)) {
        postStatus(error);
        return false;
    }
    // Границы — в EditorSettings::save: из окна пришло уже обрезанное.
    const EditorSettings saved = EditorSettings::load();
    emit editorSettingsChanged();
    postStatus(
        QStringLiteral("Редактор: шрифт %1 px, шаг %2").arg(saved.fontSize).arg(saved.indentWidth));
    return true;
}

QString ApplicationController::editorSettingsPath() const
{
    return EditorSettings::filePath();
}

int ApplicationController::zoomEditorFont(int delta)
{
    EditorSettings settings = EditorSettings::load();
    const int before = settings.fontSize;
    // 0 — сброс к значению по умолчанию: так же ведёт себя Ctrl+0 в чужих IDE.
    // Берём его у самой структуры, чтобы умолчание осталось в одном месте.
    settings.fontSize = delta == 0 ? EditorSettings{}.fontSize
                                   : qBound(EditorSettings::kMinFontSize, before + delta,
                                            EditorSettings::kMaxFontSize);
    // Уже на границе (или сброс в тот же размер): файл не трогаем и сигнал не
    // будим — иначе Ctrl+колесо на 9 px переписывало бы ini на каждый щелчок.
    if (settings.fontSize == before)
        return before;

    QString error;
    if (!settings.save(&error)) {
        postStatus(error);
        return before;
    }
    // Значение после записи — из файла: у save свои границы.
    const int saved = EditorSettings::load().fontSize;
    emit editorSettingsChanged();
    postStatus(QStringLiteral("Редактор: шрифт %1 px").arg(saved));
    return saved;
}

void ApplicationController::requestPaletteSymbols(const QString &path)
{
    if (path.isEmpty())
        return;

    // Своя карта — сразу: палитра не должна ждать сервер, чтобы показать
    // символы, а у файла без сервера (Markdown, сервер молчит или его нет)
    // другого источника и нет. Ответ сервера её потом заменит: у него точные
    // границы, виды и detail.
    m_filePalette->applySymbols(localFileSymbols(path), false);

    // prepareDocument и поднимает сервер, и открывает документ: documentSymbol
    // спрашивает открытый документ, а не диск.
    if (!m_lsp->prepareDocument(path) || !m_lsp->supportsDocumentSymbol(path))
        return;
    m_symbolsPath = path;
    m_lsp->requestDocumentSymbol(path);
}

void ApplicationController::requestOutlineSymbols()
{
    if (!m_activeDocument)
        return;
    // Своя карта — сразу и в обоих случаях: островок не должен ждать сервер,
    // а у файла без сервера (Markdown, сервер молчит или не установлен)
    // другого источника и нет.
    refreshFileSymbols();
    const QString path = m_activeDocument->filePath();
    if (path.isEmpty())
        return;
    // prepareDocument и поднимает сервер, и открывает документ.
    if (!m_lsp->prepareDocument(path) || !m_lsp->supportsDocumentSymbol(path))
        return;
    m_symbolsPath = path;
    m_lsp->requestDocumentSymbol(path);
}

void ApplicationController::refreshFileSymbols()
{
    // Путь — первым: смена вкладки снимает прежнюю карту, а та же вкладка
    // оставляет её (иначе крошки мигали бы на каждом сигнале).
    m_fileSymbols->setPath(m_activeDocument ? m_activeDocument->filePath() : QString());
    const QString path = m_fileSymbols->path();
    if (path.isEmpty())
        return;
    m_fileSymbols->applySymbols(path, localFileSymbols(path), false);
}

QVariantList ApplicationController::localFileSymbols(const QString &path) const
{
    // Текст активной вкладки, а не диск: в буфере могут быть несохранённые
    // правки, и карта должна быть от того, что человек видит.
    QString text;
    if (CodeDocument *document = documentByPath(path))
        text = document->contents();
    if (text.isEmpty()) {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly))
            text = QString::fromUtf8(file.readAll());
    }
    if (text.isEmpty())
        return {};

    const Skeleton::Symbols parsed = Skeleton::symbols(QFileInfo(path).suffix(), text, 400);
    if (!parsed.ok)
        return {};

    QVariantList out;
    out.reserve(parsed.items.size());
    for (const Skeleton::Symbol &symbol : parsed.items) {
        // Имя в своей карте — «ChatController::send»: контейнер отделяем, чтобы
        // строка палитры подписывалась так же, как у ответа сервера.
        QString name = symbol.name;
        QString container;
        const qsizetype split = name.lastIndexOf(QStringLiteral("::"));
        if (split > 0) {
            container = name.left(split);
            name = name.mid(split + 2);
        }
        QVariantMap item;
        item.insert(QStringLiteral("name"), name);
        if (!container.isEmpty())
            item.insert(QStringLiteral("container"), container);
        item.insert(QStringLiteral("line"), symbol.startLine);
        // Границы узла дерева разбора и глубина по именам: без них крошки
        // над полосой вкладок и закреплённая строка не знали бы, до какой
        // строки тянется объявление, а островок — на сколько его сдвинуть.
        item.insert(QStringLiteral("endLine"), symbol.endLine);
        item.insert(QStringLiteral("depth"), int(symbol.name.count(QStringLiteral("::"))));
        out.append(item);
    }
    return out;
}

void ApplicationController::loadStartingProject()
{
    // Путь проекта: первый позиционный аргумент, иначе текущий рабочий каталог.
    const QStringList args = QCoreApplication::arguments();
    QString dir;
    for (int i = 1; i < args.size(); ++i) {
        if (!args.at(i).startsWith(QLatin1Char('-')) && QFileInfo(args.at(i)).isDir()) {
            dir = args.at(i);
            break;
        }
    }
    if (dir.isEmpty())
        dir = QDir::currentPath();

    if (QFileInfo(dir).isDir())
        setProjectPath(QFileInfo(dir).absoluteFilePath());
}