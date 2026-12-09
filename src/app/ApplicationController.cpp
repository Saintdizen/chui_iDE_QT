#include "app/ApplicationController.h"
#include "ai/FileTools.h"
#include "ai/ProjectIndex.h"
#include "document/CodeDocument.h"
#include "editor/CppHighlighter.h"
#include "editor/EditorSettings.h"
#include "lsp/LspManager.h"
#include "lsp/LspSettings.h"
#include "project/FileTreeModel.h"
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

ApplicationController::ApplicationController(QObject *parent)
    : QObject(parent), m_fileTree(new FileTreeModel(this)), m_python(new PythonRunner(this)),
      m_node(new NodeRunner(this)), m_projectSearch(new ProjectSearchModel(this)),
      m_lsp(new LspManager(this)),
      m_diagnostics(new DiagnosticsModel(this)), m_documents(new DocumentModel(this)),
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
    connect(m_fileTree, &FileTreeModel::rootPathChanged, this, [this]() {
        // Панель поиска смотрит в тот же корень, что и дерево: путь живёт в
        // контроллере, а модель результатов получает его здесь — тогда смена
        // проекта не оставляет в панели совпадения прежнего.
        if (m_projectSearch)
            m_projectSearch->setRootPath(m_projectPath);
        emit projectPathChanged();
    });
    connect(m_documents, &DocumentModel::countChanged, this, &ApplicationController::tabsChanged);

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
    // Наведение и переход к определению — только по активной вкладке: ответ по
    // другому файлу всплывал бы над чужим текстом.
    connect(m_lsp, &LspManager::hover, this,
            [this](const QString &path, int line, int character, const QString &text) {
                if (m_activeDocument && m_activeDocument->filePath() == path)
                    emit hoverInfo(text, line, character);
            });
    connect(m_lsp, &LspManager::definition, this,
            [this](const QString &path, int line, int character, const QVariantList &locations) {
                Q_UNUSED(line)
                Q_UNUSED(character)
                if (!m_activeDocument || m_activeDocument->filePath() != path ||
                    locations.isEmpty()) {
                    return;
                }
                // Целей может быть несколько (объявление и определение,
                // перегрузки): идём к первой — это та, что в самом ответе.
                const QVariantMap target = locations.first().toMap();
                const QString targetPath = target.value(QStringLiteral("path")).toString();
                if (targetPath.isEmpty())
                    return;
                emit definitionTarget(targetPath, target.value(QStringLiteral("line")).toInt());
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
    // Форматирование всего файла: ответ приходит сигналом, а молчание сервера
    // обрывается сторожем — иначе команда осталась бы «в работе» навсегда.
    connect(m_lsp, &LspManager::formatting, this, &ApplicationController::finishFormatting);
    m_formatTimer = new QTimer(this);
    m_formatTimer->setSingleShot(true);
    m_formatTimer->setInterval(kFormatTimeoutMs);
    connect(m_formatTimer, &QTimer::timeout, this, [this]() {
        if (m_formatPath.isEmpty())
            return;
        const QString relative = relativeToProject(m_formatPath);
        m_formatPath.clear();
        postStatus(QStringLiteral("%1: сервер не ответил на форматирование").arg(relative));
    });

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
    m_lsp->requestDefinition(at.value(QStringLiteral("path")).toString(),
                             at.value(QStringLiteral("line")).toInt(),
                             at.value(QStringLiteral("character")).toInt());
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
    // Прежний ответ к новой строке не относится: меню могло остаться открытым,
    // а список — от прошлого клика.
    m_codeActions.clear();
    m_codeActionsNote.clear();
    m_codeActionPath.clear();
    m_codeActionLine = 0;
    m_codeActionCharacter = 0;

    const QVariantMap info = m_diagnostics ? m_diagnostics->rowInfo(row) : QVariantMap();
    const QString path = info.value(QStringLiteral("path")).toString();
    if (path.isEmpty()) {
        m_codeActionsNote = QStringLiteral("строка проблем пропала: список обновился");
        emit codeActionsChanged();
        return;
    }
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

    const int line = info.value(QStringLiteral("line")).toInt();
    const int character = info.value(QStringLiteral("column")).toInt();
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

void ApplicationController::setActiveIndexInternal(int index)
{
    if (index < 0 || index >= m_documents->count())
        return;
    CodeDocument *doc = m_documents->documentAt(index);
    if (m_activeDocument == doc)
        return;
    m_activeDocument = doc;
    m_activeIndex = index;
    m_documents->setActiveIndex(index);

    emit activeDocumentChanged();
    emit activeIndexChanged();
}

void ApplicationController::openFile(const QUrl &url)
{
    if (!url.isValid())
        return;
    openPath(url.isLocalFile() ? url.toLocalFile() : url.toString());
}

void ApplicationController::openPath(const QString &path)
{
    const QString abs = QFileInfo(path).absoluteFilePath();

    for (int i = 0; i < m_documents->count(); ++i) {
        CodeDocument *doc = m_documents->documentAt(i);
        if (doc && doc->filePath() == abs) {
            setActiveIndexInternal(i);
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
        return;
    }

    m_ownedDocuments.append(doc);
    const int index = m_documents->append(doc);
    connect(doc, &CodeDocument::saved, this, [this, doc]() {
        postStatus(QStringLiteral("Сохранено: %1").arg(doc->filePath()));
        // QSaveFile пишет через переименование, а наблюдатель перестаёт следить
        // за переименованным файлом — возвращаем путь под наблюдение.
        watchDocument(doc);
    });
    // Путь меняется при «Сохранить как…»: наблюдение идёт за новым.
    connect(doc, &CodeDocument::filePathChanged, this, [this, doc]() { watchDocument(doc); });
    // Языковой сервер узнаёт о файле только сейчас: до этого документа нет.
    attachLsp(doc);
    watchDocument(doc);

    emit documentAdded(index);
    setActiveIndexInternal(index);
    postStatus(QStringLiteral("Открыт: %1").arg(abs));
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
    if (!doc->save()) {
        postStatus(QStringLiteral("Не удалось сохранить: %1").arg(doc->filePath()));
        return false;
    }
    // QSaveFile пишет через переименование: наблюдатель мог потерять файл.
    watchDocument(doc);
    return true;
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
    return suffix == QLatin1String("js") || suffix == QLatin1String("mjs")
           || suffix == QLatin1String("cjs");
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
    if (suffix == QLatin1String("ts") || suffix == QLatin1String("mts")
        || suffix == QLatin1String("cts") || suffix == QLatin1String("tsx")) {
        postStatus(QStringLiteral("TypeScript: node запускает .ts через tsx или node --experimental-strip-types"));
        return;
    }
    // Запускается то, что на диске: несохранённая правка иначе не видна,
    // и человек смотрел бы вывод старой версии.
    if (m_activeDocument->isModified() && !save())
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
    if (m_activeDocument->isModified() && !save())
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
    if (m_activeDocument->isModified() && !save())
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
    m_formatTimer->start();
    postStatus(QStringLiteral("%1: форматируем сервером…").arg(relative));
    m_lsp->requestFormatting(path);
}

void ApplicationController::finishFormatting(const QString &path, const QVariantList &edits)
{
    // Этим же сигналом отвечает сервер на любой свой запрос форматирования:
    // ответ по чужому файлу (или от прошлой команды) не наш.
    if (m_formatPath.isEmpty() || path != m_formatPath)
        return;
    m_formatTimer->stop();
    m_formatPath.clear();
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
    const QVariantList files{QVariantMap{{QStringLiteral("path"), relative},
                                          {QStringLiteral("edits"), edits}}};
    const FileTools::Result result = FileTools::applyServerEdits(context, files);
    if (!result.ok) {
        postStatus(
            QStringLiteral("%1: форматирование пропущено — %2").arg(relative, result.output));
        return;
    }

    // Вкладка перечитывает файл сама (наблюдатель и didChange — в
    // reloadAfterServerEdit), иначе буфер и сервер остались бы на старом тексте.
    reloadAfterServerEdit(QStringList{path});
    postStatus(QStringLiteral("%1: отформатировано сервером (правок %2)")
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
    connect(watcher, &QFutureWatcher<PythonInterpreterCheck>::finished, this,
            [this, watcher] {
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
    watcher->setFuture(
        QtConcurrent::mapped(m_pythonCheckPool, paths,
                             [](const QString &path) { return pythonCheckInterpreter(path); }));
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

    QString error;
    if (!settings.save(&error)) {
        postStatus(error);
        return false;
    }
    // Границы — в EditorSettings::save: из окна пришло уже обрезанное.
    const EditorSettings saved = EditorSettings::load();
    emit editorSettingsChanged();
    postStatus(QStringLiteral("Редактор: шрифт %1 px, шаг %2")
                   .arg(saved.fontSize)
                   .arg(saved.indentWidth));
    return true;
}

QString ApplicationController::editorSettingsPath() const
{
    return EditorSettings::filePath();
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
