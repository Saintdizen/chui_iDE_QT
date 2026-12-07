#include "app/ApplicationController.h"
#include "ai/ProjectIndex.h"
#include "document/CodeDocument.h"
#include "editor/CppHighlighter.h"
#include "lsp/LspManager.h"
#include "lsp/LspSettings.h"
#include "project/FileTreeModel.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextDocument>

ApplicationController::ApplicationController(QObject *parent)
    : QObject(parent)
    , m_fileTree(new FileTreeModel(this))
    , m_projectSearch(new ProjectSearchModel(this))
    , m_lsp(new LspManager(this))
    , m_diagnostics(new DiagnosticsModel(this))
    , m_documents(new DocumentModel(this))
    , m_fileWatcher(new QFileSystemWatcher(this))
{
    // Файлы открытых вкладок: изменение снаружи (git checkout, генератор,
    // другой редактор) должно доехать до буфера, а не ждать переоткрытия.
    connect(m_fileWatcher, &QFileSystemWatcher::fileChanged, this,
            &ApplicationController::onWatchedFileChanged);
    connect(m_fileTree, &FileTreeModel::fileActivated, this, [this](const QString &path) {
        openPath(path);
    });
    connect(m_fileTree, &FileTreeModel::rootPathChanged, this, [this]() {
        // Панель поиска смотрит в тот же корень, что и дерево: путь живёт в
        // контроллере, а модель результатов получает его здесь — тогда смена
        // проекта не оставляет в панели совпадения прежнего.
        if (m_projectSearch)
            m_projectSearch->setRootPath(m_projectPath);
        emit projectPathChanged();
    });
    connect(m_documents, &DocumentModel::countChanged, this, &ApplicationController::tabsChanged);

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
            [this](const QString &path, int line, int character,
                   const QVariantList &locations) {
                Q_UNUSED(line)
                Q_UNUSED(character)
                if (!m_activeDocument || m_activeDocument->filePath() != path
                    || locations.isEmpty()) {
                    return;
                }
                // Целей может быть несколько (объявление и определение,
                // перегрузки): идём к первой — это та, что в самом ответе.
                const QVariantMap target = locations.first().toMap();
                const QString targetPath = target.value(QStringLiteral("path")).toString();
                if (targetPath.isEmpty())
                    return;
                emit definitionTarget(targetPath,
                                      target.value(QStringLiteral("line")).toInt());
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
    connect(m_lsp, &LspManager::statusChanged, this, [this](const QString &text) {
        postStatus(text);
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
    connect(document, &CodeDocument::saved, this, [this, document]() {
        m_lsp->saveDocument(document->filePath());
    });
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
            // Пустая программа — «искать по реестру»: тогда проверяем список.
            candidates = server.program.isEmpty() ? defaults.programs
                                                  : QStringList{server.program};
            break;
        }
        bool found = false;
        for (const QString &candidate : std::as_const(candidates))
            found = found || lspProgramAvailable(candidate);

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
            postStatus(QStringLiteral("LSP %1: initializationOptions — не JSON")
                           .arg(server.language));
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

QVariantMap ApplicationController::replacePreview(const QString &needle,
                                                  const QString &replacement,
                                                  bool caseSensitive, bool wholeWord,
                                                  bool regex, const QString &onlyPath) const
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
        answer.insert(QStringLiteral("skipped"),
                      QStringList{QStringLiteral("битый шаблон: %1")
                                      .arg(QRegularExpression(needle).errorString())});
        answer.insert(QStringLiteral("files"), 0);
        answer.insert(QStringLiteral("total"), 0);
        return answer;
    }

    // Файлы — из текущего результата поиска, а не обход проекта заново:
    // человек видит список до замены и точно знает, что попадает под неё.
    const ProjectReplace::Plan plan =
        ProjectReplace::plan(m_projectPath, replaceScope(onlyPath), needle,
                             replacement, options, dirtyPaths());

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

QVariantMap ApplicationController::replaceInFound(const QString &needle,
                                                  const QString &replacement,
                                                  bool caseSensitive, bool wholeWord,
                                                  bool regex, const QString &onlyPath)
{
    QVariantMap answer;
    if (!m_projectSearch || needle.isEmpty())
        return answer;

    ProjectReplace::Options options;
    options.caseSensitive = caseSensitive;
    options.wholeWord = wholeWord;
    options.regex = regex;

    const ProjectReplace::Plan plan =
        ProjectReplace::plan(m_projectPath, replaceScope(onlyPath), needle,
                             replacement, options, dirtyPaths());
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
        summary = QStringLiteral("заменено %1 в %2 файлах")
                      .arg(report.replaced)
                      .arg(report.files);
    if (!report.failed.isEmpty()) {
        summary += QStringLiteral(" · не вышло: %1")
                       .arg(report.failed.join(QStringLiteral("; ")));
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
        summary += QStringLiteral(" · не тронуто: %1")
                       .arg(report.skipped.join(QStringLiteral("; ")));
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
    // Корень — и для языковых серверов (rootUri), и для путей в диагностике.
    m_lsp->setProjectRoot(abs);
    m_diagnostics->setRootPath(abs);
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
