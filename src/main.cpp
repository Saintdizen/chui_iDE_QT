#include <QApplication>
#include <QByteArray>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QVariantMap>

#include <cstdio>
#include <cstdlib>

#include "ai/ChatController.h"
#include "app/ApplicationController.h"
#include "app/FontRendering.h"
#include "app/KeyboardLayout.h"
#include "app/Notifier.h"
#include "app/StartScreen.h"
#include "app/SystemIcons.h"
#if defined(CHUI_SMOKE)
// Сценарии CHUI_DEBUG_*, изоляция состояния и драйвер окна --driver живут в
// SmokeHooks.cpp: он входит только в таргет chui_smoke, поэтому в продукте
// нет ни одной отладочной ветки (см. CMakeLists.txt).
#include "smoke/SmokeHooks.h"
#endif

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
    chui::smoke::startWindowMode(initial);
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
    chui::smoke::installStartWindowHooks(engine, startScreen, loop);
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
        if (!flags.contains("disable-gpu"))
            flags += QByteArray(" --disable-gpu --disable-software-rasterizer");
        qputenv("QTWEBENGINE_CHROMIUM_FLAGS", flags);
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
        if (id < 0) {
            qWarning("font: не загрузился %s", file);
            continue;
        }
        if (qEnvironmentVariableIsSet("CHUI_FONT_LOG")) {
            qInfo("font: loaded %s -> %s", file,
                  qPrintable(QFontDatabase::applicationFontFamilies(id).join(QLatin1Char(','))));
        }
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

    // Без пути в аргументах сначала спрашиваем проект стартовым окном: так
    // приложение, запущенное из меню (а не из терминала в папке проекта), не
    // открывает случайный каталог (например, домашний). Путь из argv стартовое
    // окно не показывает: скрипты и ярлыки (в тестах, автостарте и т.п.) сразу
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

#if defined(CHUI_SMOKE)
    // Изоляция состояния смоука: свои сессия, история, ai.ini — до engine.load,
    // потому что пути читаются при создании моделей.
    chui::smoke::isolateState(driverPath, projectPath);
#endif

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
    chui::smoke::installHooks(app, engine, controller);
    chui::smoke::runDriver(driverPath, app, engine);
#else
    if (!driverPath.isEmpty())
        qWarning("--driver: только у chui_smoke");
#endif

    return app.exec();
}
