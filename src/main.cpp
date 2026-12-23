#include <QApplication>
#include <QByteArray>
#include <QClipboard>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QDir>
#include <QQuickStyle>
#include <QQuickWindow>
#ifdef CHUI_HAVE_QTTEST
#include <QtTest/QTest>
#endif
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QIcon>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>

#include "ai/AiSettings.h"
#include "ai/ChatController.h"
#include "ai/ChatThreads.h"
#include "ai/FileHistory.h"
#include "app/ApplicationController.h"
#include "app/FontRendering.h"
#include "app/KeyboardLayout.h"
#include "app/Notifier.h"
#include "app/RecentFilesModel.h"
#include "app/SessionSnapshot.h"
#include "app/StartScreen.h"
#include "app/SystemIcons.h"
#include "app/UiProbe.h"
#if defined(CHUI_SMOKE)
#include "app/WindowDriver.h"
#endif

#include <QEventLoop>

#include <cstdio>
#include <cstdlib>

// Стартовое окно (StartWindow.qml): свой движок и свой цикл событий — до IDE,
// пока проект не выбран. Возвращает корень проекта; пустая строка — окно
// закрыли (тогда и приложение выходит, как от закрытого главного окна).
static QString runStartWindow()
{
    QQmlApplicationEngine engine;
    StartScreen startScreen;
    // Как controller у Main.qml: начальным свойством, не context property —
    // так qmllint видит тип, а не «неквалифицированный доступ» на каждом зове.
    QVariantMap initial{{QStringLiteral("starter"), QVariant::fromValue(&startScreen)}};
#if defined(CHUI_SMOKE)
    // CHUI_DEBUG_START_MODE=clone|new — снимок формы, а не списка действий.
    const QString startMode = qEnvironmentVariable("CHUI_DEBUG_START_MODE");
    if (!startMode.isEmpty())
        initial.insert(QStringLiteral("mode"), startMode);
#endif
    engine.setInitialProperties(initial);
    // Рамку снимаем флагом, а не из QML: Qt.FramelessWindowHint оттуда
    // теряется на композиторе (та же причина, что у Main.qml).
    QObject::connect(
        &engine, &QQmlApplicationEngine::objectCreated, &engine,
        [](QObject *obj) {
            if (auto *window = qobject_cast<QQuickWindow *>(obj)) {
                window->setFlag(Qt::FramelessWindowHint, true);
                window->setFlag(Qt::NoDropShadowWindowHint, true);
            }
        },
        Qt::QueuedConnection);
    engine.loadFromModule(QStringLiteral("ChuiIde"), QStringLiteral("StartWindow"));
    if (engine.rootObjects().isEmpty())
        return QString();

    QEventLoop loop;
    QString chosen;
    QObject::connect(&startScreen, &StartScreen::projectChosen, &loop, [&](const QString &path) {
        chosen = path;
        loop.quit();
    });
    QObject::connect(&startScreen, &StartScreen::quitRequested, &loop, [&]() {
        chosen.clear();
        loop.quit();
    });
#if defined(CHUI_SMOKE)
    // CHUI_DEBUG_START_SHOT=<файл> — снимок стартового окна и выход: остальные
    // смоук-хуки живут уже на главном окне (см. ниже), а это окно своё.
    // CHUI_DEBUG_START_PICK=<папка> — выбрать проект без мыши: проверяется вся
    // цепочка «окно → projectChosen → main → Main.qml», а не только вид.
    const QString startPick = qEnvironmentVariable("CHUI_DEBUG_START_PICK");
    if (!startPick.isEmpty())
        QTimer::singleShot(400, &loop, [&]() { startScreen.chooseProject(startPick); });
    // CHUI_DEBUG_START_CLONE=<адрес>,<папка> — клон без мыши: локальный
    // репозиторий клонируется в ту же временную папку, что и в проверке.
    const QString startClone = qEnvironmentVariable("CHUI_DEBUG_START_CLONE");
    if (!startClone.isEmpty()) {
        const int sep = startClone.indexOf(QLatin1Char(','));
        const QString url = sep > 0 ? startClone.left(sep) : startClone;
        const QString parent = sep > 0 ? startClone.mid(sep + 1) : QString();
        // По значению: url и parent живут до конца ветки, а таймер сработает
        // уже в цикле событий.
        QTimer::singleShot(300, &loop, [&startScreen, url, parent]() {
            startScreen.cloneRepository(url, parent, QString());
        });
    }
    const QString startShot = qEnvironmentVariable("CHUI_DEBUG_START_SHOT");
    if (!startShot.isEmpty()) {
        QTimer::singleShot(600, &loop, [&]() {
            if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0)))
                window->grabWindow().save(startShot);
            chosen.clear();
            loop.quit();
        });
    }
#endif
    loop.exec();
    return chosen;
}

int main(int argc, char *argv[])
{
    qInstallMessageHandler([](QtMsgType type, const QMessageLogContext &, const QString &msg) {
        const char *tag = "INFO";
        switch (type) {
        case QtDebugMsg: tag = "DEBUG"; break;
        case QtInfoMsg: tag = "INFO"; break;
        case QtWarningMsg: tag = "WARN"; break;
        case QtCriticalMsg: tag = "CRIT"; break;
        case QtFatalMsg: tag = "FATAL"; break;
        }
        std::fprintf(stderr, "[%s] %s\n", tag, msg.toLocal8Bit().constData());
        std::fflush(stderr);
        if (type == QtFatalMsg)
            std::abort();
    });

    QApplication::setApplicationName(QStringLiteral("chui_iDE"));
    QApplication::setOrganizationName(QStringLiteral("Saintdizen"));
    QApplication::setApplicationVersion(QStringLiteral("0.1.0"));

    // WebEngine (лента чата, qml/chat/ChatWebFeed.qml) требует общего
    // GL-контекста: без него Chromium не поднимается, а атрибут читается
    // только при создании приложения — поэтому до QApplication.
    QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts);

    // Софтверный композитинг WebEngine включён по умолчанию: Chromium не
    // успевает пересоздавать GPU-текстуру на каждом шаге ресайза панели чата,
    // и в кадр попадает прежняя, растянутая по новой ширине. CHUI_SOFT_WEB=0
    // возвращает GPU-композитинг — он выгоднее, если лента крутит тяжёлые
    // CSS-анимации и видео: на CPU это дороже.
    // Флаги дописываются к уже заданным в окружении, а не затирают их.
    const QByteArray softWeb = qgetenv("CHUI_SOFT_WEB");
    if (softWeb != "0") {
        QByteArray flags = qgetenv("QTWEBENGINE_CHROMIUM_FLAGS");
        if (!flags.contains("--disable-gpu-compositing")) {
            if (!flags.isEmpty())
                flags += ' ';
            flags += "--disable-gpu-compositing";
            qputenv("QTWEBENGINE_CHROMIUM_FLAGS", flags);
        }
        qInfo("WEBENGINE софтверный композитинг: %s", flags.constData());
    }

    QApplication app(argc, argv);

    // Свой стиль — только ради тултипов (qml/style/ToolTip.qml): прикреплённую
    // подсказку из QML не перекрасить, её рисует стиль. Остальные контролы
    // остаются из системного стиля — он и становится запасным. Имя системного
    // спрашивается до подмены: QQuickStyle::name() уже разрешил умолчание
    // платформы (Breeze на KDE, Fusion в offscreen). Ставить до создания
    // движка: стиль читается при первом обращении к контролам.
    const QString systemStyle = QQuickStyle::name();
    QQuickStyle::setStyle(QStringLiteral("ChuiStyle"));
    if (!systemStyle.isEmpty())
        QQuickStyle::setFallbackStyle(systemStyle);

    // Ярлыки не зависят от раскладки: с русской Ctrl+а — это Ctrl+F, иначе
    // команда молча не срабатывает (почему событие, а не сочетание — в
    // KeyboardLayout.h). Фильтр ставится до первого окна и живёт весь прогон:
    // сам он ничего не выполняет, а только переводит клавишу.
    KeyboardLayoutFilter layoutFilter;
    app.installEventFilter(&layoutFilter);

    // Embedded-шрифты: Inter Variable для UI, JetBrains Mono для кода. Оба
    // файла переменные (ось wght), поэтому начертаний в ресурсах ровно два:
    // вес задаётся осью, а не отдельным файлом — см. FontRendering.h.
    // Семейства в файлах — "Inter Variable" и "JetBrains Mono": по ним и ищут
    // Theme.uiFont/monoFont.
    // Ресурсы объявлены в qml/assets/fonts.qrc. Загружать только после
    // создания QApplication: QFontDatabase требует живого QGuiApplication.
    static const char *const kFontFiles[] = {
        ":/fonts/InterVariable.ttf",
        ":/fonts/JetBrainsMono.ttf",
    };
    for (const char *file : kFontFiles) {
        const int id = QFontDatabase::addApplicationFont(QString::fromLatin1(file));
        if (id < 0)
            qWarning("font: failed to load %s", file);
        else
            qInfo("font: loaded %s -> %s", file,
                  qPrintable(QFontDatabase::applicationFontFamilies(id).join(QLatin1Char(','))));
    }

    // QQuickTheme берёт шрифт по умолчанию у приложения, поэтому сглаживание и
    // вес, выставленные здесь, доходят до всех Text и Control без правок в QML.
    // Вес — осью wght (450: тело чуть плотнее Regular, на тёмной теме так
    // спокойнее тонким штрихам), а не QFont::Medium: weight на переменном
    // шрифте Qt в ось не переносит. Жирный текст в QML просит ось сам —
    // font.variableAxes из Theme.boldAxes.
    QFont appFont = QApplication::font();
    FontRendering::apply(appFont);
    FontRendering::setWeight(appFont, FontRendering::kTextWeight);
    QApplication::setFont(appFont);

    QApplication::setWindowIcon(QIcon::fromTheme(QStringLiteral("accessories-text-editor")));

    ApplicationController controller;

    // --driver <путь> — локальный сокет драйвера окна (app/WindowDriver,
    // tools/drive-client.py). Остальные аргументы — как раньше: первый
    // необязательный — путь проекта или файла. Флаг понимает только смоук:
    // в продукте отладочных входов нет.
    QString driverPath;
    QString startPath;
    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QLatin1String("--driver")) {
            if (i + 1 < argc)
                driverPath = QString::fromLocal8Bit(argv[++i]);
            else
                qWarning("--driver: нужен путь сокета");
        } else if (startPath.isEmpty() && !arg.startsWith(QLatin1String("--"))) {
            startPath = arg;
        }
    }
// Без пути в аргументах сначала спрашиваем проект стартовым окном: IDE
// поднимается уже под выбранный корень. Окно — до контроллера и его
// движка, своим циклом событий, поэтому всё, что ниже, идёт как при
// запуске с аргументом. Смоук стартовое окно не показывает (сценарии
// ждут IDE с текущим каталогом) — только по заказу, CHUI_DEBUG_START=1.
#if defined(CHUI_SMOKE)
    const bool askStartWindow =
        startPath.isEmpty() && qEnvironmentVariableIsSet("CHUI_DEBUG_START");
#else
    const bool askStartWindow = startPath.isEmpty();
#endif
    if (askStartWindow) {
        const QString chosen = runStartWindow();
        if (chosen.isEmpty())
            return 0;
        startPath = chosen;
    }
    const QFileInfo startInfo(startPath.isEmpty() ? QDir::currentPath() : startPath);
    const QString projectPath =
        startInfo.isFile() ? startInfo.absolutePath() : startInfo.absoluteFilePath();
    controller.setProjectPath(projectPath);

    // Всё ниже до return app.exec() — смоук-сценарии CHUI_DEBUG_*. Их нет в
    // продукте: main.cpp собирается дважды, и в боевой бинарник (chui_ide)
    // этот кусок не входит вовсе — ни строк, ни веток, ни хуков QML. Смоук —
    // отдельный таргет chui_smoke (см. CMakeLists.txt).
#if defined(CHUI_SMOKE)
    // Драйвер окна (--driver): его команды seed/chat пишут разговоры и могут
    // заводить ключ/базу — в боевую историю и боевой ai.ini им нельзя. Туда же
    // остальное состояние окна: снимок сессии, раскрытие дерева, настройки.
    // Найдено живьём: сценарий, открывший файл (layout-ru), оставлял вкладку в
    // боевом session.json, и следующий прогон (smoke) снимал кадр уже с ней —
    // эталон расходился на 8.9% пикселей. Ставится до engine.load: пути
    // читаются при создании моделей.
    if (!driverPath.isEmpty()) {
        static const struct
        {
            const char *env;
            const char *file;
        } kDriverState[] = {
            {"CHUI_HISTORY_DIR", "driver-history"},
            {"CHUI_AI_INI", "ai.ini"},
            {"CHUI_LSP_INI", "lsp.ini"},
            {"CHUI_PYTHON_INI", "python.ini"},
            {"CHUI_EDITOR_INI", "editor.ini"},
            {"CHUI_TERMINAL_INI", "terminal.ini"},
            {"CHUI_FIND_JSON", "find.json"},
            {"CHUI_SESSION_JSON", "driver-session.json"},
            {"CHUI_TREE_JSON", "driver-tree.json"},
        };
        for (const auto &state : kDriverState) {
            if (qEnvironmentVariableIsSet(state.env))
                continue;
            qputenv(state.env, QFile::encodeName(QStringLiteral("/tmp/chui_ide_debug/")
                                                 + QLatin1String(state.file)));
        }
    }

    // Смоук настроек: чтобы тестовые ключ/база не перетёрли боевой
    // ~/.config/Saintdizen/chui_iDE/ai.ini, пишем в отдельный файл.
    // Ставим до engine.load: ChatController читает путь при создании.
    if (qEnvironmentVariableIsSet("CHUI_DEBUG_AI_APPLY") &&
        !qEnvironmentVariableIsSet("CHUI_AI_INI"))
        qputenv("CHUI_AI_INI", "/tmp/chui_ide_debug/ai.ini");

    // Смоук вёрстки (CHUI_DEBUG_UI) пишет свои разговоры и снимки правок:
    // боевая история не должна мешаться с проверкой, а проверка — с ней.
    // Ставится до engine.load: ChatController читает каталог при создании.
    if (qEnvironmentVariableIsSet("CHUI_DEBUG_UI") &&
        !qEnvironmentVariableIsSet("CHUI_HISTORY_DIR"))
        qputenv("CHUI_HISTORY_DIR", "/tmp/chui_ide_debug/ui-history");

    // Сценарий профилей провайдеров пишет ai.ini (ключ, база и модель в
    // профилях): боевой файл с настоящим ключом смоук трогать не должен.
    if (qEnvironmentVariableIsSet("CHUI_DEBUG_UI") && !qEnvironmentVariableIsSet("CHUI_AI_INI"))
        qputenv("CHUI_AI_INI", "/tmp/chui_ide_debug/ai.ini");

    // Смоук состояния дерева (CHUI_DEBUG_UI=tree): свой tree.json, чтобы
    // проверка не трогала боевое раскрытие и начинала с пустого файла.
    // Ставится до engine.load: панель зовёт restoreTreeState в
    // Component.onCompleted.
    if (qEnvironmentVariable("CHUI_DEBUG_UI") == QLatin1String("tree")) {
        const QString dirPath = QStringLiteral("/tmp/chui_ide_debug/tree");
        QDir().mkpath(dirPath);
        const QString statePath = dirPath + QStringLiteral("/tree.json");
        QFile::remove(statePath);
        qputenv("CHUI_TREE_JSON", statePath.toUtf8());
    }

    // Смоук снимка сессии (CHUI_DEBUG_UI=session): свой файл снимка, чтобы
    // проверка не трогала боевой и не зависела от него. Ставится до
    // engine.load: Main.qml зовёт restoreSession в Component.onCompleted.
    if (qEnvironmentVariable("CHUI_DEBUG_UI") == QLatin1String("session")) {
        const QString dirPath = QStringLiteral("/tmp/chui_ide_debug/session");
        QDir().mkpath(dirPath);
        SessionSnapshot::Session snapshot;
        snapshot.projectPath = projectPath;
        // Изменённая вкладка с CRLF и BOM: на диске лежит другое — проверяется,
        // что восстановление не подменило буфер чтением файла.
        SessionSnapshot::Entry edited;
        edited.path = QDir(projectPath).absoluteFilePath(QStringLiteral("src/main.cpp"));
        edited.text = QStringLiteral("// восстановлено из снимка\nint a;\nint b;\n");
        edited.hasText = true;
        edited.modified = true;
        edited.bom = true;
        edited.crlf = true;
        edited.line = 2;
        edited.column = 3;
        snapshot.entries.append(edited);
        // Чистая вкладка: текста в снимке нет, файл читается с диска.
        SessionSnapshot::Entry clean;
        clean.path = QDir(projectPath).absoluteFilePath(QStringLiteral("CMakeLists.txt"));
        snapshot.entries.append(clean);
        snapshot.activeIndex = 0;
        QString error;
        const QString sessionFile = dirPath + QStringLiteral("/session.json");
        // Сначала путь, потом запись: save() берёт его из окружения, и без
        // этого снимок лёг бы в боевой файл.
        qputenv("CHUI_SESSION_JSON", QFile::encodeName(sessionFile));
        if (!SessionSnapshot::save(snapshot, &error))
            qWarning("UI снимок сессии не записался: %s", qUtf8Printable(error));
    }
