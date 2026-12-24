// Листы настроек для QML: редактор, python.
//
// Часть класса ApplicationController: класс один, разложен по файлам по темам
// (тот же приём, что у ChatController) — объявления по-прежнему в
// ApplicationController.h.
#include "app/ApplicationController.h"
#include "ai/AiSettings.h"
#include "ai/FileTools.h"
#include "ai/ProjectIndex.h"
#include "ai/Skeleton.h"
#include "app/LayoutState.h"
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

QVariantMap ApplicationController::pythonSettings() const
{
    const PythonSettings settings = PythonSettings::load();
    QVariantMap map;
    map.insert(QStringLiteral("interpreter"), settings.interpreter);
    map.insert(QStringLiteral("testArguments"), settings.testArguments);
    map.insert(QStringLiteral("resolved"), pythonResolveInterpreter(settings, m_projectPath));
    map.insert(QStringLiteral("path"), PythonSettings::filePath());
    return map;
}

bool ApplicationController::savePythonSettings(const QVariantMap &values)
{
    PythonSettings settings = PythonSettings::load();
    if (values.contains(QStringLiteral("interpreter")))
        settings.interpreter = values.value(QStringLiteral("interpreter")).toString().trimmed();
    if (values.contains(QStringLiteral("testArguments")))
        settings.testArguments = values.value(QStringLiteral("testArguments")).toString().trimmed();

    QString error;
    if (!settings.save(&error)) {
        postStatus(error);
        return false;
    }
    applyPythonSettings();
    postStatus(QStringLiteral("Python: %1").arg(m_python->interpreter()));
    return true;
}

QString ApplicationController::pythonSettingsPath() const
{
    return PythonSettings::filePath();
}

QVariantMap ApplicationController::editorSettings() const
{
    const EditorSettings settings = EditorSettings::load();
    QVariantMap map;
    map.insert(QStringLiteral("fontSize"), settings.fontSize);
    map.insert(QStringLiteral("wrapLines"), settings.wrapLines);
    map.insert(QStringLiteral("indentWidth"), settings.indentWidth);
    map.insert(QStringLiteral("autoClosingBrackets"),
               EditorSettings::autocloseModeName(settings.autoClosingBrackets));
    map.insert(QStringLiteral("autoClosingDelete"), settings.autoClosingDelete);
    map.insert(QStringLiteral("autoSurround"), settings.autoSurround);
    map.insert(QStringLiteral("trimTrailingWhitespace"), settings.trimTrailingWhitespace);
    map.insert(QStringLiteral("insertFinalNewline"), settings.insertFinalNewline);
    map.insert(QStringLiteral("formatOnSave"), settings.formatOnSave);
    map.insert(QStringLiteral("autosaveSeconds"), settings.autosaveSeconds);
    map.insert(QStringLiteral("autosaveMode"),
               EditorSettings::autosaveModeName(settings.autosaveMode));
    map.insert(QStringLiteral("ghostText"), settings.ghostText);
    map.insert(QStringLiteral("autoOpenDroppedFile"), settings.autoOpenDroppedFile);
    map.insert(QStringLiteral("scrollWheelLines"), settings.scrollWheelLines);
    map.insert(QStringLiteral("path"), EditorSettings::filePath());
    return map;
}

bool ApplicationController::saveEditorSettings(const QVariantMap &values)
{
    // Загрузка-правка-запись, как у прочих настроек: незнакомые ключи черновика
    // не затирают то, чего в окне нет.
    EditorSettings settings = EditorSettings::load();
    if (values.contains(QStringLiteral("fontSize")))
        settings.fontSize = values.value(QStringLiteral("fontSize")).toInt();
    if (values.contains(QStringLiteral("wrapLines")))
        settings.wrapLines = values.value(QStringLiteral("wrapLines")).toBool();
    if (values.contains(QStringLiteral("indentWidth")))
        settings.indentWidth = values.value(QStringLiteral("indentWidth")).toInt();
    if (values.contains(QStringLiteral("autoClosingBrackets")))
        settings.autoClosingBrackets = EditorSettings::autocloseModeFromName(
            values.value(QStringLiteral("autoClosingBrackets")).toString());
    if (values.contains(QStringLiteral("autoClosingDelete")))
        settings.autoClosingDelete = values.value(QStringLiteral("autoClosingDelete")).toBool();
    if (values.contains(QStringLiteral("autoSurround")))
        settings.autoSurround = values.value(QStringLiteral("autoSurround")).toBool();
    if (values.contains(QStringLiteral("trimTrailingWhitespace")))
        settings.trimTrailingWhitespace =
            values.value(QStringLiteral("trimTrailingWhitespace")).toBool();
    if (values.contains(QStringLiteral("insertFinalNewline")))
        settings.insertFinalNewline = values.value(QStringLiteral("insertFinalNewline")).toBool();
    if (values.contains(QStringLiteral("formatOnSave")))
        settings.formatOnSave = values.value(QStringLiteral("formatOnSave")).toBool();
    if (values.contains(QStringLiteral("autosaveSeconds")))
        settings.autosaveSeconds = values.value(QStringLiteral("autosaveSeconds")).toInt();
    if (values.contains(QStringLiteral("autosaveMode")))
        settings.autosaveMode = EditorSettings::autosaveModeFromName(
            values.value(QStringLiteral("autosaveMode")).toString());
    if (values.contains(QStringLiteral("ghostText")))
        settings.ghostText = values.value(QStringLiteral("ghostText")).toBool();
    if (values.contains(QStringLiteral("autoOpenDroppedFile")))
        settings.autoOpenDroppedFile = values.value(QStringLiteral("autoOpenDroppedFile")).toBool();
    if (values.contains(QStringLiteral("scrollWheelLines")))
        settings.scrollWheelLines = values.value(QStringLiteral("scrollWheelLines")).toInt();

    QString error;
    if (!settings.save(&error)) {
        postStatus(error);
        return false;
    }
    // Границы — в EditorSettings::save: из окна пришло уже обрезанное.
    const EditorSettings saved = EditorSettings::load();
    emit editorSettingsChanged();
    postStatus(
        QStringLiteral("Редактор: шрифт %1 px, шаг %2").arg(saved.fontSize).arg(saved.indentWidth));
    return true;
}

