#pragma once

#include <QHash>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QVariant>
#include <QVector>

#include "document/CodeDocument.h"
#include "document/DocumentModel.h"
#include "lsp/DiagnosticsModel.h"
#include "project/FileTreeModel.h"
#include "project/ProjectReplace.h"
#include "project/ProjectSearchModel.h"
#include "node/NodeRunner.h"
#include "python/PythonRunner.h"

class LspManager;
class QFileSystemWatcher;
class QThreadPool;
class QTimer;

// ApplicationController — фасад приложения для QML: вкладки документов, модель
// дерева проекта, активный документ.
//
// Сознательно без QML_ELEMENT/QML_SINGLETON: экземпляр один и создаётся в
// main.cpp, в QML он попадает context property `controller` — единственный
// способ передать уже настроенный объект с открытым проектом. Зарегистрированный
// синглтон был бы вторым, независимым экземпляром со своей моделью дерева и
// своими вкладками: QML-код, обратившись к типу, получил бы не тот контроллер.
class ApplicationController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(FileTreeModel *fileTree READ fileTree CONSTANT)
    Q_PROPERTY(ProjectSearchModel *projectSearch READ projectSearch CONSTANT)
    Q_PROPERTY(DiagnosticsModel *diagnostics READ diagnostics CONSTANT)
    Q_PROPERTY(DocumentModel *documents READ documents CONSTANT)
    Q_PROPERTY(CodeDocument *activeDocument READ activeDocument NOTIFY activeDocumentChanged)
    Q_PROPERTY(QString projectPath READ projectPath NOTIFY projectPathChanged)
    Q_PROPERTY(int tabCount READ tabCount NOTIFY tabsChanged)
    Q_PROPERTY(int activeIndex READ activeIndex NOTIFY activeIndexChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusTextChanged)
    Q_PROPERTY(QString activeFileName READ activeFileName NOTIFY activeDocumentChanged)
    // Есть что откатывать: журнал последней замены по проекту не пуст.
    // Кнопка «Отменить» в панели поиска видна только при нём.
    Q_PROPERTY(bool canUndoReplace READ canUndoReplace NOTIFY canUndoReplaceChanged)
    // Запуск Python-инструментов: вывод, упавшие тесты, командная строка.
    Q_PROPERTY(PythonRunner *python READ python CONSTANT)
    // Проверка интерпретаторов: у каждого — версия и модули pylsp/pyflakes/pytest.
    // Любое поле — запуск процесса, поэтому счёт идёт в фоне (QtConcurrent),
    // а раздел «Python» показывает то, что уже готово.
    Q_PROPERTY(QVariantList pythonChecks READ pythonChecks NOTIFY pythonChecksChanged)
    Q_PROPERTY(bool pythonChecksRunning READ pythonChecksRunning NOTIFY pythonChecksChanged)
    // Запуск через node: те же свойства, что у PythonRunner, — панель «Вывод»
    // показывает тот раннер, который запускался последним.
    Q_PROPERTY(NodeRunner *node READ node CONSTANT)
    Q_PROPERTY(QObject *activeRunner READ activeRunner NOTIFY activeRunnerChanged)
    // В панели «Вывод» сейчас node: у него нет pytest/ruff — кнопки панели
    // прячутся. Отдельное свойство, а не сравнение указателей в QML: так
    // панель не зависит от того, как QML сравнивает свойства разных типов.
    Q_PROPERTY(bool nodeRunnerActive READ nodeRunnerActive NOTIFY activeRunnerChanged)
    // Быстрые правки к строке панели «Проблемы»: список от сервера и причина,
    // по которой его нет (пусто — ответа ещё не было).
    Q_PROPERTY(QVariantList codeActions READ codeActions NOTIFY codeActionsChanged)
    Q_PROPERTY(QString codeActionsNote READ codeActionsNote NOTIFY codeActionsChanged)

