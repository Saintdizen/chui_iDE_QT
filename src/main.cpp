#include <QApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QDir>
#include <QFileInfo>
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
    QApplication::setWindowIcon(QIcon::fromTheme(QStringLiteral("accessories-text-editor")));

    ApplicationController controller;

    const QFileInfo startInfo((argc > 1) ? QString::fromLocal8Bit(argv[1])
                                         : QDir::currentPath());
    const QString projectPath = startInfo.isFile() ? startInfo.absolutePath()
                                                   : startInfo.absoluteFilePath();
    controller.setProjectPath(projectPath);

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("controller"), &controller);
    engine.loadFromModule(QStringLiteral("ChuiIde"), QStringLiteral("Main"));

    if (engine.rootObjects().isEmpty())
        return -1;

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
            app.quit();
        });
    }

    return app.exec();
}
