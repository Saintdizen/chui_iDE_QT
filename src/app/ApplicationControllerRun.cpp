// Запуск и проверка файлов: python, node, линт, тесты.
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

// ----------------------------------------------------------------
// Python: интерпретатор, запуск, тесты, линт/формат
// ----------------------------------------------------------------
void ApplicationController::applyPythonSettings()
{
    const PythonSettings settings = PythonSettings::load();
    m_python->setInterpreter(pythonResolveInterpreter(settings, m_projectPath));
    m_python->setTestArguments(settings.testArguments);
    // pylsp поднимается тем же интерпретатором: если выбор изменился,
    // setSettings увидит другую подпись запуска и перезапустит только python,
    // не задевая clangd с его индексом.
    m_lsp->setSettings(m_lsp->settings());
}

bool ApplicationController::isNodePath(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("js") || suffix == QLatin1String("mjs") ||
           suffix == QLatin1String("cjs");
}

void ApplicationController::runActiveFile()
{
    if (!m_activeDocument || m_activeDocument->filePath().isEmpty()) {
        postStatus(QStringLiteral("Запускать нечего: нет активного файла"));
        return;
    }
    const QString path = m_activeDocument->filePath();
    const QString suffix = QFileInfo(path).suffix().toLower();
    // TypeScript без флагов node не разбирает: запуск был бы потоком чужих
    // синтаксических ошибок вместо ответа на F5 — говорим об этом прямо.
    if (suffix == QLatin1String("ts") || suffix == QLatin1String("mts") ||
        suffix == QLatin1String("cts") || suffix == QLatin1String("tsx")) {
        postStatus(QStringLiteral(
            "TypeScript: node запускает .ts через tsx или node --experimental-strip-types"));
        return;
    }
    // Запускается то, что на диске: несохранённая правка иначе не видна,
    // и человек смотрел бы вывод старой версии.
    if (m_activeDocument->isModified() && !writeDocument(m_activeDocument))
        return;
    if (isNodePath(path)) {
        setActiveRunner(m_node);
        m_node->runFile(path);
        return;
    }
    setActiveRunner(m_python);
    m_python->runFile(path);
}

void ApplicationController::runNodeFile()
{
    if (!m_activeDocument || m_activeDocument->filePath().isEmpty()) {
        postStatus(QStringLiteral("Запускать нечего: нет активного файла"));
        return;
    }
    const QString path = m_activeDocument->filePath();
    if (!isNodePath(path)) {
        postStatus(QStringLiteral("node запускает .js/.mjs/.cjs: %1 не подходит")
                       .arg(QFileInfo(path).fileName()));
        return;
    }
    if (m_activeDocument->isModified() && !writeDocument(m_activeDocument))
        return;
    setActiveRunner(m_node);
    m_node->runFile(path);
}

void ApplicationController::setActiveRunner(QObject *runner)
{
    if (m_activeRunner == runner)
        return;
    m_activeRunner = runner;
    emit activeRunnerChanged();
}

void ApplicationController::stopRun()
{
    // Остановить надо тот, что работает: панель одна на оба раннера, и
    // «Стоп» не должен зависеть от того, какой из них попал в панель.
    m_python->stop();
    m_node->stop();
}

void ApplicationController::runTests(const QString &path)
{
    setActiveRunner(m_python);
    m_python->runTests(path);
}

void ApplicationController::lintActive()
{
    if (!m_activeDocument || m_activeDocument->filePath().isEmpty()) {
        postStatus(QStringLiteral("Линт: нет активного файла"));
        return;
    }
    setActiveRunner(m_python);
    m_python->lint(m_activeDocument->filePath());
}

void ApplicationController::stopPython()
{
    m_python->stop();
}

QVariantList ApplicationController::pythonInterpreters() const
{
    QVariantList rows;
    const PythonSettings settings = PythonSettings::load();
    const QString current = pythonResolveInterpreter(settings, m_projectPath);
    // Версию здесь не спрашиваем — это запуск процесса на кандидата, а список
    // открывается сразу. Готовые версии берём из последней проверки
    // (checkPythonInterpreters); до неё в подписи только источник и путь.
    QHash<QString, QString> versions;
    for (const QVariant &item : m_pythonChecks) {
        const QVariantMap check = item.toMap();
        versions.insert(check.value(QStringLiteral("path")).toString(),
                        check.value(QStringLiteral("version")).toString());
    }
    for (const PythonInterpreter &entry : ::pythonInterpreters(m_projectPath)) {
        QVariantMap row;
        const QString version = versions.value(entry.path);
        row.insert(QStringLiteral("path"), entry.path);
        row.insert(QStringLiteral("version"), version);
        row.insert(QStringLiteral("source"), entry.source);
        row.insert(QStringLiteral("exists"), entry.exists);
        // Подпись для списка: «3.12.3 · .venv проекта · /путь».
        QStringList parts;
        if (!version.isEmpty())
            parts.append(version);
        parts.append(entry.source);
        parts.append(entry.path);
        row.insert(QStringLiteral("label"), parts.join(QStringLiteral(" · ")));
        row.insert(QStringLiteral("current"), entry.path == current);
        rows.append(row);
    }
    return rows;
}

void ApplicationController::checkPythonInterpreters()
{
    // Два счёта одного и того же ссорились бы за результат: второй отменял бы
    // первый, а его сигнал приходил бы уже на чужой список. Ждём текущий.
    if (m_pythonChecksRunning)
        return;

    // Кого проверять: кандидатов проекта и PATH плюс выбранный вручную путь —
    // его в списке может не быть, а узнать про него хочется тоже.
    QStringList paths;
    for (const PythonInterpreter &entry : ::pythonInterpreters(m_projectPath))
        paths.append(entry.path);
    const QString resolved = pythonResolveInterpreter(PythonSettings::load(), m_projectPath);
    if (!resolved.isEmpty() && !paths.contains(resolved))
        paths.append(resolved);
    if (paths.isEmpty())
        return;

    m_pythonChecksRunning = true;
    emit pythonChecksChanged();

    auto *watcher = new QFutureWatcher<PythonInterpreterCheck>(this);
    connect(watcher, &QFutureWatcher<PythonInterpreterCheck>::finished, this, [this, watcher] {
        const QFuture<PythonInterpreterCheck> future = watcher->future();
        QVariantList rows;
        for (int i = 0; i < future.resultCount(); ++i) {
            const PythonInterpreterCheck check = future.resultAt(i);
            QVariantMap row;
            row.insert(QStringLiteral("path"), check.path);
            row.insert(QStringLiteral("version"), check.version);
            row.insert(QStringLiteral("pylsp"), check.pylsp);
            row.insert(QStringLiteral("pyflakes"), check.pyflakes);
            row.insert(QStringLiteral("pytest"), check.pytest);
            rows.append(row);
        }
        m_pythonChecks = rows;
        m_pythonChecksRunning = false;
        watcher->deleteLater();
        emit pythonChecksChanged();
    });
    // mapped, а не run: кандидаты не ждут друг друга, но пул держит два потока —
    // десяток процессов python разом не нужен ни машине, ни человеку.
    watcher->setFuture(QtConcurrent::mapped(m_pythonCheckPool, paths, [](const QString &path) {
        return pythonCheckInterpreter(path);
    }));
}
