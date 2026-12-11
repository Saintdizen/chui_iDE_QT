#pragma once

#include "lsp/LspClient.h"
#include "lsp/LspSettings.h"

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVector>

class QTimer;

// LspManager — реестр серверов, их запуск и жизненный цикл.
//
// Клиент (LspClient) знает протокол, но не знает, что в проекте открывают
// разные файлы; здесь решается: по расширению выбрать язык, найти программу
// сервера в PATH, поднять его один раз на язык и дальше только гонять
// didOpen/didChange/didClose. Сервера, которого нет в системе, просто нет:
// ни ошибки, ни модального окна — в лог одна строка.
//
// Правки уходят с паузой (kUpdateDelayMs): сервер разбирает документ целиком,
// и на каждый символ это была бы лишняя нагрузка. За паузу правки копятся и
// уходят одним didChange — диапазонами, если сервер просит инкрементальную
// синхронизацию, иначе итоговым текстом. Семантические токены запрашиваются
// после того же изменения, что и didChange.
class LspManager : public QObject
{
    Q_OBJECT

public:
    explicit LspManager(QObject *parent = nullptr);
    ~LspManager() override;

    // Корень проекта: rootUri для серверов. Смена корня останавливает всё —
    // серверы держат индексы именно того дерева, с которым запускались.
    void setProjectRoot(const QString &path);
    QString projectRoot() const { return m_root; }

    // Документы. Путь — локальный файл; язык определяется по расширению.
    void openDocument(const QString &path, const QString &text);
    // Полная замена содержимого: перечитывание файла, «Сохранить как».
    void updateDocument(const QString &path, const QString &text);
    // Правка из редактора: position/removed — в UTF-16 (как у QString),
    // inserted — что встало на место удалённого. Позиции — в координатах
    // документа на момент правки, то есть так, как их ждёт LSP.
    void updateDocument(const QString &path, int position, int removed, const QString &inserted);
    void closeDocument(const QString &path);
    void saveDocument(const QString &path);
    // Файлы изменились мимо редактора (правка агента, rename, formatting):
    // сервер обязан узнать о новом тексте. Открытые у нас документы получают
    // полную замену (didChange), остальные — workspace/didChangeWatchedFiles.
    // Без этого диагностика в панели остаётся от старого содержимого, пока
    // сервер не перезапустят.
    void notifyFilesChanged(const QStringList &paths);

    // Файл, которого у сервера нет (его не открывал редактор): прочитать с
    // диска и отправить didOpen. true — документ теперь известен серверу или
    // будет отправлен сразу после initialize; false — языка без сервера нет,
    // сервер не поднялся или файл не читается. Без этого запросы к
    // неоткрытому файлу молчат, и «нет результата» неотличимо от «не
    // спросили» (см. requestHover ниже).
    bool prepareDocument(const QString &path);
    // Возможности сервера для файла. false и тогда, когда сервера нет вовсе:
    // по этому ответу агент выбирает инструмент (find_references против
    // search_text), поэтому «не знаю» здесь говорить некому.
    bool supportsReferences(const QString &path);
    // Иерархия вызовов: умеет ли сервер готовить символ и искать вызовы в обе
    // стороны. Признаки отдельные: сервер вправе уметь prepareCallHierarchy и не
    // уметь incomingCalls/outgoingCalls (тогда это направление честно недоступно).
    bool supportsCallHierarchy(const QString &path);
    bool supportsIncomingCalls(const QString &path);
    bool supportsOutgoingCalls(const QString &path);
    // Готовность сервера для файла: ready | starting | none. Агенту нужно
    // отличать «ещё поднимается» (вызов стоит повторить) от «сервера нет»
    // (идти в search_text): supportsReferences на оба ответит false.
    QString serverState(const QString &path) const;
    // Только диагностика по запросу (3.17): push-диагностику сервер шлёт сам,
    // без объявления (так делает qmlls), и она приходит сигналом выше.
    bool supportsPullDiagnostics(const QString &path);
    // Спросить диагностику по файлу сейчас, не дожидаясь push (clangd 3.17
    // присылает её только по запросу). Ответ — тем же сигналом diagnostics(),
    // что и push: модель панели и волны в редакторе одни и те же.
    void requestDiagnostics(const QString &path);
    // Открытые у сервера документы (абсолютные пути): агенту нужно знать, по
    // каким файлам спрашивать диагностику, не гадая о содержимом проекта.
    QStringList openDocuments() const;