public:
    explicit ApplicationController(QObject *parent = nullptr);
    ~ApplicationController() override;

    FileTreeModel *fileTree() const { return m_fileTree; }
    ProjectSearchModel *projectSearch() const { return m_projectSearch; }
    DiagnosticsModel *diagnostics() const { return m_diagnostics; }
    DocumentModel *documents() const { return m_documents; }
    CodeDocument *activeDocument() const { return m_activeDocument; }
    QString projectPath() const { return m_projectPath; }
    int tabCount() const { return m_documents->count(); }
    int activeIndex() const { return m_activeIndex; }
    QString statusText() const { return m_statusText; }
    QString activeFileName() const
    {
        return m_activeDocument ? m_activeDocument->fileName() : QString();
    }
    bool canUndoReplace() const { return !m_replaceUndo.isEmpty(); }
    PythonRunner *python() const { return m_python; }
    QVariantList pythonChecks() const { return m_pythonChecks; }
    bool pythonChecksRunning() const { return m_pythonChecksRunning; }
    NodeRunner *node() const { return m_node; }
    // Раннер, чей вывод сейчас в панели: последний запущенный. QObject, а не
    // общий базовый класс: панель читает одинаковые свойства у обоих.
    QObject *activeRunner() const { return m_activeRunner; }
    bool nodeRunnerActive() const { return m_activeRunner == m_node; }

    Q_INVOKABLE void openFile(const QUrl &url);
    Q_INVOKABLE void openPath(const QString &path);
    Q_INVOKABLE void setProjectPath(const QString &path);
    Q_INVOKABLE void closeTab(int index);
    Q_INVOKABLE void setActiveIndex(int index);
    Q_INVOKABLE CodeDocument *documentAt(int index) const;
    Q_INVOKABLE QString fileNameAt(int index) const;
    Q_INVOKABLE bool isModifiedAt(int index) const;
    Q_INVOKABLE void newUntitled();
    Q_INVOKABLE bool save();
    Q_INVOKABLE bool saveAs(const QUrl &url);
    Q_INVOKABLE void quitApplication();

    // --- Python: интерпретатор, запуск, тесты, линт/формат ---
    // F5: активный файл. Сохранённость не требуется — запускается то, что на
    // диске, поэтому перед запуском контроллер сам сохраняет вкладку.
    Q_INVOKABLE void runActiveFile();
    // Тесты: путь пустой — весь проект (pytest сам найдёт tests/ и pyproject).
    Q_INVOKABLE void runTests(const QString &path = QString());
    Q_INVOKABLE void lintActive();
    // «Форматировать файл» (пункт меню «Правка», Shift+Alt+F): у Python — ruff,
    // как и раньше; у прочих языков — `textDocument/formatting` языкового
    // сервера (у clangd — clang-format, у qmlls — qmllintfmt). Правки сервера
    // пишутся в файл, открытая вкладка перечитывается.
    Q_INVOKABLE void formatActive();
    Q_INVOKABLE void stopPython();
    // --- Node: запуск активного/указанного js-файла через node ---
    // Отдельная точка входа: F5 разбирается по расширению, а этой кнопкой
    // можно запустить .js, не переключая вкладку (и без автосохранения).
    Q_INVOKABLE void runNodeFile();
    // Остановить то, что запущено: панель одна на оба раннера.
    Q_INVOKABLE void stopRun();
    // Кандидаты в интерпретаторы: {path, version, source, exists, label, current}.
    // Процессов не запускает: version берётся из уже готовой проверки.
    Q_INVOKABLE QVariantList pythonInterpreters() const;
    // Начать проверку кандидатов в фоне: {path, version, pylsp, pyflakes, pytest}
    // придут сигналом pythonChecksChanged. Повторный вызов на ходу ничего не
    // делает: два счёта одного и того же только ссорились бы за результат.
    Q_INVOKABLE void checkPythonInterpreters();
    Q_INVOKABLE QVariantMap pythonSettings() const;
    // Сохранить выбор интерпретатора и аргументы pytest; применяется сразу:
    // раннер и pylsp начинают работать с новым окружением.
    Q_INVOKABLE bool savePythonSettings(const QVariantMap &values);
    Q_INVOKABLE QString pythonSettingsPath() const;

    // --- Редактор: шрифт, перенос строк, ширина шага (editor.ini) ---
    // Читает раздел «Редактор» окна настроек; saveEditorSettings пишет файл
    // и будит сигнал editorSettingsChanged — Main применяет значения к Theme,
    // а оттуда их берёт CodeEditorView. Настройки не в Theme, а в своём файле:
    // Theme — константы всего окна, и чат от размера шрифта редактора не зависит.
    Q_INVOKABLE QVariantMap editorSettings() const;
    Q_INVOKABLE bool saveEditorSettings(const QVariantMap &values);
    Q_INVOKABLE QString editorSettingsPath() const;

    // Вопросы к языковому серверу про место в активном документе.
    // position — смещение в QTextDocument (то же, что cursorPosition в TextEdit);
    // перевод в LSP-координаты (строка и колонка с нуля) — здесь, потому что
    // только документ знает границы блоков.
    Q_INVOKABLE void requestHover(int position);
    Q_INVOKABLE void requestDefinition(int position);
    // Автодополнение для каретки на position. Ответ — сигналом completionReady.
    Q_INVOKABLE void requestCompletion(int position);
    // Подсказка параметров у каретки (спрашивается по '(' и ','). Ответ —
    // сигналом signatureHelpReady.
    Q_INVOKABLE void requestSignatureHelp(int position);
    // Подсказки внутри кода для видимого диапазона документа (fromPosition —
    // начало, toPosition — конец, не включается). Ответ — сигналом inlayHintsReady.
    Q_INVOKABLE void requestInlayHints(int fromPosition, int toPosition);

    // Лист «Языковые серверы»: строка на каждый язык из реестра — заголовок,
    // включённость, программа, аргументы, initializationOptions, корень, что
    // предлагает реестр, найден ли сервер в системе и готовая строка
    // initializationOptions там, где без неё не включается нужное (initHint).
    Q_INVOKABLE QVariantList lspServers() const;
    // Сохранить правки листа в lsp.ini и применить: языки, у которых изменился
    // запуск, перезапускаются на ходу. false — файл не записался (причина
    // уходит в статусбар) или initializationOptions — не JSON.
    Q_INVOKABLE bool saveLspServers(const QVariantList &rows);
    // Быстрые правки к строке row модели диагностики: список приходит
    // сигналом codeActionsChanged (QML читает codeActions), применяется
    // applyCodeAction по номеру из списка. Правка сервера пишется в файлы
    // сразу: подтверждения у панели нет, как и у edit_file у агента.
    Q_INVOKABLE void requestCodeActionsAt(int row);
    Q_INVOKABLE void applyCodeAction(int index);
    QVariantList codeActions() const { return m_codeActions; }
    QString codeActionsNote() const { return m_codeActionsNote; }
    Q_INVOKABLE QString lspSettingsPath() const;
    // Менеджер серверов для агента (find_references): в QML он не нужен, но
    // ChatController обязан спрашивать тот же процесс, что и редактор, — второй
    // сервер на проект стоил бы памяти и разошёлся бы с первым в диагностике.
    LspManager *lsp() const { return m_lsp; }

    // «Заменить в найденном» (панель Ctrl+Shift+F). План строится по файлам
    // ТЕКУЩЕГО результата: заменять по всему проекту без списка страшнее,
    // чем кажется. regex — needle это шаблон (захваты \1…\9 в replacement);
    // onlyPath — сузить область до одного файла (обычно активного документа),
    // пустой — весь текущий результат. Ключи ответа: rows (file, path, line,
    // count, before, after), skipped (что не тронуто и почему), files, total.
    Q_INVOKABLE QVariantMap replacePreview(const QString &needle, const QString &replacement,
                                           bool caseSensitive = false, bool wholeWord = false,
                                           bool regex = false,
                                           const QString &onlyPath = QString()) const;
    // Применение подтверждённого плана: атомарная запись (QSaveFile), сброс
    // индекса, перечитывание открытых вкладок, обновление git-статуса дерева.
    // Ключи ответа: files, replaced, failed, summary.
    Q_INVOKABLE QVariantMap replaceInFound(const QString &needle, const QString &replacement,
                                           bool caseSensitive = false, bool wholeWord = false,
                                           bool regex = false, const QString &onlyPath = QString());
    // Откат последней замены: возвращает на диск байты «до» (журнал живёт
    // в памяти сеанса — после перезапуска откатывать нечего). Файлы, которые
    // после замены изменили или которые открыты с несохранёнными правками,
    // не трогаются: причина — в skipped. Ключи ответа: files, restored,
    // skipped, summary.
    Q_INVOKABLE QVariantMap undoReplace();

