#include "app/ApplicationController.h"
#include "ai/ProjectIndex.h"
#include "document/CodeDocument.h"
#include "project/FileTreeModel.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>

ApplicationController::ApplicationController(QObject *parent)
    : QObject(parent)
    , m_fileTree(new FileTreeModel(this))
    , m_projectSearch(new ProjectSearchModel(this))
    , m_documents(new DocumentModel(this))
{
    connect(m_fileTree, &FileTreeModel::fileActivated, this, [this](const QString &path) {
        openPath(path);
    });
    connect(m_fileTree, &FileTreeModel::rootPathChanged, this, [this]() {
        // Панель поиска смотрит в тот же корень, что и дерево: путь живёт в
        // контроллере, а модель результатов получает его здесь — тогда смена
        // проекта не оставляет в панели совпадения прежнего.
        if (m_projectSearch)
            m_projectSearch->setRootPath(m_projectPath);
        emit projectPathChanged();
    });
    connect(m_documents, &DocumentModel::countChanged, this, &ApplicationController::tabsChanged);
    loadStartingProject();
}

ApplicationController::~ApplicationController() = default;

int ApplicationController::indexOf(CodeDocument *doc) const
{
    return m_documents->indexOfDocument(doc);
}

void ApplicationController::setActiveIndexInternal(int index)
{
    if (index < 0 || index >= m_documents->count())
        return;
    CodeDocument *doc = m_documents->documentAt(index);
    if (m_activeDocument == doc)
        return;
    m_activeDocument = doc;
    m_activeIndex = index;
    m_documents->setActiveIndex(index);

    emit activeDocumentChanged();
    emit activeIndexChanged();
}

void ApplicationController::openFile(const QUrl &url)
{
    if (!url.isValid())
        return;
    openPath(url.isLocalFile() ? url.toLocalFile() : url.toString());
}

void ApplicationController::openPath(const QString &path)
{
    const QString abs = QFileInfo(path).absoluteFilePath();

    for (int i = 0; i < m_documents->count(); ++i) {
        CodeDocument *doc = m_documents->documentAt(i);
        if (doc && doc->filePath() == abs) {
            setActiveIndexInternal(i);
            return;
        }
    }

    QFile file(abs);
    if (!file.open(QIODevice::ReadOnly)) {
        postStatus(QStringLiteral("Не удалось открыть: %1").arg(abs));
        return;
    }
    const QByteArray data = file.readAll();
    file.close();

    auto *doc = new CodeDocument(this);
    doc->setFileContent(abs, QString::fromUtf8(data));

    m_ownedDocuments.append(doc);
    const int index = m_documents->append(doc);
    connect(doc, &CodeDocument::saved, this, [this, doc]() {
        postStatus(QStringLiteral("Сохранено: %1").arg(doc->filePath()));
    });

    emit documentAdded(index);
    setActiveIndexInternal(index);
    postStatus(QStringLiteral("Открыт: %1").arg(abs));
}

void ApplicationController::setProjectPath(const QString &path)
{
    const QString abs = QDir(path).absolutePath();
    if (abs == m_projectPath)
        return;
    m_projectPath = abs;
    m_fileTree->setRootPath(abs);
    // Наблюдение за деревом нужно не только агенту: без него панель поиска
    // узнаёт о новых файлах только по запасному TTL (3 с). Зовётся из UI-потока
    // (контроллер живёт в нём), поэтому QFileSystemWatcher создать можно.
    ProjectIndex::attachWatcher();
    emit projectPathChanged();
}

void ApplicationController::closeTab(int index)
{
    if (index < 0 || index >= m_documents->count())
        return;
    CodeDocument *doc = m_documents->takeDocument(index);
    if (!doc)
        return;
    const bool wasActive = (doc == m_activeDocument);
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

void ApplicationController::postStatus(const QString &text)
{
    m_statusText = text;
    emit statusTextChanged();
    emit statusMessage(text);
}

void ApplicationController::quitApplication()
{
    QCoreApplication::quit();
}

bool ApplicationController::save()
{
    CodeDocument *doc = m_activeDocument;
    if (!doc) {
        postStatus(QStringLiteral("Нет активного документа"));
        return false;
    }
    if (doc->filePath().isEmpty()) {
        postStatus(QStringLiteral("У документа нет пути — используйте «Сохранить как…»"));
        return false;
    }
    if (!doc->save()) {
        postStatus(QStringLiteral("Не удалось сохранить: %1").arg(doc->filePath()));
        return false;
    }
    return true;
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
    if (!doc->saveAs(local)) {
        postStatus(QStringLiteral("Не удалось сохранить: %1").arg(local));
        return false;
    }
    return true;
}

void ApplicationController::loadStartingProject()
{
    // Путь проекта: первый позиционный аргумент, иначе текущий рабочий каталог.
    const QStringList args = QCoreApplication::arguments();
    QString dir;
    for (int i = 1; i < args.size(); ++i) {
        if (!args.at(i).startsWith(QLatin1Char('-')) && QFileInfo(args.at(i)).isDir()) {
            dir = args.at(i);
            break;
        }
    }
    if (dir.isEmpty())
        dir = QDir::currentPath();

    if (QFileInfo(dir).isDir())
        setProjectPath(QFileInfo(dir).absoluteFilePath());
}