    // Вопросы к серверу про место в файле: наведение и переход к определению.
    // Позиция — LSP: строка и колонка с нуля. Ответ — сигналом; если сервер
    // для языка не поднят, ответа не будет вовсе.
    void requestHover(const QString &path, int line, int character);
    void requestDefinition(const QString &path, int line, int character);
    // Куда ведёт реализация символа (Ctrl+F12) и его тип (Ctrl+Alt+F12).
    // Требования те же, что у определения (открытый документ и живой сервер),
    // ответы — сигналами implementation() и typeDefinition(). Отдельные
    // признаки — ниже: сервер вправе уметь определение и не уметь реализацию.
    void requestImplementation(const QString &path, int line, int character);
    void requestTypeDefinition(const QString &path, int line, int character);
    bool supportsImplementation(const QString &path);
    bool supportsTypeDefinition(const QString &path);
    // «Кто это использует». Документ должен быть открыт у сервера (см.
    // prepareDocument): иначе запрос молча уйдёт в пустоту. Ответ — сигналом
    // references(); места могут быть в файлах, которых сервер не открывал.
    void requestReferences(const QString &path, int line, int character);
    // Где объявлен символ: workspace/symbol — сервер ищет по своему индексу
    // проекта, открытый документ и позиция не нужны. Ни один сервер ещё не
    // поднят — подготовка поднимет его для первого файла проекта: иначе поиск
    // по имени не работал бы до первого открытого файла. false — сервера нет
    // или он ещё стартует: тогда остаётся file_skeleton/search_text.
    bool prepareWorkspaceSymbols();
    void requestWorkspaceSymbols(const QString &query);
    // Карта файла: documentSymbol по открытому документу (см. prepareDocument).
    // Ответ — сигналом documentSymbols(); не умеет — supportsDocumentSymbol
    // скажет об этом до запроса, и агенту останется своя карта (Skeleton).
    void requestDocumentSymbol(const QString &path);
    bool supportsDocumentSymbol(const QString &path);
    // «Кто это зовёт» и «кого зовёт»: prepareCallHierarchy + incomingCalls или
    // outgoingCalls двумя ответами сервера. Документ должен быть открыт (см.
    // prepareDocument). Ответ — сигналом callHierarchy() с полем direction.
    void requestCallHierarchy(const QString &path, int line, int character, bool outgoing = false);
    // Автодополнение для того же места. Ответ — сигналом completion().
    void requestCompletion(const QString &path, int line, int character);
    // Подсказка параметров у каретки. Спрашивают только при объявленном
    // signatureHelpProvider: без него запрос ушёл бы в пустоту, и попап
    // параметров не открылся бы никогда — без объяснения почему.
    void requestSignatureHelp(const QString &path, int line, int character);
    // Подсказки внутри кода для видимого диапазона строк (с нуля). Ответ —
    // сигналом inlayHints(); пустой список — сервер ничего не вывел.
    void requestInlayHints(const QString &path, int startLine, int endLine);
    bool supportsSignatureHelp(const QString &path);
    bool supportsInlayHints(const QString &path);
    // Переименование: prepareRename → rename. Ответы — сигналами
    // prepareRename() и rename().
    void requestPrepareRename(const QString &path, int line, int character);
    void requestRename(const QString &path, int line, int character, const QString &newName);
    bool supportsRename(const QString &path);
    // Форматирование диапазона: нужно агенту после своей же правки — выровнять
    // тронутое, а не весь файл. Ответ — сигналом rangeFormatting().
    void requestRangeFormatting(const QString &path, int startLine, int startCharacter, int endLine,
                                int endCharacter);
    bool supportsRangeFormatting(const QString &path);
    // Форматирование всего файла средствами сервера
    // (documentFormattingProvider). Нужно команде «Форматировать файл» для
    // языков без своего инструмента (у Python это ruff). Документ должен быть
    // открыт (см. prepareDocument); ответ — сигналом formatting().
    void requestFormatting(const QString &path);
    bool supportsFormatting(const QString &path);
    // Быстрые правки к диагностике. Список — сигналом codeActions(), применение
    // действия по номеру — requestApplyCodeAction(), результат — сигналом
    // codeActionEdit(). diagnostics — те строки диагностики, что относятся к
    // позиции: сервер выбирает действия по ним.
    void requestCodeActions(const QString &path, int line, int character,
                            const QVariantList &diagnostics = {});
    void requestApplyCodeAction(const QString &path, int line, int character, int index);
    bool supportsCodeActions(const QString &path);

