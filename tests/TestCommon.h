// Общие include для всех файлов тестов: что проверяется — то и подключено.
// Заголовки приложения и Qt перечислены здесь один раз, чтобы каждый файл
// тестов занимался проверками, а не списком include.
//
// Ничего не требует: ни сети, ни модели, ни экрана (платформа — offscreen,
// её ставит main).

#include "ai/ChatController.h"
#include "ai/AiBalance.h"
// Правила подтверждений агента: виды совпадения и хранение «всегда» в ai.ini.
#include "ai/ApprovalRules.h"
#include "ai/ChatImages.h"
#include "ai/ChatThreads.h"
#include "ai/ChatUsage.h"
#include "ai/Markdown.h"
#include "ai/ContextBudget.h"
#include "ai/FileHistory.h"
#include "ai/FileTools.h"
// Ghost-text: предсказание продолжения строки моделью — тело запроса, чистка
// ответа, пауза набора и отмена по вводу (без сети, на подменённом транспорте).
#include "ai/GhostTextClient.h"
#include "ai/ModelCaps.h"
#include "ai/ProjectIndex.h"
#include "ai/PromptOptions.h"
#include "ai/Skeleton.h"
#include "ai/ToolSchema.h"
#include "ai/WebTools.h"
// Браузер агента: рукопожатие и кадры WebSocket, флаги запуска Chrome, формат
// снимка и правка адреса — без браузера; сам браузер — в живом тесте.
#include "ai/BrowserSession.h"
#include "ai/BrowserTools.h"
#include "ai/WebSocket.h"
#include "app/ClipboardHelper.h"
#include "app/CommandRegistry.h"
// Командная строка процесса одной строкой: аргументы из ini и шапка панели.
#include "app/CommandText.h"
// «Вкладка против диска»: строки readonly-диффа и состояния окна.
#include "app/DiskDiffModel.h"
// Правка агента в самом редакторе: участки против снимка и приёмка по кускам.
#include "app/EditReviewModel.h"
// Буфер правок из поиска и «Проблем»: участки файлов рядом, правка на месте
// и запись по файлам — без окна, на настоящих файлах.
#include "app/MultiBufferModel.h"
// «История файла» (Local History): версии по времени на снимках FileHistory.
#include "app/LocalHistoryModel.h"
#include "app/FilePaletteModel.h"
// Карта файла: островок символов (Ctrl+Shift+O), крошки и закреплённая строка.
#include "app/FileSymbolsModel.h"
#include "app/FindHistory.h"
// Сглаживание и вес текста: QML берёт те же числа осей wght, что и C++
// (Theme.textAxes/boldAxes), поэтому тесты вёрстки сверяются с этими.
#include "app/FontRendering.h"
// Ярлыки при русской раскладке: ЙЦУКЕН → QWERTY и фильтр событий, который
// заменяет кириллическую букву латинской клавишей той же позиции.
#include "app/KeyboardLayout.h"
#include "app/Notifier.h"
// Текст пути для буфера: «копировать путь/относительный/имя» — чистые строки.
#include "app/OutputLinks.h"
#include "app/PathText.h"
#include "app/RecentFilesModel.h"
// Недавние проекты (recent-projects.json): история подменю «Проект».
#include "app/RecentProjects.h"
// Стартовое окно: история, клон репозитория и новая папка проекта.
#include "app/StartScreen.h"
// Снимок сессии (hot exit): формат JSON, потолки, запись и чтение файла.
#include "app/SessionSnapshot.h"
// Видимость панелей окна (проводник, редактор, чат) в layout.ini.
#include "app/LayoutState.h"
// Файл настроек узла: путь с переопределением из окружения, каталог и
// проверенная запись ini — одно правило на девять файлов.
#include "app/SettingsFile.h"
// Состояние дерева проводника (раскрытие, выбор, прокрутка) — своё для каждого
// корня проекта, в tree.json.
#include "app/TreeState.h"
#include "ast/AstTokens.h"
#include "document/CodeDocument.h"
// Вкладки и история активаций для Ctrl+Tab.
#include "document/DocumentModel.h"
// Построчный дифф двух версий текста — чистая функция над строками.
#include "document/LineDiff.h"
#include "editor/CodeEditorItem.h"
#include "editor/EditorSettings.h"
// Выделение → диапазон строк для «Форматировать выделение»: целые строки без
// окна и без сервера.
#include "editor/DocumentEdits.h"
#include "editor/FormatRange.h"
#include "editor/CppHighlighter.h"
#include "lsp/DiagnosticsGroupsModel.h"
#include "lsp/DiagnosticsModel.h"
#include "lsp/LspClient.h"
#include "lsp/LspManager.h"
#include "lsp/LspSettings.h"
// «Кто это использует» (Shift+F12): строки ответа references — без сервера.
#include "lsp/ReferencesModel.h"
// «Определение в просмотре» (Alt+F12): цели ответа definition и отрывок
// текста вокруг объявления — без сервера и без окна.
#include "lsp/DefinitionPeekModel.h"
#include "node/NodeRunner.h"
#include "project/FileTreeModel.h"
#include "project/GitStatus.h"
// Правила .gitignore: шаблоны, отрицание и вложенные файлы — без окна.
#include "project/IgnoreRules.h"
#include "project/ProjectPath.h"
#include "project/ProjectReplace.h"
#include "project/ProjectSearchModel.h"
#include "python/PythonRunner.h"
#include "python/PythonSettings.h"
#include "terminal/CommandLineTracker.h"
#include "terminal/TerminalHistory.h"
#include "terminal/TerminalProcess.h"
#include "terminal/TerminalSearch.h"
#include "terminal/TerminalSession.h"
#include "terminal/TerminalTabs.h"
#include "terminal/VtScreen.h"

#include <QBuffer>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeData>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTextBlock>
#include <QTextCursor>
#include <QTimer>
#include <QTextDocument>

#include <utility>
#include <QTextLayout>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QKeyEvent>

#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUrl>
#include <QVariantMap>

#include <memory>
