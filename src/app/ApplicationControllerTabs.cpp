// Вкладки, документы и файлы: открытие, закрытие, сохранение, наблюдение за файлом.
//
// Часть класса ApplicationController: класс один, разложен по файлам по темам
// (тот же приём, что у ChatController) — объявления по-прежнему в
// ApplicationController.h.
#include "app/ApplicationController.h"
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

bool ApplicationController::save()
{
    CodeDocument *doc = m_activeDocument;
    if (!doc) {
        postStatus(QStringLiteral("Нет активного документа"));
        return false;
    }
    if (m_multiBuffer && doc == m_multiBuffer->document()) {
        // Буфер правок — вкладка без файла: Ctrl+S раскладывает его строки по
        // настоящим файлам, а не пишет один файл. Открытые вкладки, сервер и
        // индекс узнают о записи тем же reloadAfterServerEdit, что у правок
        // языкового сервера.
        QStringList written;
        const QString error = m_multiBuffer->save(&written);
        if (!written.isEmpty())
            reloadAfterServerEdit(written);
        postStatus(error.isEmpty() ? m_multiBuffer->note() : error);
        return error.isEmpty();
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
// Local History (TASKS.md): перед обычным сохранением то, что лежит на диске
// сейчас, уходит в тот же стек FileHistory, что у правок агента — один
// механизм на два дела. Снимок — страховка, а не условие записи: его отказ
// (файл больше потолка, путь вне проекта) запись не отменяет.
void ApplicationController::recordLocalHistory(CodeDocument *document)
{
    if (!document || document->filePath().isEmpty() || m_projectPath.isEmpty())
        return;
    if (!QFileInfo::exists(document->filePath()))
        return;
    QFile disk(document->filePath());
    if (!disk.open(QIODevice::ReadOnly))
        return;
    // Повторное сохранение без правок версий не плодит: recordSave сам
    // сверяет байты с верхним слоем и возвращает его id.
    FileHistory::recordSave(m_projectPath, document->filePath(), disk.readAll());
}

bool ApplicationController::writeDocument(CodeDocument *document)
{
    if (!document)
        return false;
    recordLocalHistory(document);
    if (!document->save()) {
        postStatus(QStringLiteral("Не удалось сохранить: %1").arg(document->filePath()));
        return false;
    }
    // QSaveFile пишет через переименование: наблюдатель мог потерять файл.
    watchDocument(document);
    return true;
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
        // Автосохранение — то же сохранение, только без Ctrl+S: версия «как
        // было» тоже уходит в историю (без повторов — recordSave сверяет).
        recordLocalHistory(doc);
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

int ApplicationController::autosaveEvent(const QString &event)
{
    // Политика — в EditorSettings::autosaveOn: одно место и для таймера, и для
    // потери фокуса редактором, и для ухода из окна.
    if (!EditorSettings::load().autosaveOn(event))
        return 0;
    return autosaveModified();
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
    // «Сохранить как…» поверх существующего файла — тоже версия «как было»
    // для того файла, куда пишем: его старое содержимое уходит в историю.
    if (QFileInfo::exists(local) && !m_projectPath.isEmpty()) {
        QFile disk(local);
        if (disk.open(QIODevice::ReadOnly))
            FileHistory::recordSave(m_projectPath, local, disk.readAll());
    }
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
