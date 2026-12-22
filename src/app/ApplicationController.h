#pragma once

#include <QHash>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QVariant>
#include <QVector>

#include "ai/GhostTextClient.h"
#include "app/DiskDiffModel.h"
#include "app/EditReviewModel.h"
#include "app/FilePaletteModel.h"
#include "app/FileSymbolsModel.h"
#include "app/LocalHistoryModel.h"
#include "app/MultiBufferModel.h"
#include "app/RecentFilesModel.h"
#include "app/FindHistory.h"
#include "app/SessionSnapshot.h"
#include "app/TreeState.h"
#include "document/CodeDocument.h"
#include "document/DocumentModel.h"
#include "lsp/DefinitionPeekModel.h"
#include "lsp/DiagnosticsGroupsModel.h"
#include "lsp/DiagnosticsModel.h"
#include "lsp/ReferencesModel.h"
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
    // Палитра файлов (Ctrl+P) с префиксами `:`, `@`, `#`: разбор запроса и
    // строки живут в FilePaletteModel, здесь — источники (дерево, поиск, карта файла).
    Q_PROPERTY(FilePaletteModel *filePalette READ filePalette CONSTANT)
    // История сессии: «недавние файлы» (Ctrl+Shift+E) и стек закрытых вкладок с
    // местом каретки (Ctrl+Shift+U). Живёт в контроллере, потому что её ведут
    // открытие и закрытие вкладок — их здесь и видно.
    Q_PROPERTY(RecentFilesModel *recent READ recent CONSTANT)
    // «Вкладка против диска»: строки readonly-диффа и признак «есть что
    // возвращать». Сравнение живёт в DiskDiffModel — тесту видно без окна.
    Q_PROPERTY(DiskDiffModel *diskDiff READ diskDiff CONSTANT)
    // Правка агента в самом редакторе: участки против снимка FileHistory,
    // приёмка по кускам и «было/стало». Модель — EditReviewModel.
    Q_PROPERTY(EditReviewModel *editReview READ editReview CONSTANT)
    // Результаты поиска и «Проблем» одним правимым буфером (Zed): участки
    // файлов рядом, правка на месте, Ctrl+S раскладывает по файлам. Модель —
    // MultiBufferModel.
    Q_PROPERTY(MultiBufferModel *multiBuffer READ multiBuffer CONSTANT)
    // «История файла» (Local History): версии активного файла по времени и
    // дифф выбранной версии с диском. Снимки — тот же FileHistory, что у
    // отката правок агента (один механизм на оба дела).
    Q_PROPERTY(LocalHistoryModel *history READ localHistory CONSTANT)
    // Ghost-text: предсказание продолжения строки моделью. Клиент держит
    // отдельный поток сети (не шаг чата), а редактор — показ и Tab/Esc.
    Q_PROPERTY(GhostTextClient *ghostText READ ghostText CONSTANT)
    Q_PROPERTY(DiagnosticsModel *diagnostics READ diagnostics CONSTANT)
    // Те же проблемы деревом: заголовки папки и файла, фильтр и шаг F8 по
    // видимым строкам. Панель «Проблемы» показывает эту модель.
    Q_PROPERTY(DiagnosticsGroupsModel *diagnosticGroups READ diagnosticGroups CONSTANT)
    // Карта активного файла: одна на три показа — островок символов
    // (Ctrl+Shift+O), строку крошек под вкладками и закреплённую строку при
    // прокрутке. Собирает её контроллер: ответ сервера documentSymbol, а пока
    // его нет — своя карта по разбору (Skeleton).
    Q_PROPERTY(FileSymbolsModel *fileSymbols READ fileSymbols CONSTANT)
    // «Кто это использует» (Shift+F12): ответ textDocument/references
    // строками того же вида, что у поиска по проекту.
    Q_PROPERTY(ReferencesModel *referencesModel READ referencesModel CONSTANT)
    // «Определение в просмотре» (Alt+F12): ответ textDocument/definition
    // островком над редактором — файл, строка и отрывок текста вокруг
    // объявления, а не новая вкладка.
    Q_PROPERTY(DefinitionPeekModel *definitionPeek READ definitionPeek CONSTANT)
    Q_PROPERTY(DocumentModel *documents READ documents CONSTANT)
    Q_PROPERTY(CodeDocument *activeDocument READ activeDocument NOTIFY activeDocumentChanged)
    Q_PROPERTY(QString projectPath READ projectPath NOTIFY projectPathChanged)
    // Недавние проекты, свежий сверху: строки подменю «Проект» в гамбургер-меню.
    // Список переживает перезапуск (recent-projects.json), а не только сессию.
    Q_PROPERTY(QStringList recentProjects READ recentProjects NOTIFY recentProjectsChanged)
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
    FilePaletteModel *filePalette() const { return m_filePalette; }
    RecentFilesModel *recent() const { return m_recent; }
    DiskDiffModel *diskDiff() const { return m_diskDiff; }
    EditReviewModel *editReview() const { return m_editReview; }
    MultiBufferModel *multiBuffer() const { return m_multiBuffer; }
    LocalHistoryModel *localHistory() const { return m_history; }
    GhostTextClient *ghostText() const { return m_ghostText; }
    DiagnosticsModel *diagnostics() const { return m_diagnostics; }
    DiagnosticsGroupsModel *diagnosticGroups() const { return m_diagnosticGroups; }
    FileSymbolsModel *fileSymbols() const { return m_fileSymbols; }
    ReferencesModel *referencesModel() const { return m_references; }
    DefinitionPeekModel *definitionPeek() const { return m_peek; }
    DocumentModel *documents() const { return m_documents; }
    CodeDocument *activeDocument() const { return m_activeDocument; }
    QString projectPath() const { return m_projectPath; }
    QStringList recentProjects() const { return m_recentProjects; }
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
    // Ссылка «файл:строка» в тексте вывода под позицией (панель «Вывод»):
    // {path, line, column, label} уже с абсолютным путём; пусто — ссылки нет.
    // Разбор и границы проекта — в OutputLinks (C++): QML остаётся открыть
    // вкладку и поставить каретку.
    Q_INVOKABLE QVariantMap outputLinkAt(const QString &text, int position) const;
    Q_INVOKABLE void setProjectPath(const QString &path);
    // «Открыть проект…» из меню: нужна папка, корень меняется тем же
    // setProjectPath, что и на старте, а папка встаёт в начало недавних.
    // false — папки нет (причина в статусе), проект остался прежним.
    Q_INVOKABLE bool openProject(const QString &path);
    // «Закрыть проект» из меню: корень пустеет (проекта нет — инструменты
    // агента и поиск по проекту выключаются), открытые вкладки остаются:
    // закрытие проекта — не закрытие файлов, несохранённое терять нельзя.
    // В историю недавних путь при этом не попадает — он там уже есть.
    Q_INVOKABLE void closeProject();
    Q_INVOKABLE void closeTab(int index);
    // Закрытие пачкой — из меню вкладки и по Ctrl+W с Shift. Изменённые вкладки
    // не теряются: они остаются открытыми, а число оставленных сказано в
    // статусе. Возвращается число закрытых — по нему QML понимает, что делать,
    // если закрылось всё.
    Q_INVOKABLE int closeOtherTabs(int index);
    Q_INVOKABLE int closeSavedTabs();
    Q_INVOKABLE int closeAllTabs();
    // Ctrl+Shift+S на всех вкладках сразу: пишутся изменённые, у которых есть
    // путь; остальные остаются как есть (без пути — только «Сохранить как…»).
    Q_INVOKABLE int saveAll();
    // Перестановка вкладки вдоль полосы: номера обеих в пределах полосы,
    // активная вкладка остаётся той же.
    Q_INVOKABLE bool moveTab(int from, int to);
    // Вернуть последнюю закрытую вкладку (Ctrl+Shift+U): путь и место каретки
    // берутся из стека, файл открывается тем же openPath. Возвращает место
    // ({path, line, column}) — каретку ставит Main.qml, у контроллера нет
    // редактора; пустой словарь — закрытых нет (и это уже сказано в статусе).
    Q_INVOKABLE QVariantMap reopenClosed();
    // Сравнить активную вкладку с файлом на диске: строки и числа — в
    // diskDiff(). Нет активной вкладки — модель так и говорит.
    Q_INVOKABLE void compareWithDisk();
    // Собрать правимый буфер из результатов поиска по проекту / из панели
    // «Проблемы». Вкладка одна: повторный вызов пересобирает её содержимое.
    Q_INVOKABLE void openSearchMultiBuffer();
    Q_INVOKABLE void openDiagnosticsMultiBuffer();
    // «Вернуть как на диске»: перечитать файл в вкладку (undo и каретка при
    // этом сбрасываются — это цена возврата). true — возврат выполнен.
    Q_INVOKABLE bool revertToDisk();
    // Правка агента легла на диск: открыть обзор правки прямо в редакторе, если
    // файл открыт вкладкой (относительный путь и id снимка FileHistory — те же,
    // что помнит карточка ленты). Вкладка, которую правили, становится активной.
    void openAgentReview(const QString &relativePath, const QString &snapshot);
    // «История файла» (Local History): версии активной вкладки по времени
    // (снимки FileHistory) и восстановление выбранной версии на диск. Нет
    // вкладки или файла — модель говорит это словами.
    Q_INVOKABLE void openHistory();
    // Восстановить выбранную версию. Пустая строка — возвращено, иначе
    // причина отказа (она же в статусе). Несохранённые правки вкладки не
    // затираются: сначала их надо сохранить или перечитать файл с диска.
    Q_INVOKABLE QString restoreHistoryVersion();
    // Статусбар: каким будет файл после записи. Буфер всегда с \n и без BOM,
    // поэтому переключается только запись — но вкладка становится изменённой
    // (Ctrl+S перепишет файл в новом виде). false — менять нечего: нет вкладки,
    // файл только на чтение или значение уже такое.
    Q_INVOKABLE bool setActiveEol(bool crlf);
    Q_INVOKABLE bool setActiveBom(bool on);
    Q_INVOKABLE void setActiveIndex(int index);
    // Ctrl+Tab / Ctrl+Shift+Tab: соседняя по истории активаций вкладка.
    Q_INVOKABLE void cycleTab(int step);
    // Ctrl+1..9: вкладка по номеру в полосе; 9 — последняя, если их меньше.
    Q_INVOKABLE void activateTabNumber(int number);
    Q_INVOKABLE CodeDocument *documentAt(int index) const;
    Q_INVOKABLE QString fileNameAt(int index) const;
    Q_INVOKABLE bool isModifiedAt(int index) const;
    Q_INVOKABLE void newUntitled();

    // --- Снимок сессии: восстановление после падения (hot exit) ---
    // Снимок открытых вкладок лежит в session.json (CHUI_SESSION_JSON
    // подменяет путь): какие вкладки были открыты, у каких остались
    // несохранённые правки, как они будут записаны (BOM и CRLF) и где стояли
    // каретки. Пишется таймером и на выходе, читается один раз при старте.
    // Место каретки каждой вкладки уходит в документ (noteCaret), а каретку в
    // тексте ставит редактор, когда привяжет документ; итог виден в статусбаре.
    Q_INVOKABLE void restoreSession();
    // Записать снимок сейчас. Пустая строка — записано (или писать нечего,
    // или смоук не трогает боевой файл), иначе причина для строки состояния.
    Q_INVOKABLE QString saveSession();
    Q_INVOKABLE QString sessionPath() const { return SessionSnapshot::filePath(); }

    // --- Состояние дерева проводника (tree.json) ---
    // Что было раскрыто, выбрано и прокручено — своё для каждого корня проекта
    // (ключ — путь корня). Пустой словарь — состояния нет: дерево откроется как
    // раньше, и это не ошибка. Формат и потолки живут в TreeState.
    Q_INVOKABLE QVariantMap treeState(const QString &root) const;
    // Записать состояние: {expanded: [...], selected: "...", scrollRow: n}.
    // false — записать не удалось (причина уходит в строку состояния).
    Q_INVOKABLE bool saveTreeState(const QString &root, const QVariantMap &state);
    Q_INVOKABLE QString treeStatePath() const { return TreeState::filePath(); }

    // --- История поиска и замены по файлу (find.json) ---
    // Строки, которые искали, от свежих к давним: панель поиска (Ctrl+F)
    // открывается с прошлым запросом, а Up/Down в поле листают историю.
    // Второй список — замены: поле «Заменить на…» открывается с прошлой, а не
    // с пустоты (TASKS.md, P8). Формат и потолки живут в FindHistory.
    Q_INVOKABLE QStringList findHistory() const;
    Q_INVOKABLE QStringList findReplaceHistory() const;
    // Запомнить запрос: он встаёт первым, прежнее вхождение поднимается наверх.
    Q_INVOKABLE void rememberFind(const QString &needle);
    // То же для замены — своим списком: она не всегда идёт вместе с поиском.
    Q_INVOKABLE void rememberReplace(const QString &replacement);
    // Забыть историю целиком, оба списка (кнопка в настройках редактора).
    Q_INVOKABLE void clearFindHistory();
    Q_INVOKABLE QString findHistoryPath() const { return FindHistory::filePath(); }

    Q_INVOKABLE bool save();
    // Автосохранение (editor.ini): пишет все изменённые вкладки с путём.
    // Возвращает число записанных файлов — 0 значит «нечего было писать».
    Q_INVOKABLE int autosaveModified();
    // Автосохранение по событию (editor.autosaveMode): event — «afterDelay»
    // (таймер), «focusChange» (фокус ушёл с редактора), «windowChange» (уход
    // из окна). Решает EditorSettings::autosaveOn — QML режимы не сравнивает.
    // Возвращает число записанных файлов.
    Q_INVOKABLE int autosaveEvent(const QString &event);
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
    // Та же клавиша по выделению: сервер выравнивает только выделенные строки
    // (`textDocument/rangeFormatting`), а не весь файл. fromPosition и
    // toPosition — смещения QTextDocument (порядок любой). Пустое выделение —
    // это команда без выделения, то есть formatActive().
    Q_INVOKABLE void formatSelection(int fromPosition, int toPosition);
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

    // --- Раскладка окна: какие панели видимы (layout.ini) ---
    // Флажки «Проводник», «Редактор», «Чат» в шапке: Main читает их на старте
    // и пишет при каждом переключении, поэтому выбор переживает перезапуск.
    Q_INVOKABLE QVariantMap panelVisibility() const;
    Q_INVOKABLE void savePanelVisibility(const QVariantMap &values);

    // --- Редактор: шрифт, перенос строк, ширина шага (editor.ini) ---
    // Читает раздел «Редактор» окна настроек; saveEditorSettings пишет файл
    // и будит сигнал editorSettingsChanged — Main применяет значения к Theme,
    // а оттуда их берёт CodeEditorView. Настройки не в Theme, а в своём файле:
    // Theme — константы всего окна, и чат от размера шрифта редактора не зависит.
    Q_INVOKABLE QVariantMap editorSettings() const;
    Q_INVOKABLE bool saveEditorSettings(const QVariantMap &values);
    Q_INVOKABLE QString editorSettingsPath() const;
    // Зум шрифта из самого редактора (Ctrl+= / Ctrl+− / Ctrl+0, Ctrl+колесо):
    // тот же editor.ini, что у кнопок A−/A+ в настройках, поэтому размер
    // переживает перезапуск. delta — шаги по 1 px, 0 — вернуть значение по
    // умолчанию. Возвращает действующий размер: QML по нему решает, упёрлись
    // ли в границу (тогда писать в файл незачем).
    Q_INVOKABLE int zoomEditorFont(int delta);
    // Ghost-text (editor.ghostText): подсказка продолжения строки от модели.
    // Текст и место активного файла уходят GhostTextClient, а тот сам держит
    // паузу набора и обрывает прошлый запрос — ход чата при этом не занят.
    Q_INVOKABLE void requestGhostText(int position);
    // Оборвать запрос и снять подсказку (набор, уход каретки, Esc).
    Q_INVOKABLE void cancelGhostText();

    // Вопросы к языковому серверу про место в активном документе.
    // position — смещение в QTextDocument (то же, что cursorPosition в TextEdit);
    // перевод в LSP-координаты (строка и колонка с нуля) — здесь, потому что
    // только документ знает границы блоков.
    Q_INVOKABLE void requestHover(int position);
    Q_INVOKABLE void requestDefinition(int position);
    // Переход к реализации (Ctrl+F12) и к типу (Ctrl+Alt+F12) символа под
    // позицией. Переход тот же, что у определения (сигнал definitionTarget):
    // разница только в вопросе к серверу. Пустой ответ и «не умеет» говорят
    // об этом в статусбаре — иначе нажатие выглядело бы как «ничего не было».
    Q_INVOKABLE void requestImplementation(int position);
    Q_INVOKABLE void requestTypeDefinition(int position);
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
    // Те же быстрые правки, но по месту каретки, а не по строке панели: сервер
    // предлагает их и там, где диагностики нет (refactor, извлечение функции).
    // Контекст диагностики собирается по строке каретки — без него многие
    // серверы отвечают пустым списком (см. codeActionContext).
    Q_INVOKABLE void requestCodeActionsAtCursor(int position);
    // Shift+F12: кто использует слово под позицией. Слово берётся из буфера,
    // ответ сервера ложится в referencesModel; панель открывает QML.
    Q_INVOKABLE void requestReferencesAt(int position);
    Q_INVOKABLE void clearReferences();
    // Alt+F12: то же textDocument/definition, но ответ ложится в островок
    // просмотра (definitionPeek), а не открывает вкладку. Причина, по которой
    // ответа не будет, тоже уходит в модель — пустым отрывком молчать нельзя.
    Q_INVOKABLE void requestPeekDefinition(int position);
    Q_INVOKABLE void clearPeek();
    // Карта активного файла для островка (Ctrl+Shift+O): своя сразу, ответ
    // сервера — когда придёт (он заменяет карту в fileSymbols). Тот же путь,
    // что у `@символ` в палитре: спрашивается один раз на файл, а не на
    // каждую букву фильтра.
    Q_INVOKABLE void requestOutlineSymbols();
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
    // Проект закрыт из меню: IDE возвращается к стартовому окну. Кто его
    // покажет, решает main.cpp — контроллер про окна ничего не знает.
    void startScreenRequested();
    // Сменился список недавних проектов: меню «Проект» показывает его заново.
    void recentProjectsChanged();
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
    // fromMru — смена пришла от обхода истории (Ctrl+Tab): порядок обхода
    // при этом сохраняется, иначе следующий Ctrl+Tab шагнул бы назад.
    void setActiveIndexInternal(int index, bool fromMru = false);
    void postStatus(const QString &text);
    // Итог закрытия пачкой: сколько закрыто и сколько изменённых оставлено.
    void reportClosedTabs(int closed, int skipped);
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
    // События дерева: файл создан/переименован/удалён. Раньше они эмитились
    // без слушателей — вкладка после переименования оставалась на старом пути,
    // а индекс проекта держал старые имена до TTL.
    void onTreeItemCreated(const QString &path);
    void onTreeItemRenamed(const QString &oldPath, const QString &newPath);
    void onTreeItemRemoved(const QString &path);
    // Место в активном документе в LSP-координатах: {path, line, character}.
    // Пустой результат — активного документа нет.
    QVariantMap lspPosition(int position) const;
    // Что именно спросить у сервера про место: один путь на «реализацию» и
    // «тип» — проверки и сообщения у них одинаковые, отличается только метод
    // и слово в отчёте.
    enum class Navigation { Implementation, Type };
    void requestNavigation(int position, Navigation kind);
    // Переход по месту из ответа: цель одна на definition, implementation и
    // typeDefinition — у всех трёх ответ одинаковый. Пустой список — не
    // переход (места нет).
    void gotoLocation(const QVariantList &locations);
    // Обратный перевод для попапа автодополнения: строка и колонка (с нуля) →
    // смещение в активном документе (назад, к началу набранного префикса).
    int offsetAtLsp(int line, int character) const;
    // Диагностика в подсветку документа: волнистые подчёркивания в редакторе.
    // Пустой список — файл чист, волны снимаются.
    void applyDiagnostics(CodeDocument *document, const QVariantList &items);
    // Ответы сервера на быстрые правки: список действий для панели и правки,
    // которые надо записать в файлы.
    // Общий путь запроса для панели и каретки: проверки (сервер есть, он жив,
    // умеет правки) одни и те же, а место приходит готовым.
    void requestCodeActions(const QString &path, int line, int character);
    // Прежний ответ к новому месту не относится: меню могло остаться открытым.
    void clearCodeActions();
    void finishCodeActions(const QString &path, int line, int character,
                           const QVariantList &actions);
    void finishCodeActionEdit(const QString &path, int line, int character,
                              const QVariantMap &edit);
    // Ответ сервера на textDocument/formatting или rangeFormatting: правки —
    // тем же путём, что у переименования и быстрых правок. Чужой ответ (тем же
    // сигналом по языку может ответить кто угодно) отсеивается по m_formatPath,
    // а «файл против выделения» — по m_formatRange: ответ на файл, подменённый
    // ответом на диапазон, лег бы не туда.
    void finishFormatting(const QString &path, const QVariantList &edits, bool range);
    // Форматирование перед записью файла. startFormattingBeforeSave решает,
    // надо ли вообще ждать сервер (настройка, язык, живой сервер, готовность);
    // finishSaveFormatting — хвост: правки пришли (или сторож сказал, что их не
    // будет) — правки ложатся в буфер и файл пишется.
    bool startFormattingBeforeSave(CodeDocument *document);
    void finishSaveFormatting(const QString &path, const QVariantList &edits, bool timedOut);
    // Запись документа на диск — общий хвост save() и «сохранить после
    // форматирования»: наблюдение за файлом после QSaveFile и одно сообщение.
    bool writeDocument(CodeDocument *document);
    // Снимок «как было» перед записью документа (Local History): то, что лежит
    // на диске сейчас, уходит в тот же стек FileHistory, что у правок агента.
    // Снимок — страховка, а не условие записи: его отказ запись не отменяет.
    void recordLocalHistory(CodeDocument *document);
    // Карта файла для палитры (`@символ`): своя сразу, ответ сервера — когда
    // придёт. Оба источника отдают один и тот же вид строки
    // ({name, container, kindName, line}), поэтому палитра их не различает.
    void requestPaletteSymbols(const QString &path);
    // Карта активного файла для островка, крошек и закреплённой строки: путь
    // вкладки в модель и своя карта сразу (Skeleton). Сервер при этом не
    // поднимается: крошки нужны на каждое открытие файла, а clangd — это
    // процесс и индекс; сервер спрашивает requestOutlineSymbols и палитра.
    void refreshFileSymbols();
    // Своя карта файла (Skeleton): нужна, когда сервера нет, он молчит или не
    // умеет documentSymbol — палитра не должна оставаться пустой.
    QVariantList localFileSymbols(const QString &path) const;
    // Перечитать открытые вкладки после правки сервера: буфер, индекс проекта
    // и версия документа у сервера иначе разошлись бы с файлом.
    void reloadAfterServerEdit(const QStringList &paths);
    // Путь от корня проекта — так его видно в панели и в статусбаре.
    QString relativeToProject(const QString &path) const;
    // Запомнить корень в списке недавних (MRU): свежий сверху, без повторов,
    // не больше потолка. Файл пишется сразу — история не должна теряться
    // при падении, а размер у неё — десяток строк.
    void rememberProject(const QString &root);
    // Общая обвязка новой вкладки: владение, история сессии, наблюдение за
    // файлом, языковой сервер и сигнал модели. Одна на открытие файла и на
    // восстановление снимка: две копии разъехались бы в том, что забыли.
    int adoptDocument(CodeDocument *doc);
    // Показать вкладку буфера правок, заведя её при первом показе.
    void activateMultiBuffer();
    // Снимок текущих вкладок — то, что уйдёт в session.json.
    SessionSnapshot::Session currentSession() const;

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
    // Своя модель поиска для палитры: панель Ctrl+Shift+F и палитра не должны
    // перебивать друг другу запрос — у каждой свой результат.
    ProjectSearchModel *m_paletteSearch = nullptr;
    FilePaletteModel *m_filePalette = nullptr;
    RecentFilesModel *m_recent = nullptr;
    // «Вкладка против диска»: одно сравнение на всё приложение — окно одно.
    DiskDiffModel *m_diskDiff = nullptr;
    // Обзор правки агента в редакторе: одна правка за раз, одна вкладка.
    EditReviewModel *m_editReview = nullptr;
    // Буфер правок из поиска и «Проблем»: одна вкладка без файла.
    MultiBufferModel *m_multiBuffer = nullptr;
    // «История файла»: одно окно на всё приложение, версии — из FileHistory.
    LocalHistoryModel *m_history = nullptr;
    // Ghost-text: свой QNetworkAccessManager, своя пауза и своя отмена.
    GhostTextClient *m_ghostText = nullptr;
    // Файл, карту которого спросили у сервера: ответ по другому пути — чужой
    // (тем же сигналом пользуется агент). Путь один на палитру и островок:
    // спрашивают они про один и тот же активный файл.
    QString m_symbolsPath;
    // Идёт автосохранение: запись тихая, без строки «Сохранено: …» на файл.
    bool m_autosaving = false;
    // Языковые серверы и их диагностика. Менеджер сам решает, есть ли сервер
    // для расширения и установлен ли он; контроллер только передаёт документы.
    LspManager *m_lsp = nullptr;
    DiagnosticsModel *m_diagnostics = nullptr;
    // Показ тех же проблем деревом (папка → файл) и их фильтр. Создаётся после
    // m_diagnostics: данные она берёт только оттуда.
    DiagnosticsGroupsModel *m_diagnosticGroups = nullptr;
    // Карта активного файла на три показа — островок, крошки, закреплённая
    // строка. Создаётся в конструкторе рядом с палитрой: ответ сервера на неё
    // тот же, что у `@символ` в палитре.
    FileSymbolsModel *m_fileSymbols = nullptr;
    ReferencesModel *m_references = nullptr;
    // Место последнего запроса ссылок: ответ по другому месту — чужой.
    QString m_referencesPath;
    int m_referencesLine = -1;
    int m_referencesCharacter = -1;
    // Просмотр определения (Alt+F12): модель островка и место, о котором
    // спросили. Ответ по другому месту — чужой (тем же сигналом пользуется
    // агент и обычный F12), и стрелка в панели показала бы не то.
    DefinitionPeekModel *m_peek = nullptr;
    QString m_peekPath;
    int m_peekLine = -1;
    int m_peekCharacter = -1;
    DocumentModel *m_documents = nullptr;
    int m_activeIndex = -1;
    QString m_statusText;
    QVector<CodeDocument *> m_ownedDocuments;
    CodeDocument *m_activeDocument = nullptr;
    QString m_projectPath;
    // Недавние проекты (recent-projects.json): в памяти — та же десятка
    // путей, что в меню «Проект».
    QStringList m_recentProjects;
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
    // Форматирование файла или выделения сервером: путь, по которому ждём
    // ответ, каким запросом спросили (весь файл или диапазон) и сторож:
    // молчащий сервер (объявил и не ответил) не должен оставлять команду «в
    // работе» навсегда.
    QString m_formatPath;
    bool m_formatRange = false;
    QTimer *m_formatTimer = nullptr;
    // Сохранение, которое ждёт форматирования (editor.ini, formatOnSave): путь,
    // по которому ждём ответ, и сторож. Ответ сервера асинхронный, а Ctrl+S не
    // должен ни писать файл раньше форматирования, ни ждать молчащего сервера
    // дольше сторожа: по его сигналу файл пишется как есть.
    QString m_saveFormatPath;
    QTimer *m_saveFormatTimer = nullptr;
    // Снимок сессии по таймеру: падение окна не должно уносить несохранённое.
    // Последний записанный текст — чтобы не писать на диск то же самое каждые
    // двадцать секунд.
    QTimer *m_sessionTimer = nullptr;
    QString m_lastSessionJson;
};