signals:
    void activeDocumentChanged();
    // Готов результат проверки интерпретаторов (или она началась:
    // pythonChecksRunning). Страница «Python» берёт список отсюда, а не из
    // возврата вызова — проверка длиннее кадра.
    void pythonChecksChanged();
    void activeIndexChanged();
    void projectPathChanged();
    void tabsChanged();
    void documentAdded(int index);
    void documentRemoved(int index);
    void statusMessage(const QString &text);
    void statusTextChanged();
    // Подсказка наведения по активному документу. text пустой — сервер ничего
    // не сказал; line/character (с нуля) — место, о котором спрашивали, чтобы
    // интерфейс не показал подсказку не там.
    void hoverInfo(const QString &text, int line, int character);
    // Подсказка параметров по активному документу: {signatures, activeSignature,
    // activeParameter}. position — смещение каретки на момент запроса: попап
    // живёт, только пока каретка внутри того же вызова.
    void signatureHelpReady(int position, const QVariantMap &help);
    // Подсказки внутри кода: {line, character, label, kindName, paddingLeft,
    // paddingRight}. Пустой список — сервер ничего не вывел.
    void inlayHintsReady(const QVariantList &hints);
    // Переход к определению: путь и строка (с нуля), к которым надо перейти.
    void definitionTarget(const QString &path, int line);
    // Варианты автодополнения по активному документу. position — смещение
    // каретки, с которого начат набор (по нему попап считает префикс и решает,
    // не устарел ли ответ); пустой список — вариантов нет, попап закрывается.
    void completionReady(int position, const QVariantList &items);
    void canUndoReplaceChanged();
    // В панели «Вывод» сменился раннер: сменился и текст/итог прогона.
    void activeRunnerChanged();
    // Пришёл список быстрых правок (или причина, по которой его нет).
    void codeActionsChanged();
    // editor.ini сохранён: Main перечитывает значения и раскладывает их по Theme
    // (шрифт, перенос, шаг отступа) — редактор меняется без перезапуска.
    void editorSettingsChanged();