    // Отправить серверу накопленные правки прямо сейчас, не дожидаясь паузы
    // набора: нужно тому, кто сразу за этим спросит про координаты в документе
    // (форматирование перед сохранением), — иначе ответ считался бы по
    // старому тексту, и правки легли бы не туда.
    void flushPendingChanges(const QString &path);

    void stopAll();

    // Настройки серверов из lsp.ini: путь, аргументы, initializationOptions,
    // корень, включённость. Перезапускаются только языки, у которых изменился
    // итоговый запуск, — остальные серверы со своими индексами живут дальше.
    void setSettings(const LspSettings &settings);
    const LspSettings &settings() const { return m_settings; }

    // Язык сервера для файла ("" — сервера нет). static: нужно тестам и
    // логу, чтобы объяснить, почему для .md ничего не запустилось.
    static QString languageForPath(const QString &path);

    // Подмена реестра (тесты и отладка): languageId → «программа арг1 арг2».
    // Пустой список программ означает «сервера для языка нет».
    static void setServerOverride(const QHash<QString, QStringList> &servers);
    static void clearServerOverride();

    // Сколько серверов поднято (тесты и статусбар).
    int runningCount() const;

signals:
    // {line, character, endLine, endCharacter, severity, message, source, code}
    void diagnostics(const QString &path, const QVariantList &items);
    // То же, но только ответ на textDocument/diagnostic: push сюда не попадает —
    // по нему агент понимает, что его запрос отвечен.
    void pullDiagnostics(const QString &path, const QVariantList &items);
    // {line, character, length, type, modifiers}
    void semanticTokens(const QString &path, const QVariantList &items);
    // Подсказка наведения: text пустой — сервер ничего не сказал.
    void hover(const QString &path, int line, int character, const QString &text);
    // Цели перехода: {path, line, character, endLine, endCharacter} —
    // может быть несколько; конец диапазона есть не у всех серверов.
    void definition(const QString &path, int line, int character, const QVariantList &locations);
    // Реализация и тип символа: места того же вида, что у definition.
    // Пустой список — сервер ответил «такого нет», а не промолчал.
    void implementation(const QString &path, int line, int character,
                        const QVariantList &locations);
    void typeDefinition(const QString &path, int line, int character,
                        const QVariantList &locations);
    // Ссылки: {path, line, character, endLine, endCharacter}. Пустой список —
    // сервер ответил «нигде не используется», а не промолчал.
    void references(const QString &path, int line, int character, const QVariantList &locations);
    // Объявления по имени: {name, kindName, container, path, line, character}.
    // Пустой список — сервер ответил «нет такого»; query — эхо запроса.
    void workspaceSymbols(const QString &query, const QVariantList &items);
    // Карта файла: {name, kindName, container, detail, depth, line, endLine,
    // blockEndLine} в порядке появления (см. LspClient::documentSymbolsResult).
    void documentSymbols(const QString &path, const QVariantList &items);
    // Иерархия вызовов: {available, message, direction, item, calls} — см.
    // LspClient::callHierarchyResult. Пустой calls — символ есть, но его никто
    // не зовёт; available=false — сервер не умеет, причина в message.
    void callHierarchy(const QString &path, int line, int character,
                       const QVariantMap &hierarchy);
    // Варианты автодополнения: {label, detail, kind, kindName, sortText,
    // filterText, newText, edit, additionalEdits} — уже в порядке выдачи.
    void completion(const QString &path, int line, int character, const QVariantList &items);
    // Подсказка параметров: {signatures, activeSignature, activeParameter} —
    // см. LspClient::signatureHelpResult.
    void signatureHelp(const QString &path, int line, int character, const QVariantMap &help);
    // Подсказки в коде: {line, character, label, kindName, paddingLeft,
    // paddingRight}.
    void inlayHints(const QString &path, const QVariantList &hints);
    // Подготовка переименования: {available, line, character, endLine,
    // endCharacter, placeholder, message}.
    void prepareRename(const QString &path, int line, int character, const QVariantMap &info);
    // Правки переименования: {available, message, files:[{path, edits}]}.
    void rename(const QString &path, int line, int character, const QVariantMap &edit);
    // Форматирование диапазона: [{line, character, endLine, endCharacter, newText}].
    void rangeFormatting(const QString &path, const QVariantList &edits);
    // Форматирование всего файла — те же правки, только их бывает много.
    void formatting(const QString &path, const QVariantList &edits);
    // Быстрые правки: [{index, title, kind, preferred, disabled, hasEdit, command}]
    // (см. LspClient::codeActionsResult).
    void codeActions(const QString &path, int line, int character, const QVariantList &actions);
    // Результат применения действия: {available, message, files:[{path, edits}]};
    // applied=true — сервер сделал всё командой сам (см. LspClient).
    void codeActionEdit(const QString &path, int line, int character, const QVariantMap &edit);
    // Для статусбара: «clangd: 3 ошибки» и т.п. Решает вызывающий.
    void statusChanged(const QString &text);

private:
    struct ServerSpec
    {
        QStringList programs;   // кандидаты в PATH, первый найденный побеждает
        QStringList arguments;
        QString languageId;
        // Всё ниже — из lsp.ini: пустые значения означают «как в реестре».
        bool enabled = true;
        QString initializationOptions; // текст JSON для initialize
        QString root;                  // пусто — корень проекта
    };