QString ApplicationController::editorSettingsPath() const
{
    return EditorSettings::filePath();
}

int ApplicationController::zoomEditorFont(int delta)
{
    EditorSettings settings = EditorSettings::load();
    const int before = settings.fontSize;
    // 0 — сброс к значению по умолчанию: так же ведёт себя Ctrl+0 в чужих IDE.
    // Берём его у самой структуры, чтобы умолчание осталось в одном месте.
    settings.fontSize = delta == 0 ? EditorSettings{}.fontSize
                                   : qBound(EditorSettings::kMinFontSize, before + delta,
                                            EditorSettings::kMaxFontSize);
    // Уже на границе (или сброс в тот же размер): файл не трогаем и сигнал не
    // будим — иначе Ctrl+колесо на 9 px переписывало бы ini на каждый щелчок.
    if (settings.fontSize == before)
        return before;

    QString error;
    if (!settings.save(&error)) {
        postStatus(error);
        return before;
    }
    // Значение после записи — из файла: у save свои границы.
    const int saved = EditorSettings::load().fontSize;
    emit editorSettingsChanged();
    postStatus(QStringLiteral("Редактор: шрифт %1 px").arg(saved));
    return saved;
    }

    // Ghost-text: подсказка продолжения строки. Настройка — в editor.ini
    // (editor.ghostText), провайдер — тот же, что у чата (ai.ini): второго места с
    // ключом и моделью не заводим. Выключено или провайдер не настроен — клиент
    // молчит и снимает прежнюю подсказку.
    void ApplicationController::requestGhostText(int position)
    {
    const EditorSettings editor = EditorSettings::load();
    const AiSettings ai = AiSettings::load();
    const bool provider = !ai.apiKey.isEmpty() || ai.isCustomBase();
    if (!editor.ghostText || !m_activeDocument || !provider
            || m_activeDocument->filePath().isEmpty()) {
        m_ghostText->cancel();
        return;
    }
    m_ghostText->setProvider(ai.baseUrl, ai.apiKey, ai.model, ai.authHeader, ai.authPrefix);
    // Язык — тот же, что у языковых серверов: второй таблицы расширений не
    // заводим, да и модели он нужен только для подсказки о синтаксисе.
    const QString path = m_activeDocument->filePath();
    m_ghostText->request(path, LspManager::languageForPath(path),
                         m_activeDocument->contents(), position);
    }

    void ApplicationController::cancelGhostText()
    {
    m_ghostText->cancel();
    }

    // Раскладка окна: три флажка в шапке («Проводник», «Редактор», «Чат»).
    // Ключи совпадают с именами панелей в Main.qml; ключа нет в файле — панель
    // видна (LayoutState читает так же: пустой файл — всё на месте).
    QVariantMap ApplicationController::panelVisibility() const
    {
    const LayoutState::Panels panels = LayoutState::load();
    QVariantMap map;
    map.insert(QStringLiteral("explorer"), panels.explorer);
    map.insert(QStringLiteral("editor"), panels.editor);
    map.insert(QStringLiteral("chat"), panels.chat);
    return map;
    }

    void ApplicationController::savePanelVisibility(const QVariantMap &values)
    {
    // Загрузка-правка-запись, как у прочих настроек: пришёл один ключ —
    // остальные два остаются какими были.
    LayoutState::Panels panels = LayoutState::load();
    if (values.contains(QStringLiteral("explorer")))
        panels.explorer = values.value(QStringLiteral("explorer")).toBool();
    if (values.contains(QStringLiteral("editor")))
        panels.editor = values.value(QStringLiteral("editor")).toBool();
    if (values.contains(QStringLiteral("chat")))
        panels.chat = values.value(QStringLiteral("chat")).toBool();
    QString error;
    if (!LayoutState::save(panels, &error))
        qWarning("%s", qUtf8Printable(error));
    }