private:
    int indexOf(CodeDocument *doc) const;
    void setActiveIndexInternal(int index);
    void postStatus(const QString &text);
    void loadStartingProject();
    // Документ по абсолютному пути: семантические токены и диагностика приходят
    // от сервера именно путём файла, а вкладок может и не быть.
    CodeDocument *documentByPath(const QString &path) const;
    // Область замены: пустой onlyPath — весь текущий результат поиска, иначе —
    // ровно один файл («только в этом файле» в панели).
    QStringList replaceScope(const QString &onlyPath) const;
    // Файлы, открытые с несохранёнными правками: замену по ним делать нельзя —
    // пачка байтов с диска молча съела бы правки человека.
    QStringList dirtyPaths() const;
    // Связка документа с языковым сервером: открыть, следить за правками.
    void attachLsp(CodeDocument *document);
    // Применить python.ini к раннеру и к pylsp: интерпретатор и аргументы
    // тестов. Зовётся при смене проекта и после сохранения листа настроек.
    void applyPythonSettings();
    // Запомнить раннер, чей вывод показывать в панели (последний запущенный).
    void setActiveRunner(QObject *runner);
    // Запускает ли node это расширение (.js/.mjs/.cjs).
    static bool isNodePath(const QString &path);
    // Наблюдение за файлом открытой вкладки. Правку «снаружи» (git checkout,
    // генератор, агент, другой редактор) иначе никто не замечал, и следующее
    // Ctrl+S молча откатывало бы чужую работу.
    void watchDocument(CodeDocument *document);
    void unwatchDocument(CodeDocument *document);
    void onWatchedFileChanged(const QString &path);
    // Место в активном документе в LSP-координатах: {path, line, character}.
    // Пустой результат — активного документа нет.
    QVariantMap lspPosition(int position) const;
    // Обратный перевод для попапа автодополнения: строка и колонка (с нуля) →
    // смещение в активном документе (назад, к началу набранного префикса).
    int offsetAtLsp(int line, int character) const;
    // Диагностика в подсветку документа: волнистые подчёркивания в редакторе.
    // Пустой список — файл чист, волны снимаются.
    void applyDiagnostics(CodeDocument *document, const QVariantList &items);
    // Ответы сервера на быстрые правки: список действий для панели и правки,
    // которые надо записать в файлы.
    void finishCodeActions(const QString &path, int line, int character,
                           const QVariantList &actions);
    void finishCodeActionEdit(const QString &path, int line, int character,
                              const QVariantMap &edit);
    // Ответ сервера на textDocument/formatting: правки — тем же путём, что у
    // переименования и быстрых правок. Чужой ответ (тем же сигналом по языку
    // может ответить кто угодно) отсеивается по m_formatPath.
    void finishFormatting(const QString &path, const QVariantList &edits);
    // Перечитать открытые вкладки после правки сервера: буфер, индекс проекта
    // и версия документа у сервера иначе разошлись бы с файлом.
    void reloadAfterServerEdit(const QStringList &paths);
    // Путь от корня проекта — так его видно в панели и в статусбаре.
    QString relativeToProject(const QString &path) const;

    FileTreeModel *m_fileTree = nullptr;
    // Python-инструменты: один процесс за раз, вывод — в нижнюю панель.
    PythonRunner *m_python = nullptr;
    // Проверка интерпретаторов: свой пул на два потока (один кандидат — всё равно
    // три-четыре процесса подряд). Глобальный пул QtConcurrent не берём: там
    // могут считаться чужие задачи, и наоборот.
    QThreadPool *m_pythonCheckPool = nullptr;
    QVariantList m_pythonChecks;
    bool m_pythonChecksRunning = false;
    // Node: тот же контракт, что у m_python, — вывод в ту же панель.
    NodeRunner *m_node = nullptr;
    QObject *m_activeRunner = nullptr;
    // Результаты поиска по проекту для панели Ctrl+Shift+F. Свой экземпляр на
    // контроллер: индекс общий (ProjectIndex), а строки и запрос — у панели.
    ProjectSearchModel *m_projectSearch = nullptr;
    // Языковые серверы и их диагностика. Менеджер сам решает, есть ли сервер
    // для расширения и установлен ли он; контроллер только передаёт документы.
    LspManager *m_lsp = nullptr;
    DiagnosticsModel *m_diagnostics = nullptr;
    DocumentModel *m_documents = nullptr;
    int m_activeIndex = -1;
    QString m_statusText;
    QVector<CodeDocument *> m_ownedDocuments;
    CodeDocument *m_activeDocument = nullptr;
    QString m_projectPath;
    int m_untitledCounter = 0;
    // Файлы открытых вкладок под наблюдением: путь может измениться
    // («Сохранить как…»), поэтому запоминаем, за чем именно следим.
    QFileSystemWatcher *m_fileWatcher = nullptr;
    QHash<CodeDocument *, QString> m_watchedPaths;
    // Журнал последней замены по проекту: снимки «до» для отката. Хранится
    // только последняя пачка — undo-стека глубже у приложения нет, а память
    // растёт на размер файлов (потолок одного файла — kMaxFileSize).
    QVector<ProjectReplace::Snapshot> m_replaceUndo;
    // Быстрые правки панели «Проблемы»: место, о котором спросили, и ответ на
    // него. Позиция нужна, чтобы чужой ответ (тем же сигналом пользуется агент)
    // не подменил список в открытом меню.
    QVariantList m_codeActions;
    QString m_codeActionsNote;
    QString m_codeActionPath;
    int m_codeActionLine = 0;
    int m_codeActionCharacter = 0;
    // Форматирование всего файла сервером: путь, по которому ждём ответ, и
    // сторож: молчащий сервер (объявил и не ответил) не должен оставлять
    // команду «в работе» навсегда.
    QString m_formatPath;
    QTimer *m_formatTimer = nullptr;
};
