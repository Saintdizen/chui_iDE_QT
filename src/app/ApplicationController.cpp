// Ядро контроллера: конструктор, состояние проекта, статусная строка.
//
// Часть класса ApplicationController: класс один, разложен по файлам по темам
// (тот же приём, что у ChatController) — объявления по-прежнему в
// ApplicationController.h.
#include "app/ApplicationController.h"
#include "app/FormatWaits.h"
#include "ai/ProjectIndex.h"
#include "ai/Skeleton.h"
#include "app/OutputLinks.h"
#include "app/RecentProjects.h"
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

// Как часто пишется снимок сессии. Двадцать секунд — плата за падение окна
// в размере набранного за этот отрезок; чаще — лишние записи на диск на
// каждую правку в буфере.
constexpr int kSessionSnapshotMs = 20000;

ApplicationController::ApplicationController(QObject *parent)
    : QObject(parent), m_fileTree(new FileTreeModel(this)), m_python(new PythonRunner(this)),
      m_node(new NodeRunner(this)), m_projectSearch(new ProjectSearchModel(this)),
      m_paletteSearch(new ProjectSearchModel(this)), m_filePalette(new FilePaletteModel(this)),
      m_recent(new RecentFilesModel(this)), m_diskDiff(new DiskDiffModel(this)),
      m_editReview(new EditReviewModel(this)), m_multiBuffer(new MultiBufferModel(this)),
      m_history(new LocalHistoryModel(this)), m_ghostText(new GhostTextClient(this)),
      m_lsp(new LspManager(this)), m_diagnostics(new DiagnosticsModel(this)),
      m_diagnosticGroups(new DiagnosticsGroupsModel(m_diagnostics, this)),
      m_fileSymbols(new FileSymbolsModel(this)), m_references(new ReferencesModel(this)),
      m_peek(new DefinitionPeekModel(this)), m_documents(new DocumentModel(this)),
      m_fileWatcher(new QFileSystemWatcher(this))
{
    // Пока ничего не запускали, панель «Вывод» показывает Python: она же и
    // раньше была его панелью, и подсказка в ней — про pytest и ruff.
    m_activeRunner = m_python;
    // Недавние проекты — из файла, а не по факту открытия: меню «Проект»
    // показывает историю сразу, ещё до первого setProjectPath.
    m_recentProjects = RecentProjects::load();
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

// Путь от корня проекта — так его видно и в панели, и в статусбаре.
QString ApplicationController::relativeToProject(const QString &path) const
{
    if (m_projectPath.isEmpty())
        return path;
    return QDir(m_projectPath).relativeFilePath(path);
}

ApplicationController::~ApplicationController() = default;

QVariantMap ApplicationController::outputLinkAt(const QString &text, int position) const
{
    // Ссылка под курсором — в том же виде, что и у терминала: карту строит
    // OutputLinks, чтобы подсказка и переход в панели и в терминале совпадали.
    return OutputLinks::toMap(OutputLinks::at(text, position), m_projectPath);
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
    // Смена корня — это и есть «открыли проект»: история пополняется одним
    // путём и из argv, и из меню, и из строки недавних.
    rememberProject(abs);
}

void ApplicationController::closeProject()
{
    if (m_projectPath.isEmpty())
        return;
    const QString previous = m_projectPath;
    // Пустая строка — это «проекта нет», а не текущий каталог процесса:
    // QDir("").absolutePath() вернул бы именно его, поэтому ни setProjectPath,
    // ни дерево сюда этот путь не подставляют.
    m_projectPath.clear();
    // Дерево без корня: заодно rootPathChanged переставит корень панели поиска
    // и палитры и сообщит QML, что projectPath сменился.
    m_fileTree->setRootPath(QString());
    // Индекс прежнего корня больше не нужен: иначе поиск отвечал бы по старому
    // дереву. Наблюдатель снимается там же, где и ставился — в ProjectIndex.
    ProjectIndex::invalidate(previous);
    m_python->setProjectRoot(QString());
    m_node->setProjectRoot(QString());
    m_lsp->setProjectRoot(QString());
    m_diagnostics->setRootPath(QString());
    // Только после сброса корня: иначе pylsp узнает про venv прежнего проекта.
    applyPythonSettings();
    // Вкладки не закрываются: «Закрыть проект» — не «Закрыть файлы», и
    // несохранённое терять нельзя. Файлы вне корня редактор и так открывает.
    // В историю недавних путь не добавляется — он там уже был.
    postStatus(QStringLiteral("Проект закрыт: %1").arg(previous));
    // Закрыли проект — не «пустая IDE», а выбор проекта: окно показывает
    // main.cpp, там же, где оно показывается на запуске.
    emit startScreenRequested();
}

void ApplicationController::rememberProject(const QString &root)
{
    const QStringList next = RecentProjects::touch(m_recentProjects, root);
    if (next == m_recentProjects)
        return;

    QString error;
    if (!RecentProjects::save(next, &error))
        postStatus(error);

    m_recentProjects = next;
    emit recentProjectsChanged();
}

bool ApplicationController::openProject(const QString &path)
{
    const QFileInfo info(path);
    // Пустой путь — это QDir("").absolutePath(), то есть текущий каталог
    // процесса: молча открывать его вместо ошибки нельзя.
    if (path.isEmpty() || !info.isDir()) {
        postStatus(QStringLiteral("Проект не открыт — папки нет: %1")
                       .arg(path.isEmpty() ? QStringLiteral("(пустой путь)") : path));
        return false;
    }

    setProjectPath(info.absoluteFilePath());
    return true;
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

void ApplicationController::loadStartingProject()
{
    // Путь проекта: первый позиционный аргумент. Текущий каталог подставлять
    // больше нельзя: без аргумента проект выбирается в стартовом окне
    // (StartWindow.qml), а подставленный cwd попадал бы в историю и открывал
    // чужой корень. Путь из стартового окна ставит main.cpp своим
    // setProjectPath — как и путь из аргумента.
    const QStringList args = QCoreApplication::arguments();
    QString dir;
    for (int i = 1; i < args.size(); ++i) {
        if (!args.at(i).startsWith(QLatin1Char('-')) && QFileInfo(args.at(i)).isDir()) {
            dir = args.at(i);
            break;
        }
    }

    if (!dir.isEmpty() && QFileInfo(dir).isDir())
        setProjectPath(QFileInfo(dir).absoluteFilePath());
}
