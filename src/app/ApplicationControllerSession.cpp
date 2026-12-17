// Снимок сессии (hot exit), состояние дерева и история поиска.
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

SessionSnapshot::Session ApplicationController::currentSession() const
{
    SessionSnapshot::Session session;
    session.projectPath = m_projectPath;
    // Строка активной вкладки — тем же числом, что и в полосе: так
    // восстановление найдёт её без пересчёта.
    session.activeIndex = m_activeIndex;
    for (int i = 0; i < m_documents->count(); ++i) {
        CodeDocument *doc = m_documents->documentAt(i);
        if (!doc)
            continue;
        // Буфер правок — взгляд на результаты поиска, а не файл: после
        // перезапуска он собирается заново, а снимок его текста восстановил бы
        // вкладку «Без имени» без связи с поиском и файлами.
        if (m_multiBuffer && doc == m_multiBuffer->document())
            continue;
        SessionSnapshot::Entry entry;
        // Путь вкладки — то, по чему восстановление найдёт файл на диске:
        // без него любая вкладка становится «Без имени» с текстом из снимка.
        entry.path = doc->filePath();
        // Имя есть только у вкладки без файла: у остальных оно берётся из пути.
        if (entry.path.isEmpty())
            entry.displayName = doc->fileName();
        entry.bom = doc->hasBom();
        entry.crlf = doc->hasCrlf();
        entry.modified = doc->isModified();
        entry.line = doc->caretLine();
        entry.column = doc->caretColumn();
        if (SessionSnapshot::needsText(entry.path, entry.modified)) {
            entry.text = doc->contents();
            entry.hasText = true;
        }
        session.entries.append(entry);
    }
    return session;
}

QString ApplicationController::saveSession()
{
    // Смоук вёрстки не трогает боевой снимок: свои вкладки он открывает сам, а
    // чужую сессию разработчика ему видеть нечего. Свой файл у сценария session
    // есть (CHUI_SESSION_JSON), его писать можно.
#if defined(CHUI_DEBUG_HOOKS)
    const QString debugUi = qEnvironmentVariable("CHUI_DEBUG_UI");
    if (!debugUi.isEmpty() && !qEnvironmentVariableIsSet("CHUI_SESSION_JSON"))
        return {};
#endif

    const SessionSnapshot::Session session = currentSession();
    const QString json = SessionSnapshot::toJson(session);
    // Сравнение с прошлым записанным: таймер стучит каждые двадцать секунд, а
    // вкладки и текст между ними чаще всего те же — переписывать мегабайты
    // незачем.
    if (json == m_lastSessionJson)
        return {};

    QString error;
    if (!SessionSnapshot::write(json, &error)) {
        postStatus(error);
        return error;
    }
    m_lastSessionJson = json;
    return {};
}

// --- состояние дерева проводника -------------------------------------------

QVariantMap ApplicationController::treeState(const QString &root) const
{
    // Состояния нет (или файл испорчен) — пустой словарь: дерево откроется как
    // раньше. Говорить об этом в статусе нечего: человек не делал ничего, что
    // могло бы не получиться.
    TreeRestoreState state;
    if (!TreeState::load(root, &state, nullptr))
        return {};

    QVariantMap out;
    out.insert(QStringLiteral("expanded"), state.expanded);
    out.insert(QStringLiteral("selected"), state.selected);
    out.insert(QStringLiteral("scrollRow"), state.scrollRow);
    return out;
}

bool ApplicationController::saveTreeState(const QString &root, const QVariantMap &state)
{
    TreeRestoreState restored;
    // Из QML приходит массив строк: QVariantList терпит и его, и QStringList.
    const QVariantList expanded = state.value(QStringLiteral("expanded")).toList();
    for (const QVariant &value : expanded) {
        const QString path = value.toString();
        if (!path.isEmpty())
            restored.expanded.append(path);
    }
    restored.selected = state.value(QStringLiteral("selected")).toString();
    restored.scrollRow = qMax(0, state.value(QStringLiteral("scrollRow")).toInt());

    QString error;
    if (!TreeState::save(root, restored, &error)) {
        postStatus(error);
        return false;
    }
    return true;
}

// Обе истории лежат в одном файле, поэтому читаются одной загрузкой: два
// отдельных load на каждое открытие панели — это два чтения find.json ради
// строк, которые нужны вместе.
static FindHistory::Lists readFindHistory()
{
    FindHistory::Lists lists;
    // Истории ещё нет или файл испорчен — пустые списки: панель откроется с
    // пустым полем. Говорить об этом в статусе нечего, человек ничего не терял.
    FindHistory::load(&lists, nullptr);
    return lists;
}

QStringList ApplicationController::findHistory() const
{
    return readFindHistory().searches;
}

QStringList ApplicationController::findReplaceHistory() const
{
    return readFindHistory().replacements;
}