#endif // CHUI_SMOKE

    QQmlApplicationEngine engine;
    // Контроллер уходит в QML начальным свойством корневого объекта, а не
    // context property: Main.qml объявляет `property var controller` сам, дальше
    // он едет обычным свойством (Main → SettingsDialog/страницы/ChatPanel).
    // Так qmllint разрешает тип (контекстное свойство для него — «неквалифици-
    // рованный доступ» на каждом использовании), а экземпляр остаётся один:
    // QML-синглтон создал бы второй, со своей моделью дерева и своими вкладками.
    engine.setInitialProperties({{QStringLiteral("controller"), QVariant::fromValue(&controller)}});

    // Значки кнопок окна — из темы иконок системы (image://themeicon/…).
    SystemIcons::install(&engine);

    // Снимок сессии пишется и на выходе: таймер мог не успеть, а закрытие окна —
    // самый обычный конец работы.
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &controller,
                     [&controller]() { controller.saveSession(); });

    // Окно frameless задаётся здесь, а не только в QML: на Wayland (KWin)
    // Qt.FramelessWindowHint из QML теряется — композитор рисует серверные
    // декорации. Флаги выставляем после показа окна, вместе с прозрачным буфером.
    auto setupWindow = [](QObject *obj) {
        if (auto *window = qobject_cast<QQuickWindow *>(obj)) {
            window->setFlag(Qt::FramelessWindowHint, true);
            window->setFlag(Qt::NoDropShadowWindowHint, true);
            window->setColor(Qt::transparent);
        }
    };
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreated, &app, setupWindow,
                     Qt::QueuedConnection);

    engine.loadFromModule(QStringLiteral("ChuiIde"), QStringLiteral("Main"));

    if (engine.rootObjects().isEmpty())
        return -1;

    // Агент спрашивает тот же языковой сервер, что и редактор: find_references
    // идёт в уже поднятый clangd/qmlls, а не запускает второй, а diagnostics
    // читает ту же модель, что и панель «Проблемы». Синглтон создан при
    // загрузке QML (ChatPanel), тут только пробрасываются оба.
    if (auto *chat = engine.singletonInstance<ChatController *>(QStringLiteral("ChuiIde"),
                                                                QStringLiteral("ChatController"))) {
        chat->setLsp(controller.lsp());
        chat->setDiagnostics(controller.diagnostics());
        // Что сервер говорит о модели сам (глубина, окно, модальности) — до
        // первого вопроса, а не после похода в настройки: тихий /models.
        chat->refreshModelCaps();
        // Правка агента в самом редакторе: тот же снимок, что у карточки
        // ленты, — редактор показывает участки прямо в файле (EditReviewModel).
        QObject::connect(chat, &ChatController::fileEdited, &controller,
                         [&controller](const QString &path, const QString &snapshot) {
                             controller.openAgentReview(path, snapshot);
                         });
    }

    if (auto *root = engine.rootObjects().constFirst()) {
        setupWindow(root);
        if (auto *window = qobject_cast<QQuickWindow *>(root))
            QObject::connect(window, &QQuickWindow::visibleChanged, window,
                             [window, setupWindow](bool visible) {
                                 if (visible)
                                     setupWindow(window);
                             });
    }

    // «Закрыть проект» — возврат к стартовому окну, а не пустая IDE: главное
    // окно прячется, выбор проекта показывает то же runStartWindow, что и на
    // запуске (свой движок и вложенный цикл событий), а выбранный корень
    // открывается здесь же — окно, вкладки и контроллер уже готовы. Закрыли
    // стартовое окно без выбора — приложение выходит, как и на запуске.
    // Смоук — по заказу (CHUI_DEBUG_START=1), иначе сценарии окна не ждут.
#if defined(CHUI_SMOKE)
    const bool returnToStart = qEnvironmentVariableIsSet("CHUI_DEBUG_START");
#else
    const bool returnToStart = true;
#endif
    if (returnToStart && !engine.rootObjects().isEmpty()) {
        if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst())) {
            QObject::connect(&controller, &ApplicationController::startScreenRequested, window,
                             [&controller, window]() {
                                 qInfo("START возврат к стартовому окну");
                                 window->hide();
                                 QString chosen;
                                 // Папку могли убрать, пока окно выбора было
                                 // открыто: тогда спрашиваем снова, а не
                                 // показываем IDE с пустым корнем.
                                 do {
                                     chosen = runStartWindow();
                                     if (chosen.isEmpty()) {
                                         QCoreApplication::quit();
                                         return;
                                     }
                                 } while (!controller.openProject(chosen));
                                 qInfo("START проект открыт заново: %s", qUtf8Printable(chosen));
                                 window->show();
                                 window->raise();
                                 window->requestActivate();
                             });
        }
    }
#if defined(CHUI_SMOKE)
    // CHUI_DEBUG_CLOSE_PROJECT=<мс> — «Закрыть проект» без мыши: гамбургер-меню
    // в offscreen не кликнуть, а возврат к стартовому окну — то же, что у
    // пункта меню (он зовёт ту же команду контроллера).
    const QString closeAfter = qEnvironmentVariable("CHUI_DEBUG_CLOSE_PROJECT");
    if (!closeAfter.isEmpty()) {
        QTimer::singleShot(closeAfter.toInt(), &controller, [&controller]() {
            qInfo("CLOSE проект закрыт из меню");
            controller.closeProject();
        });
    }
#endif

    // Уведомления о ходе агента: тихий сигнал, когда окно не в фокусе, клик по
    // уведомлению поднимает окно. Выключатель — в настройках AI (раздел AI),
    // правило «когда звонить» — в Notifier::attach.
    Notifier notifier;
    if (auto *root = engine.rootObjects().constFirst()) {
        if (auto *window = qobject_cast<QQuickWindow *>(root))
            QObject::connect(&notifier, &Notifier::clicked, window, [window] {
                if (window->visibility() == QWindow::Minimized)
                    window->showNormal();
                window->raise();
                window->requestActivate();
            });
    }
    if (auto *chat = engine.singletonInstance<ChatController *>(QStringLiteral("ChuiIde"),
                                                                QStringLiteral("ChatController")))
        notifier.attach(chat);

    if (startInfo.isFile())
        controller.openPath(startInfo.absoluteFilePath());