    ServerSpec specForLanguage(const QString &language) const;
    // Что именно меняет запуск сервера: по этой строке setSettings решает,
    // кого перезапускать.
    QString signatureFor(const QString &language) const;
    void restartLanguage(const QString &language);
    // Правки, ещё не ушедшие серверу, — в m_openText: перезапуск не должен
    // терять последние 120 мс набора.
    void foldPendingChanges(const QString &path);
    // Переопределение из окружения: CHUI_LSP_<ЯЗЫК> = «программа аргументы».
    static QStringList programOverride(const QString &language);

    // Сессия сервера: язык, корень и клиент. Обычно она одна на язык и корень
    // у неё — проекта; файл вне проекта обслуживает вторая сессия того же языка
    // (её корень — каталог чужого файла).
    struct Session
    {
        QString language;
        QString root;
        LspClient *client = nullptr;
    };

    // Корень сервера для файла. Пусто — «как у языка»: корень проекта или свой
    // из lsp.ini. Иначе — каталог чужого файла: файл вне корня проекта разбирает
    // второй сервер, потому что индекс проекта про него ничего не знает.
    QString rootForPath(const QString &path, const QString &language) const;
    // Ключ сессии по корню: пустой корень — просто язык, иначе «язык@корень».
    // Один на всех, чтобы ключ, собранный при открытии документа, совпал с тем,
    // под которым сервер запускали.
    static QString sessionKey(const QString &language, const QString &root);
    // Ключ принадлежит языку: «cpp» и «cpp@/tmp/x» — оба про cpp.
    static bool keyHasLanguage(const QString &key, const QString &language);
    // Есть ли у языка хоть что-то живое: сессия, открытый документ или память
    // о том, что сервер не поднялся.
    bool hasLanguage(const QString &language) const;
    LspClient *ensureSession(const QString &language, const QString &root = QString());
    void flushPendingDocuments(LspClient *client, const QString &key);
    void scheduleUpdate(const QString &path);
    // Общий проход для таймера паузы и flushPendingChanges: работа одна, а две
    // копии разошлись бы тем, что забыли повторить.
    void sendPendingChanges(const QString &path);
    // Клиент, который уже открыл этот документ: по нему и спрашиваем.
    LspClient *sessionForPath(const QString &path);
    // Первый файл проекта с известным языком: по нему поднимается сервер,
    // когда поиск по имени просят до открытия хоть одного файла. Обход
    // ленивый и с потолком — полный проход по дереву здесь не нужен.
    QString firstFileWithServer() const;

    QString m_root;
    LspSettings m_settings;
    QHash<QString, Session> m_sessions; // ключ сессии → клиент и его корень
    QSet<QString> m_failed; // ключ сессии, сервер которой не поднялся
    QHash<QString, QString> m_openText; // путь → текст, который знает сервер
    QHash<QString, QString> m_openSession; // путь → ключ сессии
    // Язык → каталог вне проекта, где уже поднят второй сервер этого языка.
    // Корень у него один на язык: файл из другого каталога сервер всё равно
    // разберёт по полному пути из didOpen, а сервер на каждый каталог — это
    // десяток clangd из-за нескольких открытых файлов из /tmp.
    QHash<QString, QString> m_foreignRoot;
    QHash<QString, QTimer *> m_updateTimers; // путь → пауза перед didChange
    // Правки, накопившиеся за паузу: уйдут одним didChange в том же порядке.
    QHash<QString, QVector<LspClient::TextChange>> m_pendingChanges;
    // Полная замена, ждущая паузы: путь → текст после неё. Она отменяет
    // накопленные до неё правки, но те, что придут после, к ней применяются —
    // иначе правка потерялась бы, а сервер получил бы устаревший текст.
    QHash<QString, QString> m_fullUpdates;
};
