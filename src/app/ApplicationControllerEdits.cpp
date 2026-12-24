// Правки сервера: быстрые правки, форматирование и замена по проекту.
//
// Часть класса ApplicationController: класс один, разложен по файлам по темам
// (тот же приём, что у ChatController) — объявления по-прежнему в
// ApplicationController.h.
#include "app/ApplicationController.h"
#include "app/FormatWaits.h"
#include "ai/FileHistory.h"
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
    if (regex) {
        const QRegularExpression compiled(needle);
        if (!compiled.isValid()) {
            answer.insert(QStringLiteral("rows"), QVariantList());
            answer.insert(
                QStringLiteral("skipped"),
                QStringList{QStringLiteral("битый шаблон: %1").arg(compiled.errorString())});
            answer.insert(QStringLiteral("files"), 0);
            answer.insert(QStringLiteral("total"), 0);
            return answer;
        }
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

// Правка агента в самом редакторе (TASKS.md, «Дорого»): обзор открывается по
// тому же снимку FileHistory, что помнит карточка ленты, и только для открытой
// вкладки — «не уходя из файла». Файл, который агент правит, но который не
// открыт, не трогаем: открывать вкладку ради обзора было бы решением за
// человека, а карточка шага в ленте у него и так есть.
void ApplicationController::openAgentReview(const QString &relativePath, const QString &snapshot)
{
    if (relativePath.isEmpty() || snapshot.isEmpty() || m_projectPath.isEmpty() || !m_editReview)
        return;
    const QString absolute = QDir(m_projectPath).absoluteFilePath(relativePath);
    CodeDocument *document = nullptr;
    for (int i = 0; i < m_documents->count(); ++i) {
        CodeDocument *candidate = m_documents->documentAt(i);
        if (candidate && candidate->filePath() == absolute) {
            document = candidate;
            break;
        }
    }
    if (!document)
        return;

    bool absent = false;
    QString error;
    const QString before = FileHistory::preview(m_projectPath, relativePath, snapshot, &absent, &error);
    if (!error.isEmpty()) {
        // Снимка нет (его уже израсходовали откатом): обзор открывать не на чем.
        m_editReview->clear();
        postStatus(error);
        return;
    }
    m_editReview->openFor(document, relativePath, before);
    // Показываем ту вкладку, которую правили: иначе подсветка легла бы на
    // документ, которого не видно.
    const int index = m_documents->indexOfDocument(document);
    if (index >= 0 && index != m_documents->activeIndex())
        setActiveIndex(index);
    postStatus(m_editReview->note());
    }

    // «История файла» (TASKS.md, Local History): версии активного файла по времени.
    // Снимки — тот же FileHistory, что у отката правок агента: правки агента и
    // сохранения из редактора лежат в одном стеке файла. Модель решает, что
    // показать (нет вкладки, нет версий) — она же говорит это словами в окне.
    void ApplicationController::openHistory()
    {
        if (!m_history)
            return;
        if (!m_activeDocument) {
            m_history->clear();
            return;
        }
        m_history->open(m_projectPath, m_activeDocument->filePath());
    }

    QString ApplicationController::restoreHistoryVersion()
    {
        if (!m_history)
            return QStringLiteral("история файла не готова");
        const QString relative = m_history->relativePath();
        const QString id = m_history->selectedId();
        if (relative.isEmpty() || id.isEmpty()) {
            postStatus(QStringLiteral("История файла: версия не выбрана"));
            return QStringLiteral("версия не выбрана");
        }
        // Несохранённые правки вкладки восстановление не затирает: сначала их
        // надо сохранить (тогда они сами попадут в историю) или перечитать файл.
        CodeDocument *document = documentByPath(m_history->path());
        if (document && document->isModified()) {
            const QString why = QStringLiteral(
                "во вкладке есть несохранённые правки: сохраните их или перечитайте файл с диска");
            postStatus(QStringLiteral("%1: %2").arg(QFileInfo(m_history->path()).fileName(), why));
            return why;
        }

        QString absolute;
        QString sha1;
        // Отпечаток диска — тот, что человек видел, когда открывал окно: файл,
        // изменённый после этого, не затирается (та же сверка, что у отката агента).
        const QString error = FileHistory::restoreVersion(m_history->root(), relative, id,
                                                          m_history->diskSha1(), &absolute, &sha1);
        if (!error.isEmpty()) {
            postStatus(error);
            return error;
        }
        if (!absolute.isEmpty()) {
            // Вкладка, сервер и индекс узнают о записи тем же путём, что после
            // правки языкового сервера: иначе буфер остался бы со старым текстом.
            reloadAfterServerEdit(QStringList{absolute});
        }
        m_history->refresh();
        postStatus(
            QStringLiteral("%1 возвращён к версии из истории")
                .arg(QFileInfo(absolute.isEmpty() ? m_history->path() : absolute).fileName()));
        return {};
    }

    // Буфер правок (TASKS.md, «Дорого»): результаты поиска и «Проблем» одним
    // правимым буфером, а не панелью и диалогом замены. Вкладка одна на всё окно:
    // повторная сборка переписывает её содержимое, а не заводит вторую.
    void ApplicationController::openSearchMultiBuffer()
    {
    if (!m_multiBuffer || !m_projectSearch)
        return;
    QVector<MultiBufferModel::Hit> hits;
    for (int row = 0; row < m_projectSearch->count(); ++row) {
        const QVariantMap info = m_projectSearch->rowInfo(row);
        const QString path = info.value(QStringLiteral("path")).toString();
        const int line = info.value(QStringLiteral("line")).toInt();
        if (path.isEmpty() || line <= 0)
            continue;
        hits.append(MultiBufferModel::Hit{path, line});
    }
    if (hits.isEmpty()) {
        postStatus(QStringLiteral("Поиск пуст — в буфер нечего собрать"));
        return;
    }
    const QString query = m_projectSearch->query().trimmed();
    m_multiBuffer->open(m_projectPath,
                        query.isEmpty() ? QStringLiteral("Поиск")
                                        : QStringLiteral("Поиск: %1").arg(query),
                        hits);
    activateMultiBuffer();
    postStatus(m_multiBuffer->note());
    }

    void ApplicationController::openDiagnosticsMultiBuffer()
    {
    if (!m_multiBuffer || !m_diagnostics)
        return;
    QVector<MultiBufferModel::Hit> hits;
    const QVariantList all = m_diagnostics->allDiagnostics();
    for (const QVariant &entry : all) {
        const QVariantMap info = entry.toMap();
        const QString path = info.value(QStringLiteral("path")).toString();
        const int line = info.value(QStringLiteral("line")).toInt();
        if (path.isEmpty())
            continue;
        // У диагностики строка с нуля (LSP), а буфер живёт строками с единицы.
        hits.append(MultiBufferModel::Hit{path, line + 1});
    }
    if (hits.isEmpty()) {
        postStatus(QStringLiteral("Проблем нет — в буфер нечего собрать"));
        return;
    }
    m_multiBuffer->open(m_projectPath, QStringLiteral("Проблемы: %1").arg(hits.size()), hits);
    activateMultiBuffer();
    postStatus(m_multiBuffer->note());
    }

    void ApplicationController::activateMultiBuffer()
    {
    if (!m_multiBuffer || !m_multiBuffer->active())
        return;
    CodeDocument *document = m_multiBuffer->document();
    if (!document)
        return;
    int index = m_documents->indexOfDocument(document);
    if (index < 0)
        index = adoptDocument(document);
    if (index >= 0 && index != m_documents->activeIndex())
        setActiveIndex(index);
    }