// Языковые серверы: навигация, ссылки, просмотр определения, символы файла.
//
// Часть класса ApplicationController: класс один, разложен по файлам по темам
// (тот же приём, что у ChatController) — объявления по-прежнему в
// ApplicationController.h.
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
