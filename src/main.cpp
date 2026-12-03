#include <QApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QDir>
#include <QQuickWindow>
#ifdef CHUI_HAVE_QTTEST
#include <QtTest/QTest>
#endif
#include <QFileInfo>
#include <QFontDatabase>
#include <QIcon>
#include <QTimer>

#include "app/ApplicationController.h"

#include <cstdio>
#include <cstdlib>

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

    QApplication app(argc, argv);

    // Embedded-шрифты: Inter для UI, JetBrains Mono для кода.
    // Ресурсы объявлены в qml/assets/fonts.qrc. Загружать только после
    // создания QApplication: QFontDatabase требует живого QGuiApplication.
    static const char *const kFontFiles[] = {
        ":/fonts/Inter/Inter.ttf",
        ":/fonts/Inter/Inter-Italic.ttf",
        ":/fonts/JetBrainsMono/JetBrainsMono.ttf",
        ":/fonts/JetBrainsMono/JetBrainsMono-Italic.ttf",
    };
    for (const char *file : kFontFiles) {
        const int id = QFontDatabase::addApplicationFont(QString::fromLatin1(file));
        if (id < 0)
            qWarning("font: failed to load %s", file);
        else
            qInfo("font: loaded %s -> %s", file,
                  qPrintable(QFontDatabase::applicationFontFamilies(id).join(QLatin1Char(','))));
    }

    QApplication::setWindowIcon(QIcon::fromTheme(QStringLiteral("accessories-text-editor")));

    ApplicationController controller;

    const QFileInfo startInfo((argc > 1) ? QString::fromLocal8Bit(argv[1])
                                         : QDir::currentPath());
    const QString projectPath = startInfo.isFile() ? startInfo.absolutePath()
                                                   : startInfo.absoluteFilePath();
    controller.setProjectPath(projectPath);

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("controller"), &controller);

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
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreated,
                     &app, setupWindow, Qt::QueuedConnection);

    engine.loadFromModule(QStringLiteral("ChuiIde"), QStringLiteral("Main"));

    if (engine.rootObjects().isEmpty())
        return -1;

    if (auto *root = engine.rootObjects().constFirst()) {
        setupWindow(root);
        if (auto *window = qobject_cast<QQuickWindow *>(root))
            QObject::connect(window, &QQuickWindow::visibleChanged, window,
                             [window, setupWindow](bool visible) {
                                 if (visible)
                                     setupWindow(window);
                             });
    }

    if (startInfo.isFile())
        controller.openPath(startInfo.absoluteFilePath());

    if (qEnvironmentVariableIsSet("CHUI_DEBUG_DUMP")) {
        QTimer::singleShot(500, &app, [&engine, &controller, &app]() {
            QObject *root = engine.rootObjects().value(0);
            QObject *editor = root ? root->findChild<QObject *>(QStringLiteral("codeEditor")) : nullptr;
            qInfo("DBG root=%p editor=%p tabs=%d activeIdx=%d",
                  static_cast<void *>(root), static_cast<void *>(editor),
                  controller.tabCount(), controller.activeIndex());
            if (editor) {
                qInfo("DBG doc=%p", static_cast<void *>(editor->property("document").value<QObject *>()));
            }
            if (QObject *tree = root ? root->findChild<QObject *>(QStringLiteral("treeView")) : nullptr) {
                const QVariant ri = tree->property("rootIndex");
                qInfo("DBG rootIndex valid=%d rows=%d",
                      ri.value<QModelIndex>().isValid(), tree->property("rows").toInt());
                QModelIndex idx0;
                QMetaObject::invokeMethod(tree, "index", Q_RETURN_ARG(QModelIndex, idx0),
                                          Q_ARG(int, 0), Q_ARG(int, 0));
                qInfo("DBG index(0,0) valid=%d", idx0.isValid());
                if (idx0.isValid()) {
                    QObject *tm = tree->property("model").value<QObject *>();
                    QVariantMap info;
                    if (tm) QMetaObject::invokeMethod(tm, "rowInfo", Q_RETURN_ARG(QVariantMap, info),
                                                     Q_ARG(QModelIndex, idx0));
                    qInfo("DBG rowInfo valid=%d path=%s",
                          info.value("valid").toBool(), qPrintable(info.value("path").toString()));
                }
            }
            app.quit();
        });
    }

    if (qEnvironmentVariableIsSet("CHUI_DEBUG_CLICK")) {
        QTimer::singleShot(800, &app, [&engine, &controller, &app]() {
            QObject *root = engine.rootObjects().value(0);
            if (!root) return;
            auto *win = qobject_cast<QQuickWindow *>(root);
            QObject *tree = root->findChild<QObject *>(QStringLiteral("treeView"));
            if (!win || !tree) { qInfo("CLK no window/tree"); return; }
            auto *ti = qobject_cast<QQuickItem *>(tree);
            const QPointF local(ti->width() / 2, 20);
            const QPoint gp = ti->mapToScene(local).toPoint(); // координаты ОКНА, не дерева
            qInfo("CLK tree=%dx%d rows=%d content=%g,%g ox=%g oy=%g",
                  int(ti->width()), int(ti->height()), tree->property("rows").toInt(),
                  tree->property("contentWidth").toReal(),
                  tree->property("contentHeight").toReal(),
                  ti->property("contentX").toReal(), ti->property("contentY").toReal());
            if (auto *ci = ti->property("contentItem").value<QQuickItem *>())
                qInfo("CLK contentItem children=%d %gx%g visible=%d",
                      int(ci->childItems().size()), ci->width(), ci->height(), ci->isVisible());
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
                    if (dirRow < 0) dirRow = r;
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
                QMetaObject::invokeMethod(tree, "cellRect", Q_RETURN_ARG(QRectF, rr),
                                          Q_ARG(int, r), Q_ARG(int, 0));
                // cellRect уже в координатах вьюпорта (не контента) — вычитать
                // contentX/contentY не нужно, иначе клик уезжает вверх.
                const QPointF p = ti->mapToScene(
                    QPointF(ti->width() * 0.4, (r + 0.5) * 22.0));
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

    return app.exec();
}