#if defined(CHUI_SMOKE)
    // CHUI_DEBUG_MENU=1 — перед снимком открыть меню-гамбургер (проверка попапа).
    const bool debugMenu = qEnvironmentVariableIsSet("CHUI_DEBUG_MENU");
    // CHUI_DEBUG_CTX=1 — перед снимком открыть контекстное меню дерева проекта.
    const bool debugCtx = qEnvironmentVariableIsSet("CHUI_DEBUG_CTX");
    // CHUI_DEBUG_TEXTMENU=1 — открыть контекстное меню поля ввода чата:
    // правый клик в offscreen мышью не сделать, а вид меню — на снимке.
    const bool debugTextMenu = qEnvironmentVariableIsSet("CHUI_DEBUG_TEXTMENU");
    // CHUI_DEBUG_QUIT=1 — нажать «Выход» до снимка: с CHUI_DEBUG_AI_FEED=prompt
    // проверяется предупреждение о висящем ask_user (в логе — QUIT deferred=1,
    // на снимке — диалог). Без висящего вопроса окно закрылось бы сразу.
    const bool debugQuit = qEnvironmentVariableIsSet("CHUI_DEBUG_QUIT");
    // CHUI_DEBUG_TERMINAL=1 — открыть нижнюю панель терминала перед снимком:
    // проверка вёрстки островка и того, что оболочка стартует в PTY.
    const bool debugTerminal = qEnvironmentVariableIsSet("CHUI_DEBUG_TERMINAL");
    // CHUI_DEBUG_SEARCH="запрос" — открыть панель поиска по проекту с готовым
    // запросом: вёрстку списка результатов в offscreen мышью не набрать (без
    // запроса панель показывает только подсказку о Ctrl+Shift+F).
    const QString debugSearch = qEnvironmentVariable("CHUI_DEBUG_SEARCH");
    // CHUI_DEBUG_REPLACE="найти|заменить" — открыть панель поиска с запросом и
    // диалог замены по найденному: дифф и подсказки проверяются глазами только
    // на снимке (в offscreen мышью не кликнуть).
    const QString debugReplace = qEnvironmentVariable("CHUI_DEBUG_REPLACE");
    // CHUI_DEBUG_PROBLEMS=1 — открыть нижнюю панель «Проблемы» перед снимком:
    // диагностику языкового сервера в offscreen мышью не увидеть.
    const bool debugProblems = qEnvironmentVariableIsSet("CHUI_DEBUG_PROBLEMS");
    // CHUI_DEBUG_LSP=1 — открыть окно настроек на разделе «Языковые серверы»:
    // строки раздела строятся из lsp.ini, и вёрстку в offscreen не проверить.
    const bool debugLsp = qEnvironmentVariableIsSet("CHUI_DEBUG_LSP");
    // CHUI_DEBUG_RUN=1 — открыть нижнюю панель «Вывод» (Python или node); =file
    // или =tests — ещё и запустить активный файл / pytest: без этого путь
    // контроллер → PythonRunner → панель в offscreen не проверить.
    const QString debugRun = qEnvironmentVariable("CHUI_DEBUG_RUN");
    // CHUI_DEBUG_PYTHON=1 — открыть окно настроек на разделе Python: строки
    // списка интерпретаторов строятся по venv проекта, в offscreen не проверить.
    const bool debugPython = qEnvironmentVariableIsSet("CHUI_DEBUG_PYTHON");
    // CHUI_DEBUG_EDITORMENU=1 — контекстное меню редактора перед снимком:
    // правый клик в offscreen мышью не сделать, а вид меню (пункты, «Спросить
    // об этом») виден только глазами.
    const bool debugEditorMenu = qEnvironmentVariableIsSet("CHUI_DEBUG_EDITORMENU");
    // CHUI_DEBUG_CHATFIND="запрос" — поиск по переписке с готовым запросом:
    // полоска над лентой и обводка найденной строки.
    const QString debugChatFind = qEnvironmentVariable("CHUI_DEBUG_CHATFIND");
    // CHUI_DEBUG_PALETTE="запрос" — палитра команд с готовым запросом: в
    // offscreen его не набрать, а строки с подсказкой сочетания и подсветку
    // выбора видно только глазами. Пустое значение — палитра без запроса.
    const bool debugPalette = qEnvironmentVariableIsSet("CHUI_DEBUG_PALETTE");
    const QString debugPaletteQuery = qEnvironmentVariable("CHUI_DEBUG_PALETTE");
    // CHUI_DEBUG_FILE_PALETTE="@send" — палитра файлов с готовым запросом:
    // префиксы `:`, `@`, `#` в offscreen не набрать, а строки режимов и
    // подсказку в поле видно только глазами.
    const bool debugFilePalette = qEnvironmentVariableIsSet("CHUI_DEBUG_FILE_PALETTE");
    const QString debugFilePaletteQuery = qEnvironmentVariable("CHUI_DEBUG_FILE_PALETTE");
    // CHUI_DEBUG_RECENT="запрос" — список недавних файлов с готовым запросом:
    // в offscreen его не набрать, а строки истории и подпись места каретки
    // видно только глазами.
    const bool debugRecent = qEnvironmentVariableIsSet("CHUI_DEBUG_RECENT");
    const QString debugRecentQuery = qEnvironmentVariable("CHUI_DEBUG_RECENT");
    // CHUI_DEBUG_SESSION=1 — открыть окно «Информация о сессии» перед снимком:
    // строки окна собираются из настроек и ответа /user/balance, а в offscreen
    // кнопку в статусбаре мышью не нажать. Кнопка та же (openSessionInfo).
    const bool debugSession = qEnvironmentVariableIsSet("CHUI_DEBUG_SESSION");
    // CHUI_DEBUG_OUTLINE=1 — открыть островок карты файла (Ctrl+Shift+O):
    // его вёрстка — отступы по глубине, подпись вида и пустая заметка — видна
    // только глазами; Ctrl+Shift+O в offscreen не нажать. Кнопка та же.
    const bool debugOutline = qEnvironmentVariableIsSet("CHUI_DEBUG_OUTLINE");

    // CHUI_DEBUG_SHOT=<файл.png>: снять окно после отрисовки и выйти — для
    // пиксельных проверок верстки без ручного скриншота.
    if (qEnvironmentVariableIsSet("CHUI_DEBUG_SHOT") || debugMenu || debugCtx || debugQuit ||
        debugTerminal || !debugSearch.isEmpty() || !debugReplace.isEmpty() || debugProblems ||
        debugLsp || debugSession || debugTextMenu || !debugRun.isEmpty() || debugPython ||
        debugEditorMenu || !debugChatFind.isEmpty() || debugPalette || debugFilePalette ||
        debugRecent || debugOutline) {
        QString shotPath = qEnvironmentVariable("CHUI_DEBUG_SHOT");
        if (shotPath.isEmpty())
            shotPath = QStringLiteral("/tmp/chui_menu.png");
        if (debugMenu) {
            QTimer::singleShot(900, &app, [&engine]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("openMenu()") >= 0)
                        QMetaObject::invokeMethod(root, "openMenu");
                }
            });
        }
        if (debugCtx) {
            QTimer::singleShot(900, &app, [&engine]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("openProjectMenu()") >= 0)
                        QMetaObject::invokeMethod(root, "openProjectMenu");
                }
            });
        }
        if (debugTextMenu) {
            QTimer::singleShot(900, &app, [&engine]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("openInputMenu()") >= 0)
                        QMetaObject::invokeMethod(root, "openInputMenu");
                }
            });
        }
        if (debugEditorMenu) {
            QTimer::singleShot(900, &app, [&engine]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("openEditorMenu()") >= 0)
                        QMetaObject::invokeMethod(root, "openEditorMenu");
                }
            });
        }
        if (!debugChatFind.isEmpty()) {
            QTimer::singleShot(900, &app, [&engine, debugChatFind]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("openChatSearchWith(QVariant)") >= 0)
                        QMetaObject::invokeMethod(root, "openChatSearchWith",
                                                  Q_ARG(QVariant, debugChatFind));
                }
            });
        }
        if (debugTerminal) {
            QTimer::singleShot(700, &app, [&engine]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("toggleTerminal()") >= 0)
                        QMetaObject::invokeMethod(root, "toggleTerminal");
                }
            });
        }
        if (debugProblems) {
            QTimer::singleShot(700, &app, [&engine]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("toggleProblems()") >= 0)
                        QMetaObject::invokeMethod(root, "toggleProblems");
                }
            });
        }
        if (debugLsp) {
            QTimer::singleShot(700, &app, [&engine]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("openLspSettings()") >= 0)
                        QMetaObject::invokeMethod(root, "openLspSettings");
                }
            });
        }
        if (!debugRun.isEmpty()) {
            // Панель открывается свойством корня (то же, что делает
            // toggleRun), а запуск идёт прямо в контроллер — тем же методом,
            // каким его зовёт кнопка панели.
            QTimer::singleShot(700, &app, [&engine]() {
                for (QObject *root : engine.rootObjects())
                    root->setProperty("runVisible", true);
            });
            if (debugRun == QLatin1String("file") || debugRun == QLatin1String("tests")) {
                const bool tests = debugRun == QLatin1String("tests");
                QTimer::singleShot(1200, &app, [&controller, tests]() {
                    if (tests)
                        controller.runTests(QString());
                    else
                        controller.runActiveFile();
                });
            }
        }
        if (debugPython) {
            QTimer::singleShot(700, &app, [&engine]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("openPythonSettings()") >= 0)
                        QMetaObject::invokeMethod(root, "openPythonSettings");
                }
            });
        }
        if (debugSession) {
            QTimer::singleShot(700, &app, [&engine]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("openSessionInfo()") >= 0)
                        QMetaObject::invokeMethod(root, "openSessionInfo");
                }
            });
        }
        if (debugPalette) {
            QTimer::singleShot(900, &app, [&engine, debugPaletteQuery]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("openCommandPaletteWith(QVariant)") >= 0)
                        QMetaObject::invokeMethod(root, "openCommandPaletteWith",
                                                  Q_ARG(QVariant, debugPaletteQuery));
                }
            });
        }
        if (debugFilePalette) {
            QTimer::singleShot(900, &app, [&engine, debugFilePaletteQuery]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("openFilePaletteWith(QVariant)") >= 0)
                        QMetaObject::invokeMethod(root, "openFilePaletteWith",
                                                  Q_ARG(QVariant, debugFilePaletteQuery));
                }
            });
        }
        if (debugRecent) {
            QTimer::singleShot(900, &app, [&engine, debugRecentQuery]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("openRecentFilesWith(QVariant)") >= 0)
                        QMetaObject::invokeMethod(root, "openRecentFilesWith",
                                                  Q_ARG(QVariant, debugRecentQuery));
                }
            });
        }
        if (debugOutline) {
            QTimer::singleShot(900, &app, [&engine]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("openOutline()") >= 0)
                        QMetaObject::invokeMethod(root, "openOutline");
                }
            });
        }
        if (!debugSearch.isEmpty()) {
            QTimer::singleShot(700, &app, [&engine, debugSearch]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("openProjectSearchWith(QVariant)") >= 0)
                        QMetaObject::invokeMethod(root, "openProjectSearchWith",
                                                  Q_ARG(QVariant, debugSearch));
                }
            });
        }
        // CHUI_DEBUG_SEARCH_OPEN=1 — открыть первое совпадение: проверка
        // перехода к строке без клика мышью (offscreen его не сделать).
        if (!debugSearch.isEmpty() && qEnvironmentVariableIsSet("CHUI_DEBUG_SEARCH_OPEN")) {
            QTimer::singleShot(1700, &app, [&engine]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("activateFirstSearchResult()") >= 0)
                        QMetaObject::invokeMethod(root, "activateFirstSearchResult");
                }
            });
        }
        if (debugQuit) {
            QTimer::singleShot(900, &app, [&engine]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("requestQuit()") < 0)
                        continue;
                    QVariant deferred;
                    const bool ok = QMetaObject::invokeMethod(root, "requestQuit",
                                                              Q_RETURN_ARG(QVariant, deferred));
                    qInfo("QUIT requestQuit ok=%d deferred=%d", int(ok), int(deferred.toBool()));
                }
            });
        }
        if (!debugReplace.isEmpty()) {
            const QStringList parts = debugReplace.split(QLatin1Char('|'));
            const QVariant needle = parts.value(0);
            const QVariant replacement = parts.value(1);
            QTimer::singleShot(700, &app, [&engine, needle]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("openProjectSearchWith(QVariant)") >= 0)
                        QMetaObject::invokeMethod(root, "openProjectSearchWith",
                                                  Q_ARG(QVariant, needle));
                }
            });
            // Пауза-дребезг плюс проход по дереву: к этому моменту строки уже есть.
            QTimer::singleShot(1900, &app, [&engine, replacement]() {
                for (QObject *root : engine.rootObjects()) {
                    if (root->metaObject()->indexOfMethod("openReplacePreviewWith(QVariant)") >= 0)
                        QMetaObject::invokeMethod(root, "openReplacePreviewWith",
                                                  Q_ARG(QVariant, replacement));
                }
            });
        }
        // С поиском и заменой ждём дольше: пауза-дребезг, проход по дереву,
        // а у замены ещё и диалог с диффом. Живому языковому серверу нужно
        // больше (tsserver стартует и только потом шлёт диагностику), поэтому
        // задержку можно задать руками — CHUI_DEBUG_SHOT_MS=<мс>.
        const int shotMs = qEnvironmentVariableIntValue("CHUI_DEBUG_SHOT_MS");
        const int shotDelay =
            shotMs > 0 ? shotMs : ((debugSearch.isEmpty() && debugReplace.isEmpty()) ? 1500 : 2400);
        QTimer::singleShot(shotDelay, &app, [&engine, &app, shotPath]() {
            for (QObject *root : engine.rootObjects()) {
                if (auto *window = qobject_cast<QQuickWindow *>(root)) {
                    // Строка каретки — единственный признак, что переход из
                    // панели поиска сработал: в логе видно EDITOR cursorLine=…
                    if (QObject *editor = window->findChild<QObject *>(
                            QStringLiteral("codeEditor"), Qt::FindChildrenRecursively)) {
                        qInfo("EDITOR cursorLine=%d", editor->property("cursorLine").toInt());
                    }
                    const QImage shot = window->grabWindow();
                    qInfo("SHOT %s %dx%d saved=%d", qUtf8Printable(shotPath), shot.width(),
                          shot.height(), int(shot.save(shotPath)));
                    break;
                }
            }
            app.quit();
        });
    }

    // CHUI_DEBUG_CHAT="вопрос" — смоук AI-панели: печатаем вопрос в поле чата и жмём
    // submit() самой панели, то есть тем же путём, что и пользователь (с контекстом файла).
    const QString debugChat = qEnvironmentVariable("CHUI_DEBUG_CHAT");
    if (!debugChat.isEmpty()) {
        QTimer::singleShot(900, &app, [&engine, debugChat]() {
            for (QObject *root : engine.rootObjects()) {
                QObject *input = root->findChild<QObject *>(QStringLiteral("chatInput"));
                if (!input)
                    continue;
                input->setProperty("text", debugChat);
                for (QObject *o = input->parent(); o; o = o->parent()) {
                    if (o->metaObject()->indexOfMethod("submit()") < 0)
                        continue;
                    QObject *doc = o->property("activeDocument").value<QObject *>();
                    qInfo("CHAT useContext=%d file=%s doclen=%d",
                          int(o->property("useContext").toBool()),
                          qUtf8Printable(o->property("contextFile").toString()),
                          doc ? int(doc->property("text").toString().size()) : -1);
                    if (!QMetaObject::invokeMethod(o, "submit"))
                        qWarning("CHAT submit() failed");
                    return;
                }
                qWarning("CHAT panel with submit() not found");
            }
        });
    }

    // CHUI_DEBUG_AI_DUMP=<файл|->: дождаться ответа агента, распечатать ленту
    // в порядке строк и выйти. Машинная проверка шагового цикла: карточки
    // инструментов и текст ответа должны идти в том порядке, в каком их читают.
    // CHUI_DEBUG_AI_DUMP_MS — сколько ждать до дампа: с локальной заглушкой
    // хватает 6 с по умолчанию, а живому провайдеру (ask_user и второй шаг)
    // нужно больше.
    const QString debugAiDump = qEnvironmentVariable("CHUI_DEBUG_AI_DUMP");
    const int debugAiDumpMs = qEnvironmentVariableIntValue("CHUI_DEBUG_AI_DUMP_MS");
    if (!debugAiDump.isEmpty()) {
        QTimer::singleShot(
            debugAiDumpMs > 0 ? debugAiDumpMs : 6000, &app, [&engine, &app, debugAiDump]() {
                QString text;
                if (auto *chat = engine.singletonInstance<ChatController *>(
                        QStringLiteral("ChuiIde"), QStringLiteral("ChatController")))
                    text = chat->debugDumpFeed();
                else
                    qWarning("AI dump: ChatController singleton not found");
                qInfo("AI FEED\n%s", qUtf8Printable(text));
                if (debugAiDump != QLatin1String("-")) {
                    QFile file(debugAiDump);
                    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate))
                        file.write(text.toUtf8());
                    else
                        qWarning("AI dump: не открылся %s", qUtf8Printable(debugAiDump));
                }
                app.quit();
            });
    }

    // CHUI_DEBUG_AI_ANSWER=<текст> — ответить на ask_user без клика по карточке:
    // смоук паузы шага и продолжения цикла (вместе с CHUI_DEBUG_AI_DUMP и
    // локальной заглушкой API). Ждём вопрос, а не спим фиксированно.
    const QString debugAnswer = qEnvironmentVariable("CHUI_DEBUG_AI_ANSWER");
    if (!debugAnswer.isEmpty()) {
        auto *attempts = new int(0);
        auto *timer = new QTimer(&app);
        timer->setInterval(250);
        QObject::connect(timer, &QTimer::timeout, &app, [&engine, timer, attempts, debugAnswer]() {
            auto *chat = engine.singletonInstance<ChatController *>(
                QStringLiteral("ChuiIde"), QStringLiteral("ChatController"));
            if (chat && chat->debugAnswerPrompt(debugAnswer)) {
                qInfo("AI ask_user: ответ «%s»", qUtf8Printable(debugAnswer));
                timer->stop();
                return;
            }
            if (++*attempts >= 60)
                timer->stop(); // 15 с — вопроса так и не было
        });
        timer->start();
    }

    // CHUI_DEBUG_AI_FEED=1 — наполнить ленту чата всеми видами записей без сети
    // (пузырь, размышления, карточки инструментов, ошибка): пиксельная проверка
    // вёрстки вместе с CHUI_DEBUG_SHOT, без траты токенов.
    if (qEnvironmentVariableIsSet("CHUI_DEBUG_AI_FEED")) {
        QTimer::singleShot(700, &app, [&engine]() {
            if (auto *chat = engine.singletonInstance<ChatController *>(
                    QStringLiteral("ChuiIde"), QStringLiteral("ChatController")))
                chat->debugSeedFeed();
            else
                qWarning("AI feed: ChatController singleton not found");
        });
    }

    // CHUI_DEBUG_AI_SETTINGS=1 — открыть окно настроек на разделе AI перед снимком.
    // CHUI_DEBUG_AI_APPLY="ключ|база|модель|maxTokens|temperature" — заодно
    // применить значения, как будто их ввели руками (смоук сохранения).
    if (qEnvironmentVariableIsSet("CHUI_DEBUG_AI_SETTINGS")) {
        const QStringList applySpec =
            qEnvironmentVariableIsSet("CHUI_DEBUG_AI_APPLY")
                ? qEnvironmentVariable("CHUI_DEBUG_AI_APPLY").split(QLatin1Char('|'))
                : QStringList();
        QTimer::singleShot(700, &app, [&engine, applySpec]() {
            if (!applySpec.isEmpty()) {
                // ChatController — QML_SINGLETON, поэтому ищем его у движка, а не у окна.
                if (auto *chat = engine.singletonInstance<ChatController *>(
                        QStringLiteral("ChuiIde"), QStringLiteral("ChatController"))) {
                    chat->applySettings(applySpec.value(0), applySpec.value(1),
                                        applySpec.value(2, AiSettings::kChatModel),
                                        applySpec.value(3).toInt(), applySpec.value(4).toDouble());
                    if (qEnvironmentVariableIsSet("CHUI_DEBUG_AI_TEST"))
                        chat->testConnection();
                    qInfo("AI settings applied keylen=%d model=%s", int(applySpec.value(0).size()),
                          qUtf8Printable(applySpec.value(2)));
                } else {
                    qWarning("AI settings: ChatController singleton not found");
                }
            }
            // Окно настроек одно (разделы AI/Python/языковые серверы), поэтому
            // зовём корневой хук: он открывает нужный раздел.
            for (QObject *root : engine.rootObjects()) {
                if (root->metaObject()->indexOfMethod("openAiSettings()") < 0)
                    continue;
                if (!QMetaObject::invokeMethod(root, "openAiSettings"))
                    qWarning("AI settings: openAiSettings() failed");
                return;
            }
            qWarning("AI settings: root hook openAiSettings() not found");
        });
    }

    // CHUI_DEBUG_AI_THREADS=1 / CHUI_DEBUG_AI_WRITES=1 / CHUI_DEBUG_AI_APPROVALS=1
    // — окна «Разговоры», «Правки хода» и «Правила подтверждений» перед снимком:
    // в offscreen пункт гамбургер-меню не нажать, а вёрстку видно глазами.
    // Хуки — в Main.qml.
    for (const auto &hook : {std::pair{"CHUI_DEBUG_AI_THREADS", "openThreadsSheet"},
                             std::pair{"CHUI_DEBUG_AI_WRITES", "openTurnWritesSheet"},
                             std::pair{"CHUI_DEBUG_AI_APPROVALS", "openApprovalsSheet"}}) {
        if (!qEnvironmentVariableIsSet(hook.first))
            continue;
        const QString name = QLatin1String(hook.second);
        QTimer::singleShot(700, &app, [&engine, name]() {
            // Сигнатура QML-метода без аргументов — «имя()».
            const QByteArray signature = name.toUtf8() + "()";
            for (QObject *root : engine.rootObjects()) {
                if (root->metaObject()->indexOfMethod(signature.constData()) < 0)
                    continue;
                if (!QMetaObject::invokeMethod(root, name.toUtf8().constData()))
                    qWarning("%s: invoke failed", qUtf8Printable(name));
                return;
            }
            qWarning("%s: root hook not found", qUtf8Printable(name));
        });
    }

    // CHUI_DEBUG_UI=<сценарий> — «глаза» без дисплея: смоук сам готовит данные,
    // открывает окно/панель, ждёт раскладку и проверяет геометрию по objectName
    // (app/UiProbe). Ловится то, что иначе видно только глазом: элемент не
    // появился, получил нулевой размер, вылез за окно или за родителя, текст не
    // влезает без elide и переноса, контент списка шире вьюпорта, кнопки
    // наехали друг на друга. Сценарии:
    //   chat-edit    — кнопки «править»/«ещё раз» под вопросом, чип правки;
    //   chat-tools   — карточка web_fetch: шапка со сводкой длинного адреса,
    //                  текст под ней и пометка об обрезке;
    //   chat-writes  — окно «Правки хода»: колонка файлов, дифф, длинный путь;
    //   chat-threads — окно «Разговоры»: заголовок, дата, токены, кнопки;
    //   chat-attach  — вложения в пузыре вопроса (миниатюра и имя файла) и
    //                  полоска «продолжить ход» у незавершённого хода;
    //   chat-approval — карточка «разрешить/отклонить» вызов агента (доступ
    //                  «спрашивать по одному вызову»): шапка, две кнопки,
    //                  поле своего ответа;
    //   chat         — всё это подряд.
    //   recent       — попап «Недавние файлы» и возврат закрытой вкладки:
    //                  строки истории и попадание каретки на прежнее место.
    //   disk-diff    — окно «Вкладка и диск»: колонки номеров обеих сторон,
    //                  знаки правки и перенос длинной строки видно только
    //                  глазами; в конце вкладка возвращается к диску.
    //   reveal       — «показать в дереве»: раскрылись ли родители файла —
    //                  видно по числу строк дерева, а подсказка панели —
    //                  по строке над им.
    //   tree         — проводник: раскрытие запоминается и восстанавливается
    //                  (видно по числу строк), а цель броска считается по
    //                  строке под курсором;
    //   tree-drag    — перенос и копия броском во временной папке: цель по
    //                  строке, файлы на диске, отказ словами и «Вернуть»; там же
    //                  бросок файла извне (url → путь, копия в проект, вкладка).
    //   links        — ссылки «файл:строка» в выводе: точка по раскладке
    //                  текста, разбор traceback, абсолютный путь и каретка на
    //                  строке; корень проекта у терминала — тот же.
    //   session      — снимок сессии (hot exit): свой файл, изменённая вкладка с
    //                  CRLF и BOM и чистая вкладка с диска — печатает числа
    //                  восстановления (вкладки, изменённость, каретка).
    //   status       — статусбар: счётчики диагностики и ход агента в одном ряду
    //                  (счётчики уступают место иконкам стадий, не наезжают).
    // CHUI_DEBUG_UI_NAMES="a,b" — свой список имён вместо сценарного.
    const QString debugUi = qEnvironmentVariable("CHUI_DEBUG_UI");
    if (!debugUi.isEmpty()) {
        QTimer::singleShot(900, &app, [&engine, &app, &controller, debugUi]() {
            QObject *root = engine.rootObjects().value(0);
            auto *win = qobject_cast<QQuickWindow *>(root);
            auto *chat = engine.singletonInstance<ChatController *>(
                QStringLiteral("ChuiIde"), QStringLiteral("ChatController"));
            if (!root || !win || !chat) {
                qWarning("UI нет окна или контроллера чата");
                app.quit();
                return;
            }

            QStringList customNames = qEnvironmentVariable("CHUI_DEBUG_UI_NAMES")
                                          .split(QLatin1Char(','), Qt::SkipEmptyParts);
            // «*» — обзор: все элементы сцены, у которых есть objectName.
            const bool allNames = customNames == QStringList{QStringLiteral("*")};
            int defects = 0;
            auto inspect = [&](const char *tag, const QStringList &fallback) {
                // Делегаты ListView рождаются на кадре: без отрисовки в offscreen
                // их нет, и findChild по objectName промахивается. grabWindow()
                // прогоняет кадр, ничего не сохраняя.
                win->grabWindow();
                QTest::qWait(150);
                const QStringList names =
                    allNames ? QStringList{} : (customNames.isEmpty() ? fallback : customNames);
                defects += UiProbe::inspect(win, names, tag);
            };
            auto openHook = [&](const char *name) {
                if (!QMetaObject::invokeMethod(root, name))
                    qWarning("UI хук %s не найден", name);
                // Попап строит contentItem и делегаты списка не в том же кадре,
                // что open(): ждём раскладку, а не один тик.
                QTest::qWait(900);
            };
            auto closeSheet = [&](const char *name) {
                // Popup уходит свойством visible: у AppDialog нет Q_INVOKABLE
                // close(), а проверке нужен только уход с экрана.
                if (QObject *sheet = root->findChild<QObject *>(QString::fromLatin1(name))) {
                    sheet->setProperty("visible", false);
                    QTest::qWait(150);
                }
            };

            // Правка вопроса: кнопки под пузырём и чип в композере.
            auto runChatEdit = [&]() {
                chat->debugSeedFeed();
                QTest::qWait(400);
                // Вопрос — первая строка ленты, а лента прилипла к низу: без
                // возврата наверх её делегат не создан, и кнопок не найти.
                if (QObject *log = root->findChild<QObject *>(QStringLiteral("chatLog"))) {
                    log->setProperty("contentY", 0);
                    QTest::qWait(400);
                }
                QObject *panel = root->findChild<QObject *>(QStringLiteral("chatPanel"));
                if (!panel) {
                    qWarning("UI панель chatPanel не найдена");
                } else if (!QMetaObject::invokeMethod(panel, "beginEditQuestion",
                                                      Q_ARG(QVariant, QVariant(0)))) {
                    qWarning("UI beginEditQuestion не позвался");
                }
                QTest::qWait(400);
                inspect("UI-EDIT",
                        {QStringLiteral("questionEdit"), QStringLiteral("questionRetry"),
                         QStringLiteral("composerEditChip"), QStringLiteral("chatInput")});
            };

            // «Правки хода»: список файлов слева, readonly-дифф справа.
            auto runChatWrites = [&]() {
                const QString projectRoot = controller.projectPath();
                QString error;
                // Снимок настоящего файла: дифф получается живой, а сам файл
                // смоук не трогает — пишется только снимок в каталог истории.
                const QString realPath = QStringLiteral("src/main.cpp");
                QByteArray realBefore;
                if (QFile file(QDir(projectRoot).absoluteFilePath(realPath));
                    file.open(QIODevice::ReadOnly)) {
                    realBefore = file.read(600);
                }
                const QString realSnap =
                    FileHistory::save(projectRoot, QDir(projectRoot).absoluteFilePath(realPath),
                                      realBefore, false, &error);
                if (realSnap.isEmpty())
                    qWarning("UI снимок правки не записался: %s", qUtf8Printable(error));

                // Длинный путь файла, которого на диске нет: проверяется, что
                // строка списка обрезает путь, а не растягивает колонку.
                const QString longPath = QStringLiteral(
                    "src/ai/very/deeply/nested/directory/structure/with/a/rather/long/"
                    "file_name_that_should_not_stretch_the_list.cpp");
                const QString longSnap = FileHistory::save(
                    projectRoot, QDir(projectRoot).absoluteFilePath(longPath),
                    QByteArrayLiteral("// файла до правки не было\n"), true, &error);
                if (longSnap.isEmpty())
                    qWarning("UI снимок длинного пути не записался: %s", qUtf8Printable(error));

                const QJsonObject meta{
                    {QStringLiteral("title"), QStringLiteral("Смоук вёрстки правок хода")},
                    {QStringLiteral("updated"),
                     QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
                    {QStringLiteral("tokens"), 1234},
                };
                const QJsonArray feed{
                    QJsonObject{
                        {QStringLiteral("kind"), QStringLiteral("user")},
                        {QStringLiteral("text"), QStringLiteral("поправь разметку панели")}},
                    QJsonObject{{QStringLiteral("kind"), QStringLiteral("tool")},
                                {QStringLiteral("text"), QString()},
                                {QStringLiteral("tool"), QStringLiteral("edit_file")},
                                {QStringLiteral("toolMs"), 120},
                                {QStringLiteral("toolOk"), true},
                                {QStringLiteral("toolSummary"), QStringLiteral("1 правка")},
                                {QStringLiteral("undo"),
                                 QJsonObject{{QStringLiteral("path"), realPath},
                                             {QStringLiteral("snapshot"), realSnap},
                                             {QStringLiteral("stamp"), QStringLiteral("12:00")}}}},
                    QJsonObject{{QStringLiteral("kind"), QStringLiteral("tool")},
                                {QStringLiteral("text"), QString()},
                                {QStringLiteral("tool"), QStringLiteral("write_file")},
                                {QStringLiteral("toolMs"), 90},
                                {QStringLiteral("toolOk"), true},
                                {QStringLiteral("toolSummary"), QStringLiteral("создан")},
                                {QStringLiteral("undo"),
                                 QJsonObject{{QStringLiteral("path"), longPath},
                                             {QStringLiteral("snapshot"), longSnap},
                                             {QStringLiteral("stamp"), QStringLiteral("12:01")}}}},
                    QJsonObject{{QStringLiteral("kind"), QStringLiteral("assistant")},
                                {QStringLiteral("text"), QStringLiteral("готово")}},
                };
                const QString id = QStringLiteral("ui-probe-writes");
                if (!ChatThreads::write(id,
                                        QJsonObject{{QStringLiteral("meta"), meta},
                                                    {QStringLiteral("messages"), feed}},
                                        &error))
                    qWarning("UI разговор правок не записался: %s", qUtf8Printable(error));
                if (!chat->openThread(id))
                    qWarning("UI разговор правок не открылся");
                QTest::qWait(300);
                openHook("openTurnWritesSheet");
                inspect("UI-WRITES",
                        {QStringLiteral("turnWritesSheet"), QStringLiteral("turnWritesList"),
                         QStringLiteral("turnWritesPathLabel"),
                         QStringLiteral("turnWritesDiffPane"), QStringLiteral("turnWritesDiff"),
                         QStringLiteral("turnWritesRevert")});
                closeSheet("turnWritesSheet");
            };

            // «Разговоры»: строки с заголовком, датой, токенами и кнопками,
            // отбор по проекту, окно переименования.
            auto runChatThreads = [&]() {
                QString error;
                // Чужой корень: он есть только строкой в шапке файла, поэтому
                // каталога не требует — проверяется подпись «проект: …».
                const QString foreignRoot =
                    QDir(controller.projectPath())
                        .absoluteFilePath(QStringLiteral("../ui-probe-project"));
                for (int i = 0; i < 4; ++i) {
                    const QString id = QStringLiteral("ui-probe-thread-%1").arg(i);
                    QJsonObject meta{
                        // Первый заголовок длинный: он и проверяет обрезку.
                        {QStringLiteral("title"),
                         i == 0 ? QStringLiteral("Очень длинный заголовок разговора, который "
                                                 "не должен растягивать узкую колонку окна")
                                : QStringLiteral("Разговор %1").arg(i + 1)},
                        {QStringLiteral("updated"),
                         QDateTime::currentDateTimeUtc().addDays(-i).toString(Qt::ISODate)},
                        // Нулевой итог у второго: строка «ток.» не должна висеть.
                        {QStringLiteral("tokens"), i == 1 ? 0 : 900 * (i + 1)},
                    };
                    // Третий — из другого проекта, у второго поля нет вовсе
                    // (файл старше): такие видны всегда, остальные — по отбору.
                    if (i == 2)
                        meta.insert(QStringLiteral("project"), foreignRoot);
                    else if (i != 1)
                        meta.insert(QStringLiteral("project"), controller.projectPath());
                    const QJsonArray feed{
                        QJsonObject{
                            {QStringLiteral("kind"), QStringLiteral("user")},
                            {QStringLiteral("text"), QStringLiteral("вопрос %1").arg(i + 1)}},
                    };
                    if (!ChatThreads::write(id,
                                            QJsonObject{{QStringLiteral("meta"), meta},
                                                        {QStringLiteral("messages"), feed}},
                                            &error))
                        qWarning("UI разговор %s не записался: %s", qUtf8Printable(id),
                                 qUtf8Printable(error));
                }
                openHook("openThreadsSheet");
                QObject *sheet = root->findChild<QObject *>(QStringLiteral("threadsSheet"));
                // Чужие разговоры — по кнопке «все проекты»: без неё две строки
                // из четырёх в списке не появятся, и подпись проекта не проверить.
                if (sheet)
                    sheet->setProperty("allProjects", true);
                QTest::qWait(300);
                inspect("UI-THREADS",
                        {QStringLiteral("threadsSheet"), QStringLiteral("threadsList"),
                         QStringLiteral("threadTitleLabel"), QStringLiteral("threadTokensLabel"),
                         QStringLiteral("threadUpdatedLabel"), QStringLiteral("threadProjectLabel"),
                         QStringLiteral("threadsScope"), QStringLiteral("threadRename"),
                         QStringLiteral("threadOpen"), QStringLiteral("threadRemove"),
                         QStringLiteral("threadNew")});
                // Окно переименования — та же дорожка, что у кнопки строки:
                // поле имени с кнопкой проверяются геометрией.
                if (sheet && !QMetaObject::invokeMethod(
                                 sheet, "startRename",
                                 Q_ARG(QVariant, QVariant(QStringLiteral("ui-probe-thread-3")))))
                    qWarning("UI startRename не позвался");
                QTest::qWait(400);
                inspect("UI-THREADS-NAME", {QStringLiteral("threadRenameDialog"),
                                            QStringLiteral("threadRenameField")});
                closeSheet("threadRenameDialog");
                closeSheet("threadsSheet");
            };

            // Вложения в пузыре вопроса и полоска незавершённого хода: строка
            // хранит пути (Message::attachments), а файл треда — рабочий диалог
            // шага (meta.turn). Видно это только в ленте и композере, поэтому
            // проверка здесь: миниатюра, обрезанное имя файла и две кнопки.
            auto runChatAttach = [&]() {
                QString error;
                const QDir dir(qEnvironmentVariable("CHUI_HISTORY_DIR"));
                // Каталога смоука могло ещё не быть: ChatThreads создаёт его при
                // первой записи, а картинка пишется до неё.
                QDir().mkpath(dir.path());
                const QString shotPath = dir.absoluteFilePath(QStringLiteral("ui-probe-shot.png"));
                QImage shot(64, 64, QImage::Format_RGB32);
                shot.fill(QColor(40, 44, 52));
                for (int y = 0; y < 64; y += 8) {
                    for (int x = 0; x < 64; x += 8)
                        shot.setPixel(x, y, qRgb(200, 190, 60));
                }
                if (!shot.save(shotPath, "PNG"))
                    qWarning("UI картинка вложения не записалась: %s", qUtf8Printable(shotPath));
                const QString notePath = dir.absoluteFilePath(QStringLiteral("ui-probe-notes.txt"));
                if (QFile note(notePath); note.open(QIODevice::WriteOnly))
                    note.write("// вложение-файл\n");

                const QJsonArray attachments{
                    QJsonObject{{QStringLiteral("name"), QStringLiteral("ui-probe-shot.png")},
                                {QStringLiteral("path"), shotPath},
                                {QStringLiteral("type"), QStringLiteral("image")},
                                {QStringLiteral("width"), 64},
                                {QStringLiteral("height"), 64},
                                {QStringLiteral("tokens"), 1200}},
                    QJsonObject{{QStringLiteral("name"),
                                 QStringLiteral("very_long_attachment_name_that_should_"
                                                "elide_in_the_bubble.txt")},
                                {QStringLiteral("path"), notePath},
                                {QStringLiteral("type"), QStringLiteral("file")}},
                };
                const QJsonObject meta{
                    {QStringLiteral("title"), QStringLiteral("Смоук вложений и продолжения")},
                    {QStringLiteral("updated"),
                     QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
                    {QStringLiteral("tokens"), 640},
                    // Незавершённый ход: рабочий диалог шага уже есть (вызов и
                    // ответ инструмента), а ответа модели ещё нет.
                    {
                        QStringLiteral("turn"),
                        QJsonObject{
                            {QStringLiteral("row"), 0},
                            {QStringLiteral("steps"),
                             QJsonArray{
                                 QJsonObject{
                                     {QStringLiteral("role"), QStringLiteral("assistant")},
                                     {QStringLiteral("content"), QString()},
                                     {QStringLiteral("tool_calls"),
                                      QJsonArray{QJsonObject{
                                          {QStringLiteral("id"), QStringLiteral("call_smoke")},
                                          {QStringLiteral("type"), QStringLiteral("function")},
                                          {QStringLiteral("function"),
                                           QJsonObject{
                                               {QStringLiteral("name"),
                                                QStringLiteral("read_file")},
                                               {QStringLiteral("arguments"),
                                                QStringLiteral("{\"path\":\"notes.txt\"}")}}}}}}},
                                 QJsonObject{
                                     {QStringLiteral("role"), QStringLiteral("tool")},
                                     {QStringLiteral("tool_call_id"), QStringLiteral("call_smoke")},
                                     {QStringLiteral("content"),
                                      QStringLiteral("// вложение-файл")}},
                             }}},
                    }};
                const QJsonArray feed{
                    QJsonObject{
                        {QStringLiteral("kind"), QStringLiteral("user")},
                        {QStringLiteral("text"), QStringLiteral("что на картинке и в заметках?")},
                        {QStringLiteral("attachments"), attachments}},
                    QJsonObject{
                        {QStringLiteral("kind"), QStringLiteral("tool")},
                        {QStringLiteral("text"), QString()},
                        {QStringLiteral("tool"), QStringLiteral("read_file")},
                        {QStringLiteral("toolMs"), 12},
                        {QStringLiteral("toolOk"), true},
                        {QStringLiteral("toolSummary"), QStringLiteral("ui-probe-notes.txt")}},
                };
                const QString id = QStringLiteral("ui-probe-attach");
                if (!ChatThreads::write(id,
                                        QJsonObject{{QStringLiteral("meta"), meta},
                                                    {QStringLiteral("messages"), feed}},
                                        &error))
                    qWarning("UI разговор вложений не записался: %s", qUtf8Printable(error));
                if (!chat->openThread(id))
                    qWarning("UI разговор вложений не открылся");
                QTest::qWait(300);
                // Вопрос — первая строка: лента прилипла к низу, и без возврата
                // наверх её делегата (с чипами) просто нет.
                if (QObject *log = root->findChild<QObject *>(QStringLiteral("chatLog"))) {
                    log->setProperty("contentY", 0);
                    QTest::qWait(400);
                }
                inspect("UI-ATTACH",
                        {QStringLiteral("questionAttachments"), QStringLiteral("chatResumeBanner"),
                         QStringLiteral("chatResumeTurn"), QStringLiteral("chatDropResume"),
                         QStringLiteral("chatInput")});
            };

            // Подтверждение вызова (доступ «спрашивать по одному вызову»): та же
            // карточка, что у вопроса, но с шапкой «подтверждение вызова».
            // Открываем разговор из файла: форма и кнопки — настоящие, а
            // живой агент для проверки вёрстки не нужен.
            auto runChatApproval = [&]() {
                QString error;
                const QJsonObject meta{
                    {QStringLiteral("title"), QStringLiteral("Смоук подтверждения вызова")},
                    {QStringLiteral("updated"),
                     QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
                    {QStringLiteral("tokens"), 210},
                };
                const QJsonArray feed{
                    QJsonObject{{QStringLiteral("kind"), QStringLiteral("user")},
                                {QStringLiteral("text"), QStringLiteral("поправь шапку панели")}},
                    QJsonObject{{
                        {QStringLiteral("kind"), QStringLiteral("prompt")},
                        {QStringLiteral("text"),
                         QStringLiteral("Разрешить вызов? run_command · "
                                        "ctest --test-dir build -R TestChatController")},
                        {QStringLiteral("promptOptions"),
                         QJsonArray{QStringLiteral("Разрешить"), QStringLiteral("Отклонить")}},
                        {QStringLiteral("promptApproval"), true},
                    }},
                };
                const QString id = QStringLiteral("ui-probe-approval");
                if (!ChatThreads::write(id,
                                        QJsonObject{{QStringLiteral("meta"), meta},
                                                    {QStringLiteral("messages"), feed}},
                                        &error))
                    qWarning("UI разговор подтверждения не записался: %s", qUtf8Printable(error));
                if (!chat->openThread(id))
                    qWarning("UI разговор подтверждения не открылся");
                QTest::qWait(300);
                // Карточка — последняя строка ленты, но проверяем с низу: она
                // там же, где её увидит человек, когда вызов попросит разрешения.
                // Варианты меряем по Flow (promptOptions — это Repeater: у него
                // размера нет вовсе, и проверка геометрии дала бы 0x0).
                inspect("UI-APPROVAL",
                        {QStringLiteral("promptHeader"), QStringLiteral("promptQuestion"),
                         QStringLiteral("promptOptionsFlow"), QStringLiteral("promptAnswer"),
                         QStringLiteral("promptSubmit"), QStringLiteral("promptSkip")});
            };

            // Статусбар: счётчики диагностики и ход агента в одном ряду. Якорь
            // у ⓘ один, поэтому счётчики обязаны уступать место ходу: раньше
            // цифры «0 ⚠ 898» ложились поверх значков стадий.
            auto runStatus = [&]() {
                const QString file =
                    QDir(controller.projectPath()).absoluteFilePath(QStringLiteral("src/main.cpp"));
                controller.diagnostics()->setFileDiagnostics(
                    file, {QVariantMap{{QStringLiteral("line"), 10},
                                       {QStringLiteral("character"), 0},
                                       {QStringLiteral("severity"), 1},
                                       {QStringLiteral("message"), QStringLiteral("смоук: ошибка")},
                                       {QStringLiteral("source"), QStringLiteral("clangd")}},
                           QVariantMap{
                               {QStringLiteral("line"), 12},
                               {QStringLiteral("character"), 4},
                               {QStringLiteral("severity"), 2},
                               {QStringLiteral("message"), QStringLiteral("смоук: предупреждение")},
                               {QStringLiteral("source"), QStringLiteral("clangd")}}});
                QTest::qWait(200);
                // Ход агента без сети: стадия «инструмент» и висящая карточка
                // вопроса — ровно то состояние, в котором статусбар занят.
                qputenv("CHUI_DEBUG_AI_FEED", "prompt");
                chat->debugSeedFeed();
                qunsetenv("CHUI_DEBUG_AI_FEED");
                inspect("UI-STATUS",
                        {QStringLiteral("statusDiagnostics"), QStringLiteral("statusPhase"),
                         QStringLiteral("statusTurn"), QStringLiteral("statusInfo")});
                chat->clear();
                controller.diagnostics()->clearAll();
            };

            // Профили провайдеров (TASKS.md, P2.6): ключ, база и модель вместе.
            // Своя сцена, а не часть «chat»: проверяется другое окно — раздел AI
            // в настройках, — и оба профиля должны быть уже сохранены.
            auto runAiProfile = [&]() {
                // Два разных сервера: у второго нет ключа (локальный Ollama) —
                // именно этот случай раньше требовал правки базы руками.
                chat->applySettings(QStringLiteral("smoke-deepseek-key"),
                                    QStringLiteral("https://api.deepseek.com"),
                                    QStringLiteral("deepseek-flash"), 0, -1);
                chat->saveProfile(QStringLiteral("DeepSeek"));
                chat->applySettings(QString(), QStringLiteral("http://127.0.0.1:11434"),
                                    QStringLiteral("qwen3:8b"), 0, -1);
                chat->saveProfile(QStringLiteral("Ollama"));
                chat->setProfile(QStringLiteral("DeepSeek"));
                openHook("openAiSettings");
                // Переключатель, подпись «куда ведёт», список профилей с двумя
                // кнопками и поле имени — то, что иначе видно только глазом.
                inspect("UI-AIPROFILE",
                        {QStringLiteral("aiProfilePill"), QStringLiteral("aiProfileSummary"),
                         QStringLiteral("aiProfileRow"), QStringLiteral("aiProfileApply"),
                         QStringLiteral("aiProfileRemove"), QStringLiteral("aiProfileName"),
                         QStringLiteral("aiProfileSave")});
                closeSheet("settingsDialog");
            };

            // Карточка сетевого инструмента: шапка с длинной сводкой, текст
            // под ней и пометка об обрезке — тем же путём, что шаг агента, но
            // без сети.
            auto runChatTools = [&]() {
                chat->debugSeedFeed();
                const QString url = QStringLiteral(
                    "https://example.com/very/long/path/to/an/article/that/keeps/going/and/"
                    "going/with?a=query&b=more#fragment");
                const int row =
                    chat->debugToolResult(QStringLiteral("web_fetch"),
                                          QStringLiteral("url: %1\nhttp/2 · text/html · 336 КБ\n\n"
                                                         "…(тело обрезано по потолку)\n")
                                              .arg(url),
                                          627, true);
                if (row < 0)
                    qWarning("UI карточка web_fetch не добавилась");
                QTest::qWait(300);
                // Развёрнутая карточка: текст под шапкой виден только так.
                chat->toggleTool(row);
                QTest::qWait(300);
                if (QObject *log = root->findChild<QObject *>(QStringLiteral("chatLog"))) {
                    // Карточка — последняя строка: без низа ленты её делегат
                    // останется в кэше и проверять будет нечего.
                    QMetaObject::invokeMethod(log, "positionViewAtEnd");
                    QTest::qWait(400);
                }
                inspect("UI-TOOLS",
                        {QStringLiteral("toolCardHeader"), QStringLiteral("toolCardName"),
                         QStringLiteral("toolCardBody")});
            };

            // Палитра команд: поле поиска и строки с заголовком, разделом и
            // сочетанием клавиш — обрезку и подсветку выбора видно только глазами.
            auto runPalette = [&]() {
                openHook("openCommandPalette");
                QObject *palette = root->findChild<QObject *>(QStringLiteral("commandPalette"));
                if (!palette) {
                    qWarning("UI палитра commandPalette не найдена");
                } else if (!QMetaObject::invokeMethod(
                               palette, "search",
                               Q_ARG(QVariant, QVariant(QStringLiteral("сохр"))))) {
                    qWarning("UI search палитры не позвался");
                }
                QTest::qWait(400);
                inspect("UI-PALETTE", {QStringLiteral("commandPaletteField"),
                                       QStringLiteral("commandPaletteList")});
            };

            // Палитра файлов с префиксами: подсказка режима в поле и строки, где
            // имя с подписью (каталог, контейнер, «файл:строка») не должны
            // наезжать друг на друга — обрезку видно только глазами.
            auto runFilePalette = [&]() {
                openHook("openFilePalette");
                // Запрос — из CHUI_DEBUG_FILE_PALETTE, чтобы тем же сценарием
                // проверить каждый режим (:@#); по умолчанию — имя файла.
                QString query = qEnvironmentVariable("CHUI_DEBUG_FILE_PALETTE");
                if (query.isEmpty())
                    query = QStringLiteral("main");
                // `:` и `@` смотрят на активный файл: без открытого документа они
                // только скажут, что его нет, и режим остался бы непроверенным.
                if (query.startsWith(QLatin1Char(':')) || query.startsWith(QLatin1Char('@'))) {
                    controller.openPath(
                        QDir(controller.projectPath())
                            .absoluteFilePath(QStringLiteral("src/app/FilePaletteModel.cpp")));
                    QTest::qWait(300);
                }
                QObject *palette = root->findChild<QObject *>(QStringLiteral("filePalette"));
                if (!palette) {
                    qWarning("UI палитра filePalette не найдена");
                } else if (!QMetaObject::invokeMethod(palette, "search",
                                                      Q_ARG(QVariant, QVariant(query)))) {
                    qWarning("UI search палитры файлов не позвался");
                }
                QTest::qWait(400);
                if (FilePaletteModel *model = controller.filePalette()) {
                    qInfo("UI-FILEPALETTE режим=%s строк=%d заметка=%s",
                          qUtf8Printable(model->modeName()), model->count(),
                          qUtf8Printable(model->note()));
                    for (int i = 0; i < qMin(model->count(), 3); ++i)
                        qInfo("UI-FILEPALETTE  строка %d: %s | %s", i,
                              qUtf8Printable(
                                  model->rowAt(i).value(QStringLiteral("name")).toString()),
                              qUtf8Printable(
                                  model->rowAt(i).value(QStringLiteral("dir")).toString()));
                }
                inspect("UI-FILEPALETTE",
                        {QStringLiteral("filePaletteField"), QStringLiteral("filePaletteList"),
                         QStringLiteral("filePaletteNote")});
            };

            // История сессии: недавние файлы и возврат закрытой вкладки.
            // История набирается живыми действиями (открыть, поставить каретку,
            // закрыть) — попап показывает строки, а возврат ставит каретку на
            // то же место, где вкладку закрыли.
            auto runRecent = [&]() {
                const QString projectRoot = controller.projectPath();
                const QStringList files{QStringLiteral("src/app/ApplicationController.cpp"),
                                        QStringLiteral("src/app/RecentFilesModel.cpp"),
                                        QStringLiteral("src/main.cpp")};
                for (const QString &rel : files) {
                    controller.openPath(QDir(projectRoot).absoluteFilePath(rel));
                    QTest::qWait(200);
                }
                // Каретка — хуком Main.qml: в offscreen её не поставить ни мышью,
                // ни клавиатурой, а без неё истории нечего помнить.
                if (!QMetaObject::invokeMethod(root, "gotoPlace", Q_ARG(QVariant, QVariant(30)),
                                               Q_ARG(QVariant, QVariant(7))))
                    qWarning("UI gotoPlace не позвался");
                QTest::qWait(300);

                const QString lastName = controller.activeFileName();
                controller.closeTab(controller.tabCount() - 1);
                QTest::qWait(200);
                QMetaObject::invokeMethod(root, "reopenClosedTab");
                QTest::qWait(400);
                // Каретка после возврата — то, ради чего место и запоминалось.
                QString caret = QStringLiteral("нет редактора");
                if (QObject *editor = root->findChild<QObject *>(QStringLiteral("codeEditor"))) {
                    caret = QStringLiteral("%1:%2")
                                .arg(editor->property("cursorLine").toInt())
                                .arg(editor->property("cursorColumn").toInt());
                }
                qInfo("UI-RECENT вернули=%s (было %s) каретка=%s закрытых=%d",
                      qUtf8Printable(controller.activeFileName()), qUtf8Printable(lastName),
                      qUtf8Printable(caret), controller.recent()->closedCount());

                // Ещё одно закрытие: попап должен показать историю целиком.
                controller.closeTab(controller.tabCount() - 1);
                QTest::qWait(200);
                openHook("openRecentFiles");
                QObject *palette = root->findChild<QObject *>(QStringLiteral("recentPalette"));
                const QString query = qEnvironmentVariable("CHUI_DEBUG_RECENT");
                if (!palette) {
                    qWarning("UI попап recentPalette не найден");
                } else if (!query.isEmpty()) {
                    QMetaObject::invokeMethod(palette, "search", Q_ARG(QVariant, QVariant(query)));
                }
                QTest::qWait(300);
                if (RecentFilesModel *model = controller.recent()) {
                    qInfo("UI-RECENT строк=%d заметка=%s", model->count(),
                          qUtf8Printable(model->note()));
                    for (int i = 0; i < qMin(model->count(), 3); ++i)
                        qInfo("UI-RECENT  строка %d: %s | %s", i,
                              qUtf8Printable(
                                  model->rowAt(i).value(QStringLiteral("name")).toString()),
                              qUtf8Printable(
                                  model->rowAt(i).value(QStringLiteral("dir")).toString()));
                }
                inspect("UI-RECENT", {QStringLiteral("recentPaletteField"),
                                      QStringLiteral("recentPaletteList")});
            };

            // «Вкладка и диск»: буфер правит сам сценарий и только в памяти
            // (на диск ничего не пишется) — в окне видны колонки номеров обеих
            // сторон, знаки и перенос длинной строки. В конце — возврат к
            // диску: он же и проверка, что после возврата дифф сходится.
            auto runDiskDiff = [&]() {
                const QString path =
                    QDir(controller.projectPath())
                        .absoluteFilePath(QStringLiteral("src/document/LineDiff.cpp"));
                controller.openPath(path);
                QTest::qWait(300);
                if (CodeDocument *document = controller.activeDocument()) {
                    QTextCursor cursor(document->textDocument());
                    // Две правки в разных местах: у начала и у конца файла — в
                    // окне должно быть два участка, а не один общий блок.
                    cursor.setPosition(0);
                    cursor.insertText(QStringLiteral("// строка есть только во вкладке\n"));
                    cursor.movePosition(QTextCursor::End);
                    cursor.insertText(QStringLiteral("// и ещё одна — тоже только в буфере\n"));
                }
                QTest::qWait(200);
                if (!QMetaObject::invokeMethod(root, "openDiskDiffSheet"))
                    qWarning("UI хук openDiskDiffSheet не найден");
                QTest::qWait(900);
                if (DiskDiffModel *diff = controller.diskDiff()) {
                    qInfo("UI-DISKDIFF строк=%d +%d -%d участков=%d заметка=%s", diff->count(),
                          diff->added(), diff->removed(), diff->hunks(),
                          qUtf8Printable(diff->note()));
                    for (int i = 0; i < qMin(diff->count(), 6); ++i) {
                        const QVariantMap row = diff->rowAt(i);
                        qInfo("UI-DISKDIFF  %s %d/%d %s",
                              qUtf8Printable(row.value(QStringLiteral("kind")).toString()),
                              row.value(QStringLiteral("oldLine")).toInt(),
                              row.value(QStringLiteral("newLine")).toInt(),
                              qUtf8Printable(row.value(QStringLiteral("text")).toString()));
                    }
                }
                inspect("UI-DISKDIFF",
                        {QStringLiteral("diskDiffPath"), QStringLiteral("diskDiffCounts"),
                         QStringLiteral("diskDiffNote"), QStringLiteral("diskDiffPane"),
                         QStringLiteral("diskDiffList"), QStringLiteral("diskDiffRevert")});
                // Возврат: вкладка перечитывает файл, дифф сходится, а сам файл
                // на диске не меняется — правка жила только в буфере.
                if (controller.revertToDisk()) {
                    QTest::qWait(200);
                    qInfo("UI-DISKDIFF возврат: строк=%d заметка=%s",
                          controller.diskDiff()->count(),
                          qUtf8Printable(controller.diskDiff()->note()));
                } else {
                    qWarning("UI-DISKDIFF возврат к диску не выполнился");
                }
                closeSheet("diskDiffSheet");
            };

            // «Показать в дереве»: глубокий файл проекта раскрывается вместе с
            // родителями — видны строки дерева (до и после) и нет подсказки
            // панели; затем файл вне корня — подсказка говорит об этом словами.
            auto runReveal = [&]() {
                const QString projectRoot = controller.projectPath();
                controller.openPath(
                    QDir(projectRoot).absoluteFilePath(QStringLiteral("src/ai/FileTools.cpp")));
                QTest::qWait(300);
                auto rows = [&]() -> QVariant {
                    QObject *view = root->findChild<QObject *>(QStringLiteral("treeView"));
                    return view ? view->property("rows") : QVariant();
                };
                const QVariant before = rows();
                if (!QMetaObject::invokeMethod(root, "revealActiveFile"))
                    qWarning("UI хук revealActiveFile не найден");
                QTest::qWait(600);
                qInfo("UI-REVEAL строк %s -> %s", qUtf8Printable(before.toString()),
                      qUtf8Printable(rows().toString()));
                QObject *note = root->findChild<QObject *>(QStringLiteral("projectNote"));
                qInfo("UI-REVEAL подсказка=%s выбрано=%s",
                      qUtf8Printable(note ? note->property("text").toString()
                                          : QStringLiteral("нет строки подсказки")),
                      qUtf8Printable(controller.activeFileName()));

                // Файл вне корня проекта: путь в дереве не покажется, но
                // подсказка панели должна сказать об этом словами — длинная
                // строка обязана переноситься, а не вылезать за панель.
                const QString outside =
                    QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("вне-проекта.cpp"));
                {
                    QFile file(outside);
                    if (file.open(QIODevice::WriteOnly))
                        file.write("// не проекта\n");
                }
                QVariant reason;
                if (QObject *panel = root->findChild<QObject *>(QStringLiteral("projectPanel"))) {
                    if (!QMetaObject::invokeMethod(panel, "revealPath",
                                                   Q_RETURN_ARG(QVariant, reason),
                                                   Q_ARG(QVariant, QVariant(outside))))
                        qWarning("UI revealPath не позвался");
                } else {
                    qWarning("UI панель projectPanel не найдена");
                }
                QTest::qWait(300);
                qInfo("UI-REVEAL вне корня: %s (подсказка=%s)", qUtf8Printable(reason.toString()),
                      qUtf8Printable(note ? note->property("text").toString() : QString()));
                QFile::remove(outside);

                inspect("UI-REVEAL", {QStringLiteral("treeView"), QStringLiteral("projectNote")});
            };

            // Проводник помнит раскрытие: раскрываем папки, пишем tree.json,
            // сворачиваем всё и восстанавливаем — числами строк, а не обещанием.
            auto runTree = [&]() {
                QObject *view = root->findChild<QObject *>(QStringLiteral("treeView"));
                QObject *panel = root->findChild<QObject *>(QStringLiteral("projectPanel"));
                if (!view || !panel) {
                    qWarning("UI-дерево или панель проводника не найдены");
                    return;
                }
                // Делегаты рождаются на кадре: без отрисовки в offscreen строк в
                // виде нет, и любые числа по ним — ноль.
                auto rows = [&]() -> QVariant {
                    win->grabWindow();
                    QTest::qWait(250);
                    return view->property("rows");
                };
                auto note = [&]() -> QString {
                    QObject *label = root->findChild<QObject *>(QStringLiteral("projectNote"));
                    return label ? label->property("text").toString()
                                 : QStringLiteral("нет строки");
                };

                const QString projectRoot = controller.projectPath();
                FileTreeModel *model = controller.fileTree();
                // QFileSystemModel грузит каталог в фоне: без ожидания индекса
                // корня в дереве нет ни одной строки и проверять нечего.
                QElapsedTimer loading;
                loading.start();
                while (!model->projectIndex().isValid() && loading.elapsed() < 10000)
                    QTest::qWait(100);
                qInfo("UI-TREE модель: корень=%s индекс корня=%d строк в корне=%d (ждали %lld мс)",
                      qUtf8Printable(model->rootPath()), int(model->projectIndex().isValid()),
                      model->rowCount(model->projectIndex()), loading.elapsed());
                controller.openPath(
                    QDir(projectRoot).absoluteFilePath(QStringLiteral("src/ai/FileTools.cpp")));
                QTest::qWait(300);
                QMetaObject::invokeMethod(root, "revealActiveFile");
                QTest::qWait(700);
                const QVariant expandedRows = rows();
                qInfo("UI-TREE подсказка раскрытия=%s", qUtf8Printable(note()));

                // Запоминаем — и сами же читаем записанное: файл виден глазами.
                if (!QMetaObject::invokeMethod(panel, "saveTreeStateNow"))
                    qWarning("UI saveTreeStateNow не позвался");
                QTest::qWait(300);
                const QVariantMap saved = controller.treeState(projectRoot);
                qInfo(
                    "UI-TREE строк при раскрытии=%s записано раскрытых=%s выбрано=%s прокрутка=%s",
                    qUtf8Printable(expandedRows.toString()),
                    qUtf8Printable(
                        QString::number(saved.value(QStringLiteral("expanded")).toList().size())),
                    qUtf8Printable(saved.value(QStringLiteral("selected")).toString()),
                    qUtf8Printable(saved.value(QStringLiteral("scrollRow")).toString()));
                qInfo("UI-TREE раскрытые пути: %s",
                      qUtf8Printable(saved.value(QStringLiteral("expanded"))
                                         .toStringList()
                                         .join(QStringLiteral(", "))));

                // Свернули всё — строк стало меньше: от самого нижнего ряда к
                // верхнему, иначе индексы раскрытых строк съезжают на ходу.
                for (int r = view->property("rows").toInt() - 1; r >= 0; --r) {
                    bool expanded = false;
                    QMetaObject::invokeMethod(view, "isExpanded", Q_RETURN_ARG(bool, expanded),
                                              Q_ARG(int, r));
                    if (expanded)
                        QMetaObject::invokeMethod(view, "collapse", Q_ARG(int, r));
                }
                QTest::qWait(400);
                const QVariant collapsedRows = rows();

                // ...и восстановили: строки вернулись. Состояние возвращаем из
                // прочитанного: само сворачивание уже записало пустое раскрытие
                // (таково поведение — дерево запоминается таким, какое есть).
                controller.saveTreeState(projectRoot, saved);
                QMetaObject::invokeMethod(panel, "restoreTreeState");
                QTest::qWait(2000);
                // Первый замер сразу после восстановления, а не только через
                // секунду: видно, доезжают ли строки с задержкой.
                const QVariant restoredRows = rows();
                QTest::qWait(1000);
                // Что раскрыто после восстановления — по снимку самой панели:
                // число строк зависит ещё и от того, сколько каталогов модель
                // успела загрузить в фоне.
                QVariant afterRestore;
                if (QMetaObject::invokeMethod(panel, "treeStateNow",
                                              Q_RETURN_ARG(QVariant, afterRestore)))
                    qInfo("UI-TREE раскрыто после восстановления: %s",
                          qUtf8Printable(afterRestore.toMap()
                                             .value(QStringLiteral("expanded"))
                                             .toStringList()
                                             .join(QStringLiteral(", "))));
                qInfo("UI-TREE строк свёрнуто=%s после восстановления=%s (через секунду %s) "
                      "выбрано=%s",
                      qUtf8Printable(collapsedRows.toString()),
                      qUtf8Printable(restoredRows.toString()), qUtf8Printable(rows().toString()),
                      qUtf8Printable(panel->property("selectedPath").toString()));

                // Цель броска: строка под курсором (у файла — его каталог), а
                // пустое место под строками — корень проекта.
                QVariant rowTarget;
                QVariant emptyTarget;
                const int belowRows = view->property("height").toInt() - 2;
                if (!QMetaObject::invokeMethod(panel, "dropTargetAt",
                                               Q_RETURN_ARG(QVariant, rowTarget),
                                               Q_ARG(QVariant, QVariant(2))) ||
                    !QMetaObject::invokeMethod(panel, "dropTargetAt",
                                               Q_RETURN_ARG(QVariant, emptyTarget),
                                               Q_ARG(QVariant, QVariant(belowRows))))
                    qWarning("UI dropTargetAt не позвался");
                qInfo("UI-TREE цель броска: строка=%s пустое место=%s",
                      qUtf8Printable(rowTarget.toString()), qUtf8Printable(emptyTarget.toString()));

                inspect("UI-TREE", {QStringLiteral("treeView"), QStringLiteral("treeDropArea")});
            };

            // Перенос и копия броском — во временной папке, чтобы смоюк не
            // трогал файлы проекта. Настоящую мышь в offscreen не провести:
            // QDrag без платформенного drag не начинается и до DropArea не
            // доходит. Поэтому проверяется всё, что идёт ПОСЛЕ события:
            // цель по строке под курсором, перенос, копия, отказ словами,
            // «Вернуть» и подсказка — тот же код, что зовёт DropArea.
            auto runTreeDrag = [&]() {
                QObject *view = root->findChild<QObject *>(QStringLiteral("treeView"));
                QObject *panel = root->findChild<QObject *>(QStringLiteral("projectPanel"));
                if (!view || !panel) {
                    qWarning("UI-дерево или панель проводника не найдены");
                    return;
                }

                const QString base = QStringLiteral("/tmp/chui_ide_debug/drag-project");
                QDir(base).removeRecursively();
                if (!QDir().mkpath(base + QStringLiteral("/aa-target")))
                    qWarning("UI-DRAG не удалось создать каталог проекта");
                const auto write = [](const QString &path) {
                    QFile file(path);
                    if (file.open(QIODevice::WriteOnly))
                        file.write("text\n");
                };
                const QString source = base + QStringLiteral("/source.txt");
                const QString copied = base + QStringLiteral("/copy.txt");
                const QString target = base + QStringLiteral("/aa-target");
                write(source);
                write(copied);

                controller.setProjectPath(base);
                FileTreeModel *model = controller.fileTree();
                QElapsedTimer loading;
                loading.start();
                while (!model->projectIndex().isValid() && loading.elapsed() < 10000)
                    QTest::qWait(100);
                // Делегаты дерева рождаются на кадре.
                win->grabWindow();
                QTest::qWait(400);

                const int rowHeight = qMax(1, panel->property("rowHeight").toInt());
                // Строка по номеру: папки выше файлов, значит строка 0 — aa-target,
                // файлы — ниже. Высота строки одна на всё дерево.
                const auto yOfRow = [&](int row) {
                    // Середина строки: половина высоты — дробная, а не целая.
                    return (row + 0.5) * rowHeight - view->property("contentY").toReal();
                };
                const auto drop = [&](const QStringList &paths, int row, bool copy) {
                    QVariantList list;
                    for (const QString &path : paths)
                        list.append(path);
                    QVariant answer;
                    if (!QMetaObject::invokeMethod(
                            panel, "dropPaths", Q_RETURN_ARG(QVariant, answer),
                            Q_ARG(QVariant, QVariant(list)), Q_ARG(QVariant, QVariant(yOfRow(row))),
                            Q_ARG(QVariant, QVariant(copy))))
                        qWarning("UI dropPaths не позвался");
                    return answer.toString();
                };
                const auto note = [&]() {
                    QObject *label = root->findChild<QObject *>(QStringLiteral("projectNote"));
                    return label ? label->property("text").toString()
                                 : QStringLiteral("нет строки");
                };

                QVariant targetOfRow;
                if (!QMetaObject::invokeMethod(panel, "dropTargetAt",
                                               Q_RETURN_ARG(QVariant, targetOfRow),
                                               Q_ARG(QVariant, QVariant(yOfRow(0)))))
                    qWarning("UI dropTargetAt не позвался");
                qInfo("UI-DRAG строк=%d строка 0 -> цель=%s (ждали %lld мс)",
                      view->property("rows").toInt(), qUtf8Printable(targetOfRow.toString()),
                      loading.elapsed());

                // Перенос на строку папки: файл уезжает, подсказка говорит
                // словами, а в записи отмены лежит именно перенос.
                const QString movedNote = drop({source}, 0, false);
                qInfo("UI-DRAG перенос: подсказка=%s на диске в цели=%d на старом месте=%d"
                      " запись=%s строк=%d",
                      qUtf8Printable(movedNote),
                      int(QFileInfo::exists(target + QStringLiteral("/source.txt"))),
                      int(QFileInfo::exists(source)), qUtf8Printable(model->undoKind()),
                      model->undoCount());
                inspect("UI-DRAG", {QStringLiteral("undoRow"), QStringLiteral("undoLabel"),
                                    QStringLiteral("projectNote")});

                // «Вернуть»: обратный перенос, и второго возврата уже нет.
                const bool back = model->undoLast();
                QTest::qWait(200);
                qInfo("UI-DRAG вернуть: %d файл на месте=%d в цели=%d запись=%d", int(back),
                      int(QFileInfo::exists(source)),
                      int(QFileInfo::exists(target + QStringLiteral("/source.txt"))),
                      model->undoCount());

                // Копия (Ctrl при броске): источник цел, копия появилась, а
                // отменять её не обещано — записи нет.
                const QString copyNote = drop({copied}, 0, true);
                qInfo("UI-DRAG копия: подсказка=%s источник=%d в цели=%d запись=%d",
                      qUtf8Printable(copyNote), int(QFileInfo::exists(copied)),
                      int(QFileInfo::exists(target + QStringLiteral("/copy.txt"))),
                      model->undoCount());

                // Отказ словами: бросок на строку файла — это его же каталог.
                const QString refused = drop({copied}, 1, false);
                QTest::qWait(150);
                qInfo("UI-DRAG отказ: возвращено=[%s] подсказка=%s", qUtf8Printable(refused),
                      qUtf8Printable(note()));

                // Файл извне (проводник ОС): url из DragEvent превращается в
                // путь, копия ложится в папку под курсором, источник остаётся,
                // а настройка решает, открыть ли копию вкладкой.
                const QString outside = QStringLiteral("/tmp/chui_ide_debug/drag-outside.txt");
                write(outside);
                const QStringList localPaths =
                    model->localDropPaths({QUrl::fromLocalFile(outside),
                                           QUrl(QStringLiteral("https://example.com/x.txt"))});
                QVariantList importList;
                for (const QString &path : localPaths)
                    importList.append(path);
                QVariant imported;
                if (!QMetaObject::invokeMethod(panel, "importPaths",
                                               Q_RETURN_ARG(QVariant, imported),
                                               Q_ARG(QVariant, QVariant(importList)),
                                               Q_ARG(QVariant, QVariant(yOfRow(0)))))
                    qWarning("UI importPaths не позвался");
                QTest::qWait(200);
                CodeDocument *shown = controller.activeDocument();
                qInfo("UI-DRAG извне: распознано=%d подсказка=%s в цели=%d источник=%d"
                      " открыто=%s настройка=%d",
                      int(localPaths.size()), qUtf8Printable(imported.toString()),
                      int(QFileInfo::exists(target + QStringLiteral("/drag-outside.txt"))),
                      int(QFileInfo::exists(outside)),
                      qUtf8Printable(shown ? shown->filePath() : QString()),
                      int(controller.editorSettings()
                              .value(QStringLiteral("autoOpenDroppedFile"))
                              .toBool()));
                QFile::remove(outside);

                // Та же строка отмены про удаление и сама кнопка: подпись
                // меняется на корзину, а клик возвращает файл с диска (корзина
                // на offscreen живёт в temp — возврат тот же, что у переноса).
                const int trashed = model->removePaths({copied});
                QTest::qWait(200);
                QObject *undoRow = root->findChild<QObject *>(QStringLiteral("undoRow"));
                QObject *undoLabel = root->findChild<QObject *>(QStringLiteral("undoLabel"));
                QObject *undoButton = root->findChild<QObject *>(QStringLiteral("undoButton"));
                qInfo("UI-DRAG удаление: корзина=%d запись=%s строка видима=%d подпись=%s", trashed,
                      qUtf8Printable(model->undoKind()),
                      undoRow ? int(undoRow->property("visible").toBool()) : -1,
                      qUtf8Printable(undoLabel ? undoLabel->property("text").toString()
                                               : QStringLiteral("нет подписи")));
                if (undoButton && !QMetaObject::invokeMethod(undoButton, "clicked"))
                    qWarning("UI кнопка «Вернуть» не нажалась");
                QTest::qWait(250);
                qInfo("UI-DRAG кнопка «Вернуть»: файл=%d запись=%d", int(QFileInfo::exists(copied)),
                      model->undoCount());

                QDir(base).removeRecursively();
            };
            if (debugUi == QLatin1String("chat") || debugUi == QLatin1String("chat-edit"))
                runChatEdit();
            if (debugUi == QLatin1String("chat") || debugUi == QLatin1String("chat-tools"))
                runChatTools();
            if (debugUi == QLatin1String("palette"))
                runPalette();
            if (debugUi == QLatin1String("file-palette"))
                runFilePalette();
            if (debugUi == QLatin1String("recent"))
                runRecent();
            if (debugUi == QLatin1String("disk-diff"))
                runDiskDiff();
            // Ссылки «файл:строка» в выводе. Мышь в offscreen не провести,
            // поэтому проверяется всё после доставки щелчка: точка по раскладке
            // текста, разбор строки, абсолютный путь и переход каретки на
            // строку — тем же сигналом, что и у мыши. Терминал здесь только
            // проводкой: корень проекта у него тот же, что у панели.
            auto runLinks = [&]() {
                const QString projectRoot = controller.projectPath();
                const QString file =
                    QDir(projectRoot).absoluteFilePath(QStringLiteral("src/app/OutputLinks.cpp"));
                QObject *panel = root->findChild<QObject *>(QStringLiteral("runPanel"));
                if (!panel) {
                    qWarning("UI-LINKS панель «Вывод» не найдена");
                    return;
                }

                // Подставной раннер: настоящего прогона в смоуке нет, а текст
                // должен быть ровно тем, что печатает python.
                QQmlComponent stub(&engine);
                stub.setData(QByteArrayLiteral("import QtQml\n"
                                               "QtObject {\n"
                                               "    property bool running: false\n"
                                               "    property string summary: \"1 failed\"\n"
                                               "    property string commandLine: \"python x.py\"\n"
                                               "    property int exitCode: 1\n"
                                               "    property var failures: []\n"
                                               "    property string output: \"\"\n"
                                               "}\n"),
                             QUrl());
                std::unique_ptr<QObject> runner(stub.create());
                if (!runner) {
                    qWarning("UI-LINKS подставной раннер не создался: %s",
                             qUtf8Printable(stub.errorString()));
                    return;
                }
                const QString text =
                    QStringLiteral("Traceback (most recent call last):\n") +
                    QStringLiteral("  File \"%1\", line 42, in <module>\n").arg(file) +
                    QStringLiteral("NameError: name 'x' is not defined\n");
                runner->setProperty("output", text);
                panel->setProperty("runner", QVariant::fromValue(runner.get()));
                panel->setProperty("visible", true);
                win->grabWindow();
                QTest::qWait(400);

                const int position = int(text.indexOf(file)) + 2;
                QVariant link;
                if (!QMetaObject::invokeMethod(panel, "linkAtPosition",
                                               Q_RETURN_ARG(QVariant, link),
                                               Q_ARG(QVariant, QVariant(position))))
                    qWarning("UI-LINKS linkAtPosition не позвался");
                const QVariantMap map = link.toMap();
                qInfo("UI-LINKS ссылка: путь=%s строка=%d столбец=%d подпись=%s",
                      qUtf8Printable(map.value(QStringLiteral("path")).toString()),
                      map.value(QStringLiteral("line")).toInt(),
                      map.value(QStringLiteral("column")).toInt(),
                      qUtf8Printable(map.value(QStringLiteral("label")).toString()));

                // Щелчок мимо ссылки: пусто — каретка и выделение остаются тексту.
                QVariant away;
                QMetaObject::invokeMethod(panel, "linkAt", Q_RETURN_ARG(QVariant, away),
                                          Q_ARG(QVariant, QVariant(2.0)),
                                          Q_ARG(QVariant, QVariant(2.0)));
                qInfo("UI-LINKS мимо ссылки: пусто=%d", int(away.toMap().isEmpty()));

                // Тот же сигнал, что у щелчка: вкладка открывается, каретка на
                // строке из ссылки.
                if (!map.isEmpty()) {
                    // Параметры сигнала объявлены типами (string, int, int) —
                    // QVariant здесь не подойдёт: QML-функции принимают
                    // QVariant, а объявленный сигнал — нет.
                    const bool fired = QMetaObject::invokeMethod(
                        panel, "linkActivated",
                        Q_ARG(QString, map.value(QStringLiteral("path")).toString()),
                        Q_ARG(int, map.value(QStringLiteral("line")).toInt()),
                        Q_ARG(int, map.value(QStringLiteral("column")).toInt()));
                    QTest::qWait(400);
                    CodeDocument *document = controller.activeDocument();
                    // Каретку читаем у самого редактора: у документа она
                    // отстаёт до ближайшего движения каретки (как в смоуке
                    // «недавние файлы»).
                    QObject *editor = root->findChild<QObject *>(QStringLiteral("codeEditor"));
                    qInfo("UI-LINKS открыто: сигнал=%d вкладок=%d вкладка=%s каретка=%d",
                          int(fired), controller.tabCount(),
                          qUtf8Printable(document ? document->filePath() : QString()),
                          editor ? editor->property("cursorLine").toInt() : -1);
                }

                // Терминал получает тот же корень проекта, что и панель: иначе
                // относительный путь из вывода оболочки считался бы от чужого
                // каталога.
                QObject *terminal = root->findChild<QObject *>(QStringLiteral("terminalItem"));
                qInfo("UI-LINKS терминал: корень=%s",
                      qUtf8Printable(terminal ? terminal->property("projectRoot").toString()
                                              : QStringLiteral("нет элемента")));
                inspect("UI-LINKS", {QStringLiteral("runOutput")});
            };
            if (debugUi == QLatin1String("links"))
                runLinks();
            // Копирование пути и имени: буфер настоящий (на offscreen он живёт в памяти
            // плагина), поэтому текст можно прочитать тем же процессом и напечатать —
            // иначе видно только глазами при вставке.
            auto runCopy = [&]() {
                const QString projectRoot = controller.projectPath();
                const QString path =
                    QDir(projectRoot).absoluteFilePath(QStringLiteral("src/ai/FileTools.cpp"));
                controller.openPath(path);
                QTest::qWait(300);

                auto buffer = []() {
                    QClipboard *board = QGuiApplication::clipboard();
                    return board ? board->text() : QString();
                };
                if (QClipboard *board = QGuiApplication::clipboard())
                    board->setText(QStringLiteral("прежнее"));

                // Дерево: строка выбрана — дальше те же три формы, что в меню.
                QObject *panel = root->findChild<QObject *>(QStringLiteral("projectPanel"));
                if (!panel) {
                    qWarning("UI панель projectPanel не найдена");
                } else {
                    panel->setProperty("selectedPath", path);
                    for (const QString &form : {QStringLiteral("relative"), QStringLiteral("path"),
                                                QStringLiteral("name")}) {
                        QVariant answer;
                        if (!QMetaObject::invokeMethod(panel, "copyPath",
                                                       Q_RETURN_ARG(QVariant, answer),
                                                       Q_ARG(QVariant, QVariant(form))))
                            qWarning("UI copyPath не позвался");
                        qInfo("UI-COPY дерево %s: буфер=%s", qUtf8Printable(form),
                              qUtf8Printable(buffer()));
                    }
                }

                // Палитра команд (и «Правка»): путь активной вкладки.
                for (const QString &form : {QStringLiteral("path"), QStringLiteral("name")}) {
                    if (!QMetaObject::invokeMethod(root, "copyActivePath",
                                                   Q_ARG(QVariant, QVariant(form))))
                        qWarning("UI copyActivePath не позвался");
                    qInfo("UI-COPY вкладка %s: буфер=%s", qUtf8Printable(form),
                          qUtf8Printable(buffer()));
                }
                QObject *note = root->findChild<QObject *>(QStringLiteral("projectNote"));
                qInfo("UI-COPY подсказка=%s",
                      qUtf8Printable(note ? note->property("text").toString() : QString()));
                inspect("UI-COPY", {QStringLiteral("projectPanel"), QStringLiteral("projectNote")});
            };

            // Карта файла: одна на три показа — островок (Ctrl+Shift+O), крошки
            // над текстом и закреплённую строку при прокрутке. Проверяется то,
            // что иначе видно только глазом: островок не вылез за панель и не
            // вышел нулевым, у крошек есть высота, а закреплённая строка не
            // занимает место, когда показывать нечего.
            auto runOutline = [&]() {
                const QString projectRoot = controller.projectPath();
                const QString path =
                    QDir(projectRoot)
                        .absoluteFilePath(QStringLiteral("src/app/FileSymbolsModel.cpp"));
                controller.openPath(path);
                QTest::qWait(400);

                // Карта файла: кто её собрал (сервер или свой разбор) и что в ней.
                qInfo("UI-OUTLINE карта: символов=%d от=%s заметка=%s",
                      controller.fileSymbols()->count(),
                      controller.fileSymbols()->fromServer() ? "сервера" : "своего разбора",
                      qUtf8Printable(controller.fileSymbols()->note()));
                auto crumbsOf = [&]() {
                    QObject *pane = root->findChild<QObject *>(QStringLiteral("editorBreadcrumbs"));
                    return pane ? pane->property("height").toReal() : -1.0;
                };
                qInfo("UI-OUTLINE крошки высота=%.0f", crumbsOf());

                openHook("openOutline");
                QObject *model = root->findChild<QObject *>(QStringLiteral("outlineList"));
                qInfo("UI-OUTLINE строк в островке=%d",
                      model ? model->property("count").toInt() : -1);
                // Закреплённая строка: файл прокручивается внутрь объявления,
                // и над текстом появляется его шапка (место сверху занято).
                if (QObject *scroller = root->findChild<QObject *>(QStringLiteral("codeEditor"))) {
                    const QVariant view = scroller->property("view");
                    QQuickItem *flick = nullptr;
                    if (auto *viewItem = qobject_cast<QQuickItem *>(view.value<QObject *>())) {
                        flick = viewItem->parentItem();
                        while (flick && !flick->property("contentHeight").isValid())
                            flick = flick->parentItem();
                    }
                    if (flick) {
                        // Ищем положение, где шапка объявления уже над экраном:
                        // на каком именно пикселе это случится — дело карты.
                        QObject *sticky =
                            root->findChild<QObject *>(QStringLiteral("editorStickyLine"));
                        for (double y = 0; y <= 1200; y += 120) {
                            flick->setProperty("contentY", y);
                            QTest::qWait(80);
                            if (scroller->property("stickyCrumbs").value<QVariantList>().size() > 0)
                                break;
                        }
                        qInfo("UI-OUTLINE закреплённая строка=%d высота=%.0f",
                              int(scroller->property("stickyCrumbs").value<QVariantList>().size()),
                              sticky ? sticky->property("height").toReal() : -1.0);
                        // Вернулись в начало — строка ушла, место свободно.
                        flick->setProperty("contentY", 0.0);
                        QTest::qWait(120);
                        qInfo("UI-OUTLINE в начале: строка=%d высота=%.0f",
                              int(scroller->property("stickyCrumbs").value<QVariantList>().size()),
                              sticky ? sticky->property("height").toReal() : -1.0);
                    }
                }
                inspect("UI-OUTLINE",
                        {QStringLiteral("outlinePanel"), QStringLiteral("outlineList"),
                         QStringLiteral("editorBreadcrumbs")});
            };
            // Снимок сессии: вкладки, несохранённый буфер, вид записи и место
            // каретки после восстановления — числа, которые иначе видно только
            // глазами. Снимок готовит main.cpp до загрузки QML, восстанавливает
            // Main.qml в Component.onCompleted.
            auto runSession = [&]() {
                qInfo("UI-SESSION вкладок=%d активная=%d заметка=%s", controller.tabCount(),
                      controller.activeIndex(), qUtf8Printable(controller.statusText()));
                for (int i = 0; i < controller.tabCount(); ++i) {
                    CodeDocument *doc = controller.documentAt(i);
                    if (!doc)
                        continue;
                    qInfo("UI-SESSION вкладка %d: %s изменён=%d crlf=%d bom=%d строк=%d"
                          " каретка=%d:%d",
                          i, qUtf8Printable(doc->fileName()), doc->isModified(), doc->hasCrlf(),
                          doc->hasBom(), doc->lineCount(), doc->caretLine(), doc->caretColumn());
                }
                // Текст активной вкладки: из снимка или с диска — разница видна
                // первой же строкой.
                if (CodeDocument *doc = controller.activeDocument())
                    qInfo("UI-SESSION начало: %s", qUtf8Printable(doc->contents().left(40)));
                // Файл снимка должен быть своим: боевой смоук не трогает.
                qInfo("UI-SESSION файл: %s", qUtf8Printable(controller.sessionPath()));
                // Полоса вкладок без objectName: смотрим то, что у неё есть, —
                // сам редактор и крошки над текстом.
                inspect("UI-SESSION",
                        {QStringLiteral("codeEditor"), QStringLiteral("editorBreadcrumbs")});
            };
            if (debugUi == QLatin1String("session"))
                runSession();
            if (debugUi == QLatin1String("reveal"))
                runReveal();
            if (debugUi == QLatin1String("tree"))
                runTree();
            if (debugUi == QLatin1String("tree") || debugUi == QLatin1String("tree-drag"))
                runTreeDrag();
            if (debugUi == QLatin1String("outline"))
                runOutline();
            if (debugUi == QLatin1String("copy"))
                runCopy();
            if (debugUi == QLatin1String("chat") || debugUi == QLatin1String("chat-writes"))
                runChatWrites();
            if (debugUi == QLatin1String("chat") || debugUi == QLatin1String("chat-threads"))
                runChatThreads();
            if (debugUi == QLatin1String("chat") || debugUi == QLatin1String("chat-attach"))
                runChatAttach();
            if (debugUi == QLatin1String("chat") || debugUi == QLatin1String("chat-approval"))
                runChatApproval();
            if (debugUi == QLatin1String("status"))
                runStatus();
            if (debugUi == QLatin1String("ai-profile"))
                runAiProfile();
            qInfo("UI вердикт сценария «%s»: дефектов %d", qUtf8Printable(debugUi), defects);
            // Ненулевой код возврата — проверку можно звать из скрипта и CI,
            // а не читать лог глазами.
            app.exit(defects > 0 ? 1 : 0);
        });
    }

    // CHUI_DEBUG_CHAT_SCROLL=1 — смоук прокрутки ленты: наполняем её всеми
    // видами записей, разворачиваем карточки инструментов (в выводе появляется
    // блок кода со своим горизонтальным скроллом) и проходим ленту колесом
    // сверху вниз. Печатаем точки, где колесо не двигает contentY: так ловится
    // перехват колеса вложенным прокручиваемым элементом.
    if (qEnvironmentVariableIsSet("CHUI_DEBUG_CHAT_SCROLL")) {
        QTimer::singleShot(900, &app, [&engine, &app]() {
            auto *chat = engine.singletonInstance<ChatController *>(
                QStringLiteral("ChuiIde"), QStringLiteral("ChatController"));
            QObject *root = engine.rootObjects().value(0);
            auto *win = qobject_cast<QQuickWindow *>(root);
            QObject *log = root ? root->findChild<QObject *>(QStringLiteral("chatLog")) : nullptr;
            auto *logItem = qobject_cast<QQuickItem *>(win && log ? log : nullptr);
            if (!chat || !win || !logItem) {
                qWarning("SCROLL нет чата или ленты");
                app.quit();
                return;
            }
            chat->debugSeedFeed();
            chat->debugAppend(QStringLiteral("assistant"),
                              QStringLiteral("```cpp\n"
                                             "void ChatPanel::stickToBottom() {\n"
                                             "    log->positionViewAtEnd();\n"
                                             "}\n"
                                             "```\n"));
            for (int row = 0; row < log->property("count").toInt(); ++row)
                chat->toggleTool(row);
            QTest::qWait(400);
            // Лента перевёрнута (BottomToTop): допустимый contentY идёт от
            // -contentHeight (старое) до -height (свежее), середина — их полусумма.
            const qreal mid = -(log->property("contentHeight").toReal() + logItem->height()) / 2;
            int dead = 0;
            int probed = 0;
            for (qreal y = 8; y < logItem->height() - 8; y += 24) {
                log->setProperty("contentY", mid);
                QTest::qWait(30);
                const qreal before = log->property("contentY").toReal();
                QTest::wheelEvent(win, logItem->mapToScene(QPointF(logItem->width() * 0.5, y)),
                                  QPoint(0, -120));
                QTest::qWait(200);
                const qreal after = log->property("contentY").toReal();
                ++probed;
                if (after - before < 1.0) {
                    ++dead;
                    qInfo("SCROLL колесо не двигает ленту: y=%.0f (%.0f -> %.0f)", y, before,
                          after);
                }
            }
            qInfo("SCROLL лента %dx%d count=%d contentH=%.0f: проверено %d точек, мёртвых %d",
                  int(logItem->width()), int(logItem->height()), log->property("count").toInt(),
                  log->property("contentHeight").toReal(), probed, dead);
            app.quit();
        });
    }

    // CHUI_DEBUG_CHAT_STICK=1 — прокрутка во время работы агента: лента получает
    // «шаги» (запись каждые 150 мс), а мы листаем её колесом. Проверяем, что
    // автопрокрутка отлипает сразу и ленту не приклеивает обратно к низу, а
    // возврат колесом к низу снова включает слежение за новыми записями.
    if (qEnvironmentVariableIsSet("CHUI_DEBUG_CHAT_STICK")) {
        QTimer::singleShot(900, &app, [&engine, &app]() {
            auto *chat = engine.singletonInstance<ChatController *>(
                QStringLiteral("ChuiIde"), QStringLiteral("ChatController"));
            QObject *root = engine.rootObjects().value(0);
            auto *win = qobject_cast<QQuickWindow *>(root);
            QObject *log = root ? root->findChild<QObject *>(QStringLiteral("chatLog")) : nullptr;
            auto *logItem = qobject_cast<QQuickItem *>(win && log ? log : nullptr);
            if (!chat || !win || !logItem) {
                qWarning("STICK нет чата или ленты");
                app.quit();
                return;
            }
            // Лента перевёрнута (BottomToTop): contentY идёт от -height (низ,
            // свежее) до -contentHeight (верх, старое). stock — запас контента
            // выше окна, dist — насколько лента ушла от низа (0 — приклеена к
            // свежему, <0 — читает историю).
            auto stock = [log, logItem]() {
                return log->property("contentHeight").toReal() - logItem->height();
            };
            auto dist = [log, logItem]() {
                return log->property("contentY").toReal() + logItem->height();
            };
            auto report = [log, logItem, dist](const char *what) {
                // anchor — строка у верхней кромки и её место в окне: по ним
                // видно, что читаемая строка стоит на месте, пока идут шаги.
                qInfo("STICK %-24s y=%.0f h=%.0f H=%.0f dist=%.0f atYEnd=%d auto=%d "
                      "anchor=%d/%.0f",
                      what, log->property("contentY").toReal(), logItem->height(),
                      log->property("contentHeight").toReal(), dist(),
                      int(log->property("atYEnd").toBool()),
                      int(log->property("autoScroll").toBool()),
                      log->property("readAnchorRow").toInt(),
                      log->property("readAnchorY").toReal());
            };
            auto wheelBy = [logItem, win](int dy) {
                QTest::wheelEvent(
                    win, logItem->mapToScene(QPointF(logItem->width() / 2, logItem->height() / 2)),
                    QPoint(0, dy));
            };

            chat->debugAppend(QStringLiteral("user"), QStringLiteral("Прокрути ленту вверх"));

            auto *step = new QTimer(&app);
            step->setInterval(150);
            int n = 0;
            QObject::connect(step, &QTimer::timeout, &app, [chat, step, n]() mutable {
                if (++n > 40) {
                    step->stop();
                    return;
                }
                chat->debugAppend(QStringLiteral("assistant"),
                                  QStringLiteral("Шаг %1: разобрал файл и поправил участок "
                                                 "кода, дальше проверяю соседние строки и "
                                                 "сверяю разметку делегата ленты.")
                                      .arg(n));
            });
            step->start();

            auto *probe = new QTimer(&app);
            probe->setInterval(120);
            QObject::connect(
                probe, &QTimer::timeout, &app, [&app, probe, stock, dist, report, wheelBy, log]() {
                    if (stock() <= 100)
                        return;
                    probe->stop();
                    report("контент дорос");
                    wheelBy(120);
                    QTest::qWait(150);
                    report("колесо вверх при шагах");
                    wheelBy(120);
                    QTest::qWait(150);
                    report("второе колесо вверх");
                    for (int i = 0; i < 4; ++i) {
                        QTest::qWait(200);
                        report("пауза при шагах");
                    }
                    for (int i = 0; i < 150 && !log->property("atYEnd").toBool(); ++i) {
                        wheelBy(-120);
                        QTest::qWait(60);
                    }
                    report("колесо до низа");
                    QTest::qWait(700);
                    report("снова у низа");
                    QTest::qWait(1500);
                    report("ещё пауза у низа");
                    app.quit();
                });
            probe->start();
        });
    }

    if (qEnvironmentVariableIsSet("CHUI_DEBUG_DUMP")) {
        QTimer::singleShot(500, &app, [&engine, &controller, &app]() {
            QObject *root = engine.rootObjects().value(0);
            QObject *editor =
                root ? root->findChild<QObject *>(QStringLiteral("codeEditor")) : nullptr;
            qInfo("DBG root=%p editor=%p tabs=%d activeIdx=%d", static_cast<void *>(root),
                  static_cast<void *>(editor), controller.tabCount(), controller.activeIndex());
            if (editor) {
                qInfo("DBG doc=%p",
                      static_cast<void *>(editor->property("document").value<QObject *>()));
            }
            if (QObject *tree =
                    root ? root->findChild<QObject *>(QStringLiteral("treeView")) : nullptr) {
                const QVariant ri = tree->property("rootIndex");
                qInfo("DBG rootIndex valid=%d rows=%d", ri.value<QModelIndex>().isValid(),
                      tree->property("rows").toInt());
                QModelIndex idx0;
                QMetaObject::invokeMethod(tree, "index", Q_RETURN_ARG(QModelIndex, idx0),
                                          Q_ARG(int, 0), Q_ARG(int, 0));
                qInfo("DBG index(0,0) valid=%d", idx0.isValid());
                if (idx0.isValid()) {
                    QObject *tm = tree->property("model").value<QObject *>();
                    QVariantMap info;
                    if (tm)
                        QMetaObject::invokeMethod(tm, "rowInfo", Q_RETURN_ARG(QVariantMap, info),
                                                  Q_ARG(QModelIndex, idx0));
                    qInfo("DBG rowInfo valid=%d path=%s", info.value("valid").toBool(),
                          qPrintable(info.value("path").toString()));
                }
            }
            app.quit();
        });
    }

    // Регресс-сценарий «открыть → закрыть вкладку → открыть снова»: ловит
    // висячий QTextDocument, на который ещё смотрит QQuickTextDocument.
    if (qEnvironmentVariableIsSet("CHUI_DEBUG_SEQ")) {
        // Регресс-смоук: вкладки открываются/закрываются вразнобой (в т.ч. до нуля),
        // после каждого шага редактор перевешивает документ в QQuickTextDocument.
        auto *c = &controller;
        auto *appPtr = &app;
        const QString f1 = QDir(controller.projectPath()).filePath(QStringLiteral("README.md"));
        const QString f2 =
            QDir(controller.projectPath()).filePath(QStringLiteral("CMakeLists.txt"));
        int step = 0;
        auto check = [c](const char *what) {
            qInfo("SEQ %-14s tabs=%d active=%d", what, c->tabCount(), c->activeIndex());
        };
        auto schedule = [c, appPtr, &step, check](std::function<void()> fn) {
            const int delay = 350 + 400 * (step++);
            QTimer::singleShot(delay, c, [fn]() { fn(); });
        };
        schedule([c, f1, check]() {
            c->openPath(f1);
            check("open f1");
        });
        schedule([c, f2, check]() {
            c->openPath(f2);
            check("open f2");
        });
        schedule([c, check]() {
            c->closeTab(1);
            check("close active");
        });
        schedule([c, f2, check]() {
            c->openPath(f2);
            check("open f2 again");
        });
        schedule([c, check]() {
            c->closeTab(0);
            check("close inactive");
        });
        schedule([c, check]() {
            c->closeTab(0);
            check("close last");
        });
        schedule([c, f1, check]() {
            c->openPath(f1);
            check("open f1 after 0");
        });
        schedule([appPtr]() {
            qInfo("SEQ alive");
            appPtr->quit();
        });
    }

    if (qEnvironmentVariableIsSet("CHUI_DEBUG_CLICK")) {
        QTimer::singleShot(800, &app, [&engine, &controller, &app]() {
            QObject *root = engine.rootObjects().value(0);
            if (!root)
                return;
            auto *win = qobject_cast<QQuickWindow *>(root);
            QObject *tree = root->findChild<QObject *>(QStringLiteral("treeView"));
            if (!win || !tree) {
                qInfo("CLK no window/tree");
                return;
            }
            auto *ti = qobject_cast<QQuickItem *>(tree);
            const QPointF local(ti->width() / 2, 20);
            const QPoint gp = ti->mapToScene(local).toPoint(); // координаты ОКНА, не дерева
            qInfo("CLK tree=%dx%d rows=%d content=%g,%g ox=%g oy=%g", int(ti->width()),
                  int(ti->height()), tree->property("rows").toInt(),
                  tree->property("contentWidth").toReal(), tree->property("contentHeight").toReal(),
                  ti->property("contentX").toReal(), ti->property("contentY").toReal());
            if (auto *ci = ti->property("contentItem").value<QQuickItem *>())
                qInfo("CLK contentItem children=%d %gx%g visible=%d", int(ci->childItems().size()),
                      ci->width(), ci->height(), ci->isVisible());
            qInfo("CLK dpr=%g click=%d,%d tabsBefore=%d", win->devicePixelRatio(), gp.x(), gp.y(),
                  controller.tabCount());

            // Ищем строку, которая точно файл: берём путь из модели.
            int fileRow = -1, dirRow = -1;
            for (int r = 0; r < tree->property("rows").toInt(); ++r) {
                QModelIndex ix;
                QMetaObject::invokeMethod(tree, "index", Q_RETURN_ARG(QModelIndex, ix),
                                          Q_ARG(int, r), Q_ARG(int, 0));
                const QVariantMap info = controller.fileTree()->rowInfo(ix);
                if (!info.value("valid").toBool())
                    continue;
                if (info.value("isDir").toBool()) {
                    if (dirRow < 0)
                        dirRow = r;
                } else if (fileRow < 0) {
                    fileRow = r;
                }
            }
            qInfo("CLK dirRow=%d fileRow=%d", dirRow, fileRow);

            auto rowPoint = [&](int r) {
                QModelIndex ix;
                QMetaObject::invokeMethod(tree, "index", Q_RETURN_ARG(QModelIndex, ix),
                                          Q_ARG(int, r), Q_ARG(int, 0));
                QRectF rr;
                QMetaObject::invokeMethod(tree, "cellRect", Q_RETURN_ARG(QRectF, rr), Q_ARG(int, r),
                                          Q_ARG(int, 0));
                // cellRect уже в координатах вьюпорта (не контента) — вычитать
                // contentX/contentY не нужно, иначе клик уезжает вверх.
                const QPointF p = ti->mapToScene(QPointF(ti->width() * 0.4, (r + 0.5) * 22.0));
                qInfo("CLK row=%d rr=%g,%g %gx%g scene=%g,%g", r, rr.x(), rr.y(), rr.width(),
                      rr.height(), p.x(), p.y());
                return QPoint(int(p.x()), int(p.y()));
            };

#ifdef CHUI_HAVE_QTTEST
            if (fileRow >= 0) {
                const QPoint fp = rowPoint(fileRow);
                qInfo("CLK dclick file row=%d at=%d,%d", fileRow, fp.x(), fp.y());
                QTest::mouseDClick(win, Qt::LeftButton, Qt::NoModifier, fp);
                QTest::qWait(300);
                qInfo("CLK after file dclick tabs=%d", controller.tabCount());
            }
            // Папка: раскрытие двойным кликом. Раньше этот случай не трогали,
            // и крах при обходе крупной папки (build/) проскакивал незамеченным.
            if (dirRow >= 0) {
                for (int round = 0; round < 3; ++round) {
                    const int before = tree->property("rows").toInt();
                    const QPoint dpp = rowPoint(dirRow + round);
                    qInfo("CLK dclick dir row=%d at=%d,%d round=%d", dirRow + round, dpp.x(),
                          dpp.y(), round);
                    QTest::mouseDClick(win, Qt::LeftButton, Qt::NoModifier, dpp);
                    QTest::qWait(500);
                    const int after = tree->property("rows").toInt();
                    qInfo("CLK after dir dclick rows %d -> %d", before, after);
                    if (after == before)
                        break;
                }
                qInfo("CLK alive after dir expansion tabs=%d", controller.tabCount());
            }
#else
            qInfo("CLK no QtTest");
#endif
            qInfo("CLK tabs=%d active=%d", controller.tabCount(), controller.activeIndex());
            app.quit();
        });
    }

#endif // CHUI_SMOKE

#if defined(CHUI_SMOKE)
    // Драйвер окна: --driver <путь> поднимает локальный сокет, через который
    // окно потыкать и осмотреть может клиент, а не человек. Ставится после
    // загрузки окна: раньше командовать нечем.
    if (!driverPath.isEmpty()) {
        if (auto *root = engine.rootObjects().value(0)) {
            if (auto *window = qobject_cast<QQuickWindow *>(root)) {
                auto *driver = new WindowDriver(window, &app);
                if (!driver->listen(driverPath)) {
                    qWarning("DRIVER сокет %s не открылся: %s", qUtf8Printable(driverPath),
                             qUtf8Printable(driver->errorString()));
                } else {
                    qInfo("DRIVER сокет=%s", qUtf8Printable(driverPath));
                    // Ответ на quit уже в сокете: даём ему уйти до выхода.
                    QObject::connect(driver, &WindowDriver::quitRequested, &app, [&app]() {
                        QTimer::singleShot(120, &app, &QCoreApplication::quit);
                    });
                }
            }
        }
    }
#else
    if (!driverPath.isEmpty())
        qWarning("--driver: только у chui_smoke");
#endif

    return app.exec();
}