void ApplicationController::rememberFind(const QString &needle)
{
    if (needle.trimmed().isEmpty())
        return;
    const FindHistory::Lists kept = FindHistory::remember(readFindHistory(), needle);
    // История — удобство, а не данные: сбой записи (нет прав, диск) не должен
    // ни всплывать в статусе, ни мешать поиску, который уже нашёл вхождения.
    FindHistory::save(kept, nullptr);
}

void ApplicationController::rememberReplace(const QString &replacement)
{
    // Полностью пустую замену не запоминаем: подставлять в поле нечего, а место
    // в списке она бы заняла (строка из пробелов — другое дело, это правка).
    if (replacement.isEmpty())
        return;
    const FindHistory::Lists kept = FindHistory::rememberReplace(readFindHistory(), replacement);
    FindHistory::save(kept, nullptr);
}

void ApplicationController::clearFindHistory()
{
    // Пустой файл вместо удаления: путь остаётся прежним, и следующий запрос
    // просто ляжет на место прежних. Оба списка — это одна история.
    FindHistory::save(FindHistory::Lists{}, nullptr);
}

void ApplicationController::restoreSession()
{
    // Сценарии смоука готовят своё окно сами: чужая сессия сдвигала бы им числа
    // (вкладок, строк), а сценарий session свой снимок пишет сам — до загрузки QML.
#if defined(CHUI_DEBUG_HOOKS)
    const QString debugUi = qEnvironmentVariable("CHUI_DEBUG_UI");
    if (!debugUi.isEmpty() && debugUi != QLatin1String("session"))
        return;
#endif

    SessionSnapshot::Session session;
    QString error;
    if (!SessionSnapshot::load(&session, &error)) {
        if (!error.isEmpty()) {
            postStatus(error);
            // Испорченный снимок больше не с чем сверять: повторять ошибку на
            // каждом старте нельзя, а пользы от него уже нет.
            QFile::remove(SessionSnapshot::filePath());
        }
        return;
    }
    if (session.isEmpty())
        return;

    int missing = 0;
    int lostText = 0;
    // Строки вкладок по строкам снимка: открытые ранее вкладки (и пропущенные
    // строки) сдвигают нумерацию, и номер активной вкладки из снимка сам по
    // себе уже ничего не значит.
    QVector<int> rows(session.entries.size(), -1);
    for (int i = 0; i < session.entries.size(); ++i) {
        const SessionSnapshot::Entry &entry = session.entries[i];
        // Файл уже открыт — второй вкладки на тот же путь не бывает.
        if (!entry.path.isEmpty() && documentByPath(entry.path))
            continue;
        // Файл удалили, пока окно было закрыто: открывать нечего.
        if (!entry.path.isEmpty() && !QFileInfo::exists(entry.path)) {
            ++missing;
            continue;
        }

        auto *doc = new CodeDocument(this);
        if (entry.hasText && (entry.modified || entry.path.isEmpty())) {
            // Текст из снимка — и без чтения файла: на диске может быть старая
            // версия, а в буфере несохранённое.
            doc->restoreFromSnapshot(entry.path, entry.displayName, entry.text, entry.bom,
                                     entry.crlf, entry.modified);
        } else {
            QString why;
            if (entry.path.isEmpty() || !doc->load(entry.path, &why)) {
                delete doc;
                ++missing;
                continue;
            }
        }
        if (entry.textDropped)
            ++lostText;
        doc->noteCaret(entry.line, entry.column);
        rows[i] = adoptDocument(doc);
    }

    int restored = 0;
    for (int row : std::as_const(rows)) {
        if (row >= 0)
            ++restored;
    }
    if (restored == 0) {
        // Восстанавливать было нечего: об этом стоит сказать, иначе снимок
        // выглядит как потерянная сессия.
        const int skipped = session.entries.size() + session.droppedEntries;
        postStatus(
            QStringLiteral("Снимок сессии: вкладок не восстановлено (записей: %1)").arg(skipped));
        return;
    }

    // Активная вкладка — та, что была активной; если её файла нет — последняя.
    const int wanted = (session.activeIndex >= 0 && session.activeIndex < rows.size())
                           ? rows[session.activeIndex]
                           : -1;
    const int activeRow = wanted >= 0 ? wanted : m_documents->count() - 1;
    setActiveIndexInternal(activeRow);

    QStringList parts;
    parts.append(QStringLiteral("Восстановлено вкладок: %1").arg(restored));
    if (missing > 0)
        parts.append(QStringLiteral("не найдено: %1").arg(missing));
    if (session.droppedEntries > 0)
        parts.append(QStringLiteral("не влезло в снимок: %1").arg(session.droppedEntries));
    if (lostText > 0)
        parts.append(QStringLiteral("правки не сохранены: %1").arg(lostText));
    postStatus(parts.join(QStringLiteral("; ")));
}
