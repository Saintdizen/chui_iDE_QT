#include "lsp/LspManager.h"
#include "project/ProjectPath.h"
#include "python/PythonSettings.h"

#include "lsp/LspClient.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>

namespace {

// Пауза набора перед didChange: сервер разбирает весь документ, и на каждый
// символ это была бы заметная нагрузка. 120 мс — между «строчит» и «видно
// сразу после того, как руки остановились». За паузу правки копятся: в
// didChange уходит одна пачка диапазонов (или один итоговый текст), а не
// по уведомлению на символ.
constexpr int kUpdateDelayMs = 120;

// Применить накопленные правки к тексту: тем же порядком, каким их применит
// сервер. Нужно, чтобы m_openText оставался тем текстом, который сервер знает.
QString applyChanges(const QString &text, const QVector<LspClient::TextChange> &changes)
{
    QString out = text;
    for (const LspClient::TextChange &change : changes) {
        const int position = qBound(0, change.position, out.size());
        const int removed = qBound(0, change.removed, out.size() - position);
        out = out.left(position) + change.text + out.mid(position + removed);
    }
    return out;
}

// Подмена реестра тестами: язык → программа и аргументы.
QHash<QString, QStringList> &registryOverride()
{
    static QHash<QString, QStringList> override;
    return override;
}

} // namespace

LspManager::LspManager(QObject *parent) : QObject(parent)
{
    // Настройки читаются один раз при старте: дальше их меняет лист
    // «Языковые серверы» через setSettings.
    m_settings = LspSettings::load();
}

LspManager::~LspManager() = default;

QString LspManager::languageForPath(const QString &path)
{
    // Реестр расширений — в LspSettings: его же показывает лист настроек.
    return lspLanguageForPath(path);
}

void LspManager::setServerOverride(const QHash<QString, QStringList> &servers)
{
    registryOverride() = servers;
}

void LspManager::clearServerOverride()
{
    registryOverride().clear();
}

LspManager::ServerSpec LspManager::specForLanguage(const QString &language) const
{
    ServerSpec spec;
    for (const LspLanguageDefaults &defaults : lspDefaultLanguages()) {
        if (defaults.language != language)
            continue;
        spec.programs = defaults.programs;
        spec.arguments = defaults.arguments;
        spec.languageId = defaults.language;
        break;
    }

    // Файл настроек важнее реестра: им человек и выбирает свой сервер.
    // Пустая программа — «искать кандидатов из реестра», пустой корень —
    // «корень проекта».
    if (const LspServerSettings *server = m_settings.serverFor(language)) {
        spec.enabled = server->enabled;
        // «clangd» в поле — это ещё реестр (load() подставил первого
        // кандидата): тогда пробуем весь список, иначе clangd-18 из
        // дистрибутива не нашёлся бы никогда. Чужое значение — ровно оно.
        const QStringList candidates = lspProgramCandidates(*server);
        if (!candidates.isEmpty())
            spec.programs = candidates;
        spec.arguments = server->arguments;
        spec.initializationOptions = server->initializationOptions;
        spec.root = server->root;
        if (spec.languageId.isEmpty())
            spec.languageId = language;
    }

    // Подмена из окружения важнее файла: ею тест подсовывает заглушку вместо
    // clangd, а отладка — свой сервер с другим набором аргументов.
    const QStringList override = programOverride(language);
    if (!override.isEmpty()) {
        spec.programs = {override.first()};
        spec.arguments = override.mid(1);
        if (spec.languageId.isEmpty())
            spec.languageId = language;
    }

    // Python: pylsp запускается интерпретатором проекта, а не первым в PATH.
    // Иначе сервер разбирал бы импорты системным питоном и красил бы красным
    // пакеты venv, которые в этом окружении есть. Своя программа в lsp.ini —
    // это выбор человека, его не трогаем; окружение (CHUI_LSP_PYTHON) важнее
    // всего — им тесты подсовывают заглушку.
    if (language == QLatin1String("python") && override.isEmpty()) {
        const LspServerSettings *server = m_settings.serverFor(language);
        const bool registryProgram =
            !server || server->program.isEmpty() || server->program == QLatin1String("pylsp");
        if (registryProgram) {
            const QString interpreter = pythonPreferredInterpreter(PythonSettings::load(), m_root);
            // Только если в этом интерпретаторе pylsp действительно есть:
            // `python -m pylsp` без модуля — это «сервер не запустился», а
            // pylsp из PATH (или из своего venv вроде ~/.venvs/pylsp, прописанного
            // программой) работал и до этого.
            if (!interpreter.isEmpty() && pythonHasModule(interpreter, QStringLiteral("pylsp"))) {
                spec.programs = {interpreter};
                spec.arguments =
                    QStringList{QStringLiteral("-m"), QStringLiteral("pylsp")} + spec.arguments;
            }
        }
    }
    return spec;
}

QStringList LspManager::programOverride(const QString &language)
{
    // CHUI_LSP_CPP="clangd-18 --log=error" — одна строка, аргументы через пробел;
    // кавычки понимаются, так что путь с пробелами тоже переживёт (QProcess).
    const QByteArray key = "CHUI_LSP_" + language.toUpper().toUtf8();
    const QString value = qEnvironmentVariable(key.constData()).trimmed();
    if (value.isEmpty())
        return {};
    return QProcess::splitCommand(value);
}

QString LspManager::sessionKey(const QString &language, const QString &root)
{
    // Пустой корень — «как у языка»: так ключ сервера проекта остаётся просто
    // языком, и все прежние места (настройки, перезапуск) узнают его без правок.
    return root.isEmpty() ? language : language + QLatin1Char('@') + root;
}

bool LspManager::keyHasLanguage(const QString &key, const QString &language)
{
    return key == language || key.startsWith(language + QLatin1Char('@'));
}

QString LspManager::rootForPath(const QString &path, const QString &language) const
{
    if (m_root.isEmpty())
        return {};
    // Файл в проекте: корень проекта (или свой корень языка из lsp.ini).
    if (ProjectPath::inside(m_root, path))
        return {};
    // Файл вне проекта: второй сервер того же языка с корнем в каталоге первого
    // такого файла. Тот же clangd разберёт и следующий файл из другого каталога
    // (в didOpen уходит полный путь), а сервер проекта, которому чужой файл
    // отдали бы с его корнем, отвечал бы про него по чужому индексу.
    const auto known = m_foreignRoot.constFind(language);
    return known == m_foreignRoot.constEnd() ? QFileInfo(path).absolutePath() : known.value();
}

bool LspManager::hasLanguage(const QString &language) const
{
    for (const QString &key : m_failed) {
        if (keyHasLanguage(key, language))
            return true;
    }
    for (const QString &key : m_openSession) {
        if (keyHasLanguage(key, language))
            return true;
    }
    for (auto it = m_sessions.constBegin(); it != m_sessions.constEnd(); ++it) {
        if (keyHasLanguage(it.key(), language))
            return true;
    }
    return false;
}

int LspManager::runningCount() const
{
    int count = 0;
    for (const Session &session : m_sessions) {
        if (session.client && session.client->running())
            ++count;
    }
    return count;
}

void LspManager::setProjectRoot(const QString &path)
{
    const QString absolute = path.isEmpty() ? QString() : QDir(path).absolutePath();
    if (absolute == m_root)
        return;

    // Правки, ещё не ушедшие серверу, вливаем в текст: иначе stopAll их
    // выкинет, а новый сервер получил бы в didOpen устаревший текст.
    const QStringList openPaths = m_openSession.keys();
    for (const QString &openPath : openPaths)
        foldPendingChanges(openPath);
    // Сами открытые документы тоже переживают смену корня: редактор не
    // переоткрывает вкладки, и без повторного didOpen диагностика и
    // подсказки по ним пропали бы до закрытия/открытия файла.
    const QHash<QString, QString> openText = m_openText;

    // Сервер держит индекс конкретного дерева: с новым корнем его надо поднять
    // заново, иначе он будет отвечать про старый проект.
    stopAll();
    m_root = absolute;
    // Каталоги «вне проекта» были привязаны к старому корню: там теперь свои.
    m_foreignRoot.clear();

    // Документы уйдут уже новым серверам — каждый в своём языке и корне.
    for (auto it = openText.constBegin(); it != openText.constEnd(); ++it)
        openDocument(it.key(), it.value());
}

QString LspManager::signatureFor(const QString &language) const
{
    const ServerSpec spec = specForLanguage(language);
    // Включённость меняет поведение так же, как программа: выключенный сервер
    // должен погаснуть, включённый — подняться.
    return QStringList{spec.enabled ? QStringLiteral("on") : QStringLiteral("off"),
                       spec.programs.join(QLatin1Char('|')),
                       spec.arguments.join(QLatin1Char('|')),
                       spec.initializationOptions,
                       spec.root,
                       spec.languageId}
        .join(QLatin1Char('#'));
}

void LspManager::setSettings(const LspSettings &settings)
{
    QStringList before;
    for (const LspLanguageDefaults &defaults : lspDefaultLanguages())
        before.append(signatureFor(defaults.language));

    m_settings = settings;

    // Перезапускаются только те языки, у которых изменился итоговый запуск:
    // правка аргументов python не должна гасить clangd с его индексом.
    QStringList changed;
    int index = 0;
    for (const LspLanguageDefaults &defaults : lspDefaultLanguages()) {
        if (index >= before.size() || before.at(index) != signatureFor(defaults.language))
            changed.append(defaults.language);
        ++index;
    }
    for (const QString &language : std::as_const(changed)) {
        if (hasLanguage(language))
            restartLanguage(language);
    }
}

void LspManager::restartLanguage(const QString &language)
{
    // Какие сессии языка открывали документы: их и поднимаем заново — и сервер
    // проекта, и сервер чужого каталога (если такой был).
    QSet<QString> keys;
    for (auto it = m_openSession.constBegin(); it != m_openSession.constEnd(); ++it) {
        if (!keyHasLanguage(it.value(), language))
            continue;
        keys.insert(it.value());
        foldPendingChanges(it.key());
    }

    // Роняем все сессии языка: и проектную, и внепроектную.
    const QStringList live = m_sessions.keys();
    for (const QString &key : live) {
        if (!keyHasLanguage(key, language))
            continue;
        const Session session = m_sessions.take(key);
        if (!session.client)
            continue;
        session.client->stop();
        session.client->deleteLater();
    }
    // Сервер, который не поднялся, с новой настройкой надо поискать заново.
    for (const QString &key : m_failed.values()) {
        if (keyHasLanguage(key, language))
            m_failed.remove(key);
    }
    if (keys.isEmpty())
        return;
    // Документы уйдут новым серверам сами — didOpen соберётся из m_openText
    // (см. flushPendingDocuments), когда тот ответит на initialize.
    for (const QString &key : std::as_const(keys)) {
        const QString root = key == language ? QString() : key.mid(language.size() + 1);
        if (LspClient *client = ensureSession(language, root)) {
            if (client->isReady())
                flushPendingDocuments(client, key);
        }
    }
}

void LspManager::foldPendingChanges(const QString &path)
{
    // Правки, ещё не ушедшие серверу, вставляем в текст, который знает
    // менеджер: новый сервер получит их didOpen-ом, а не потеряет.
    const QVector<LspClient::TextChange> changes = m_pendingChanges.take(path);
    const QString replaced = m_fullUpdates.take(path);
    if (changes.isEmpty() && replaced.isNull())
        return;
    m_openText.insert(path,
                      applyChanges(replaced.isNull() ? m_openText.value(path) : replaced, changes));
}

LspClient *LspManager::ensureSession(const QString &language, const QString &root)
{
    if (language.isEmpty() || m_root.isEmpty())
        return nullptr;
    if (qEnvironmentVariableIsSet("CHUI_LSP_OFF"))
        return nullptr;

    // Пустой корень — сервер языка: корень проекта или свой из lsp.ini. Корень,
    // названный вызывающим, — второй сервер для файла вне проекта (rootForPath),
    // и ключ у него свой: чужие файлы не должны попасть в индекс проекта.
    const QString key = sessionKey(language, root);
    const auto alive = m_sessions.constFind(key);
    if (alive != m_sessions.constEnd() && alive->client)
        return alive->client;
    // Сервер, который уже не поднялся, второй раз не ищем: иначе каждый
    // открытый файл стоил бы бесполезного поиска в PATH и записи в лог.
    if (m_failed.contains(key))
        return nullptr;

    ServerSpec spec = specForLanguage(language);
    if (!spec.enabled) {
        // Выключено в настройках: программу не ищем и «не найден» не пишем.
        emit statusChanged(QStringLiteral("LSP %1: выключен в настройках").arg(language));
        return nullptr;
    }
    // Свой корень у языка (монорепозиторий) важнее корня проекта; названный
    // вызывающим — важнее обоих: он и есть причина, по которой сессия вторая.
    const QString serverRoot =
        !root.isEmpty() ? root : (spec.root.isEmpty() ? m_root : QDir(spec.root).absolutePath());
    // Подпись в статусе: у сервера проекта — просто язык, у сервера чужого
    // каталога — ещё и каталог. Иначе две строки «LSP cpp: работает» выглядели
    // бы повтором одной, а это разные серверы.
    const QString label =
        root.isEmpty()
            ? language
            : QStringLiteral("%1 (вне корня: %2)").arg(language, QFileInfo(serverRoot).fileName());
    QString program;
    for (const QString &candidate : std::as_const(spec.programs)) {
        // Путь — это уже выбранный руками сервер (override). Имя ищется
        // сначала в node_modules/.bin корня, потом в PATH: локальный пакет npm
        // в PATH не попадает, пока его не запустят через npx.
        program = lspResolveProgram(candidate, serverRoot);
        if (!program.isEmpty())
            break;
    }
    if (program.isEmpty()) {
        m_failed.insert(key);
        qInfo("[INFO] LSP %s: сервер не найден (%s)", qUtf8Printable(label),
              qUtf8Printable(spec.programs.join(QLatin1String("/"))));
        emit statusChanged(QStringLiteral("LSP %1: сервер не найден").arg(label));
        return nullptr;
    }

    auto *client = new LspClient(this);
    connect(client, &LspClient::failed, this, [this, label, key](const QString &reason) {
        m_failed.insert(key);
        emit statusChanged(QStringLiteral("LSP %1: %2").arg(label, reason));
    });
    connect(client, &LspClient::ready, this, [this, client, label, key]() {
        emit statusChanged(QStringLiteral("LSP %1: работает").arg(label));
        flushPendingDocuments(client, key);
    });
    connect(client, &LspClient::diagnostics, this, &LspManager::diagnostics);
    connect(client, &LspClient::pullDiagnostics, this, &LspManager::pullDiagnostics);
    connect(client, &LspClient::semanticTokens, this, &LspManager::semanticTokens);
    connect(client, &LspClient::hoverResult, this, &LspManager::hover);
    connect(client, &LspClient::definitionResult, this, &LspManager::definition);
    connect(client, &LspClient::implementationResult, this, &LspManager::implementation);
    connect(client, &LspClient::typeDefinitionResult, this, &LspManager::typeDefinition);
    connect(client, &LspClient::referencesResult, this, &LspManager::references);
    connect(client, &LspClient::workspaceSymbolsResult, this, &LspManager::workspaceSymbols);
    connect(client, &LspClient::documentSymbolsResult, this, &LspManager::documentSymbols);
    connect(client, &LspClient::callHierarchyResult, this, &LspManager::callHierarchy);
    connect(client, &LspClient::completionResult, this, &LspManager::completion);
    connect(client, &LspClient::signatureHelpResult, this, &LspManager::signatureHelp);
    connect(client, &LspClient::inlayHintsResult, this, &LspManager::inlayHints);
    connect(client, &LspClient::prepareRenameResult, this, &LspManager::prepareRename);
    connect(client, &LspClient::renameResult, this, &LspManager::rename);
    connect(client, &LspClient::rangeFormattingResult, this, &LspManager::rangeFormatting);
    connect(client, &LspClient::formattingResult, this, &LspManager::formatting);
    connect(client, &LspClient::codeActionsResult, this, &LspManager::codeActions);
    connect(client, &LspClient::codeActionEditResult, this, &LspManager::codeActionEdit);
    connect(client, &LspClient::message, this, [this, label](const QString &text) {
        emit statusChanged(QStringLiteral("LSP %1: %2").arg(label, text));
    });

    // Каталог сборки qmlls сам не ищет: если он нужен для разбора собственных
    // QML-модулей проекта, его передают руками через CHUI_LSP_QML
    // ("qmlls6 --no-cmake-calls -b build"): автоматическая
    // подстановка проверялась и результата не изменила — зато обещает больше,
    // чем делает.
    LspClient::ServerConfig config;
    config.program = program;
    config.arguments = spec.arguments;
    config.languageId = spec.languageId.isEmpty() ? language : spec.languageId;
    if (!spec.initializationOptions.isEmpty()) {
        // Проверка уже была в листе настроек; здесь молчаливая: строку вместо
        // объекта сервер вправе не понять, поэтому битый JSON не отправляем.
        QJsonParseError parseError{};
        const QJsonDocument doc =
            QJsonDocument::fromJson(spec.initializationOptions.toUtf8(), &parseError);
        if (parseError.error == QJsonParseError::NoError && (doc.isObject() || doc.isArray()))
            config.initializationOptions =
                doc.isObject() ? QJsonValue(doc.object()) : QJsonValue(doc.array());
        else
            qInfo("[WARN] LSP %s: initializationOptions — не JSON, пропущены",
                  qUtf8Printable(label));
    }
    if (!client->start(config, serverRoot)) {
        m_failed.insert(key);
        client->deleteLater();
        return nullptr;
    }
    m_sessions.insert(key, Session{language, serverRoot, client});
    // Каталог второго сервера запоминаем: следующий файл вне проекта пойдёт
    // тому же серверу, а не поднимет ещё один (см. m_foreignRoot).
    if (!root.isEmpty())
        m_foreignRoot.insert(language, root);
    emit statusChanged(QStringLiteral("LSP %1: запускается").arg(label));
    // Локальный typescript-language-server без пакета typescript поднимается,
    // но на первый же запрос отвечает «Cannot find module 'typescript'»:
    // сказать об этом сейчас дешевле, чем искать причину по пустым подсказкам.
    if (!lspTypeScriptInstalled(serverRoot) &&
        program.startsWith(QDir(serverRoot).filePath(QStringLiteral("node_modules")))) {
        // Говорим именно про tsserver.js: пакет typescript может быть и без
        // него — так приходит TypeScript 7, где файла нет вовсе.
        qInfo("[WARN] LSP %s: рядом нет node_modules/typescript/lib/tsserver.js",
              qUtf8Printable(label));
        emit statusChanged(QStringLiteral("LSP %1: нет typescript/lib/tsserver.js (%2)")
                               .arg(label, lspInstallHint(config.languageId)));
    }
    return client;
}

void LspManager::openDocument(const QString &path, const QString &text)
{
    if (path.isEmpty())
        return;
    const QString language = languageForPath(path);
    if (language.isEmpty())
        return;
    // Корень сервера: пустой — сервер языка (корень проекта), иначе — второй
    // сервер для файла вне проекта (см. rootForPath). Ключ сессии считается тем
    // же способом, что и при запуске: иначе закрытие искало бы не того клиента.
    const QString root = rootForPath(path, language);
    m_openText.insert(path, text);
    m_openSession.insert(path, sessionKey(language, root));
    // Документ открывается заново целиком: накопленные правки уже в тексте.
    m_pendingChanges.remove(path);
    m_fullUpdates.remove(path);

    LspClient *client = ensureSession(language, root);
    if (!client)
        return;
    if (!client->isReady()) {
        // Сервер ещё поднимается: документ уйдёт didOpen-ом по сигналу ready.
        return;
    }
    client->openDocument(path, text);
    client->requestSemanticTokens(path);
    // Диагностика по запросу — для серверов, которые её объявили. clangd 18
    // diagnosticProvider не объявляет и шлёт только push (проверено живьём
    // на 18.1.3), так что у него этот вызов — no-op. Решает клиент: без
    // diagnosticProvider запрос не уходит.
    client->requestDiagnostics(path);
}

void LspManager::updateDocument(const QString &path, const QString &text)
{
    if (!m_openText.contains(path))
        return;
    // m_openText не трогаем: сервер ещё не знает нового текста, а диапазоны
    // накопленных после замены правок считаются именно от неё.
    m_fullUpdates.insert(path, text);
    // Правки, накопленные до полной замены, в ней уже учтены.
    m_pendingChanges.remove(path);
    scheduleUpdate(path);
}

void LspManager::updateDocument(const QString &path, int position, int removed,
                                const QString &inserted)
{
    if (!m_openText.contains(path))
        return;
    m_pendingChanges[path].append(LspClient::TextChange{position, removed, inserted});
    scheduleUpdate(path);
}

void LspManager::closeDocument(const QString &path)
{
    if (!m_openText.contains(path))
        return;
    const QString key = m_openSession.take(path);
    m_openText.remove(path);
    m_pendingChanges.remove(path);
    m_fullUpdates.remove(path);
    if (QTimer *timer = m_updateTimers.take(path)) {
        timer->stop();
        timer->deleteLater();
    }
    // Сессия могла так и не подняться (сервера нет) — тогда закрывать нечего.
    const auto session = m_sessions.constFind(key);
    if (session != m_sessions.constEnd() && session->client)
        session->client->closeDocument(path);
}

void LspManager::saveDocument(const QString &path)
{
    const auto session = m_sessions.constFind(m_openSession.value(path));
    if (session != m_sessions.constEnd() && session->client)
        session->client->saveDocument(path);
}

void LspManager::notifyFilesChanged(const QStringList &paths)
{
    if (paths.isEmpty())
        return;

    QStringList watched;
    for (const QString &path : std::as_const(paths)) {
        if (path.isEmpty())
            continue;
        // Открытый документ сервер ждёт не событием файловой системы, а
        // didChange: иначе его текст разошёлся бы с диском. Перечитываем файл
        // и шлём полную замену — правка агента шла мимо редактора.
        if (m_openText.contains(path)) {
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly))
                continue;
            const QString text = QString::fromUtf8(file.readAll());
            file.close();
            const auto session = m_sessions.constFind(m_openSession.value(path));
            if (session == m_sessions.constEnd() || !session->client || !session->client->isReady())
                continue; // сервер поднимется — didOpen возьмёт текст с диска
            LspClient *client = session->client;
            // Всё, что ещё не ушло серверу, перекрыто перечитанным файлом:
            // правки считались от старого текста, применялись бы к новому.
            m_pendingChanges.remove(path);
            m_fullUpdates.remove(path);
            if (QTimer *timer = m_updateTimers.take(path)) {
                timer->stop();
                timer->deleteLater();
            }
            m_openText.insert(path, text);
            client->changeDocument(path, text);
            // didSave сразу за didChange — не формальность: clangd 18.1.3
            // пересчитывает диагностику зависимых файлов (открытый .cpp при
            // правке его .h) только по сохранению. Проверено живьём: без
            // didSave a.cpp остаётся с диагностикой от старого заголовка.
            client->saveDocument(path);
            continue;
        }
        watched.append(path);
    }
    if (watched.isEmpty())
        return;

    // Событие уходит всем живым серверам, а не только «своему»: правка
    // заголовка касается и того языка, что держит .cpp рядом с ним, а гадать
    // о зависимостях — работа сервера, не наша.
    for (const Session &session : std::as_const(m_sessions)) {
        if (session.client && session.client->isReady())
            session.client->notifyFilesChanged(watched);
    }
    qInfo("[INFO] LSP watched changed files=%d", int(watched.size()));
}

bool LspManager::prepareDocument(const QString &path)
{
    if (path.isEmpty() || m_root.isEmpty())
        return false;
    const QString language = languageForPath(path);
    if (language.isEmpty())
        return false;
    // ensureSession и запускает сервер, и говорит «его нет» — один ответ на
    // оба вопроса, поэтому проверка тут одна. Сервер — того корня, к которому
    // относится файл: для файла вне проекта это второй сервер (rootForPath).
    if (!ensureSession(language, rootForPath(path, language)))
        return false;
    if (m_openText.contains(path))
        return true;
    QFile file(path);
    // Файл не читается — дальше спрашивать не о чем: ответ «нет» честнее,
    // чем молчание неоткрытого документа.
    if (!file.open(QIODevice::ReadOnly))
        return false;
    // UTF-8 без BOM: так же, как читает документы FileTools; в didOpen уйдёт
    // ровно то, что сервер смог бы прочитать сам с диска.
    const QString text = QString::fromUtf8(file.readAll());
    file.close();
    openDocument(path, text);
    return true;
}

QString LspManager::firstFileWithServer() const
{
    if (m_root.isEmpty())
        return {};
    // Служебные каталоги — те же, что у индекса проекта: в build и .git искать
    // исходник с сервером бессмысленно, а обход там дорогой.
    static const QStringList skip{QStringLiteral("build"), QStringLiteral(".git"),
                                  QStringLiteral("node_modules"), QStringLiteral(".cache"),
                                  QStringLiteral("__pycache__")};
    QStringList queue{m_root};
    int seen = 0;
    while (!queue.isEmpty() && seen < 500) {
        const QString dir = queue.takeFirst();
        const QFileInfoList entries = QDir(dir).entryInfoList(
            QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
        for (const QFileInfo &entry : entries) {
            if (entry.isDir()) {
                if (!skip.contains(entry.fileName()))
                    queue.append(entry.absoluteFilePath());
                continue;
            }
            if (++seen > 500)
                break;
            if (!languageForPath(entry.absoluteFilePath()).isEmpty())
                return entry.absoluteFilePath();
        }
    }
    return {};
}

bool LspManager::prepareWorkspaceSymbols()
{
    // Поиск по имени не привязан к файлу: годится любой живой сервер проекта,
    // который объявил workspaceSymbolProvider.
    for (const Session &session : std::as_const(m_sessions)) {
        if (session.client && session.client->isReady() &&
            session.client->supportsWorkspaceSymbols())
            return true;
    }
    // Ни один ещё не поднят: поднимаем сервер первого файла проекта. Он
    // ответит на initialize не сразу — вызывающий скажет «повтори» и не
    // получит ложного «не умеет».
    const QString path = firstFileWithServer();
    if (path.isEmpty())
        return false;
    LspClient *client = ensureSession(languageForPath(path));
    return client && client->isReady() && client->supportsWorkspaceSymbols();
}

void LspManager::requestWorkspaceSymbols(const QString &query)
{
    for (const Session &session : std::as_const(m_sessions)) {
        if (!session.client || !session.client->isReady() ||
            !session.client->supportsWorkspaceSymbols())
            continue;
        session.client->requestWorkspaceSymbols(query);
        return;
    }
}

void LspManager::requestDocumentSymbol(const QString &path)
{
    LspClient *client = sessionForPath(path);
    if (client)
        client->requestDocumentSymbol(path);
}

bool LspManager::supportsDocumentSymbol(const QString &path)
{
    LspClient *client = sessionForPath(path);
    return client && client->supportsDocumentSymbol();
}

bool LspManager::supportsReferences(const QString &path)
{
    // sessionForPath отдаёт только готового клиента: до initialize признаков
    // нет, и «не умеет» до ответа сервера — правда для вызывающего.
    LspClient *client = sessionForPath(path);
    return client && client->supportsReferences();
}

bool LspManager::supportsCallHierarchy(const QString &path)
{
    LspClient *client = sessionForPath(path);
    return client && client->supportsCallHierarchy();
}

bool LspManager::supportsIncomingCalls(const QString &path)
{
    LspClient *client = sessionForPath(path);
    return client && client->supportsIncomingCalls();
}

bool LspManager::supportsOutgoingCalls(const QString &path)
{
    LspClient *client = sessionForPath(path);
    return client && client->supportsOutgoingCalls();
}

QString LspManager::serverState(const QString &path) const
{
    const QString language = languageForPath(path);
    if (language.isEmpty())
        return QStringLiteral("none");
    // Ключ — той сессии, которая обслуживает именно этот файл: у файла вне
    // проекта это второй сервер, и готовность у него своя.
    const QString key = sessionKey(language, rootForPath(path, language));
    const auto session = m_sessions.constFind(key);
    if (session != m_sessions.constEnd() && session->client && session->client->isReady())
        return QStringLiteral("ready");
    // Живой или ещё не отмеченный как упавший — «поднимается»: prepareDocument
    // как раз его и запустил, а отказ «сервера нет» сейчас был бы ложью.
    if (!m_failed.contains(key))
        return QStringLiteral("starting");
    return QStringLiteral("none");
}

bool LspManager::supportsPullDiagnostics(const QString &path)
{
    LspClient *client = sessionForPath(path);
    return client && client->supportsPullDiagnostics();
}

LspClient *LspManager::sessionForPath(const QString &path)
{
    // Сессия — та, что открыла документ: у файла вне проекта это второй сервер.
    const auto session = m_sessions.constFind(m_openSession.value(path));
    if (session == m_sessions.constEnd() || !session->client || !session->client->isReady())
        return nullptr;
    return session->client;
}

void LspManager::requestHover(const QString &path, int line, int character)
{
    // Файл, о котором сервер не знает (закрыт, расширение без сервера), — не
    // наша забота: подсказки просто не будет.
    if (!m_openText.contains(path))
        return;
    if (LspClient *client = sessionForPath(path))
        client->requestHover(path, line, character);
}

void LspManager::requestDefinition(const QString &path, int line, int character)
{
    if (!m_openText.contains(path))
        return;
    if (LspClient *client = sessionForPath(path))
        client->requestDefinition(path, line, character);
}

void LspManager::requestImplementation(const QString &path, int line, int character)
{
    // Требования те же, что у определения: неоткрытый документ — запрос в
    // пустоту, а «реализации нет» было бы ложью.
    if (!m_openText.contains(path))
        return;
    if (LspClient *client = sessionForPath(path))
        client->requestImplementation(path, line, character);
}

void LspManager::requestTypeDefinition(const QString &path, int line, int character)
{
    if (!m_openText.contains(path))
        return;
    if (LspClient *client = sessionForPath(path))
        client->requestTypeDefinition(path, line, character);
}

bool LspManager::supportsImplementation(const QString &path)
{
    LspClient *client = sessionForPath(path);
    return client && client->supportsImplementation();
}

bool LspManager::supportsTypeDefinition(const QString &path)
{
    LspClient *client = sessionForPath(path);
    return client && client->supportsTypeDefinition();
}

void LspManager::requestReferences(const QString &path, int line, int character)
{
    // Если сервер не знает документа, запрос молча уйдёт в пустоту: агент
    // сначала зовёт prepareDocument и по ответу решает, слать ли запрос.
    if (!m_openText.contains(path))
        return;
    if (LspClient *client = sessionForPath(path))
        client->requestReferences(path, line, character);
}

void LspManager::requestCallHierarchy(const QString &path, int line, int character, bool outgoing)
{
    // Требование то же, что у references: неоткрытый документ — запрос в
    // пустоту, а «никто не зовёт» было бы ложью.
    if (!m_openText.contains(path))
        return;
    if (LspClient *client = sessionForPath(path))
        client->requestCallHierarchy(path, line, character, outgoing);
}

void LspManager::requestCompletion(const QString &path, int line, int character)
{
    // Требование то же, что у наведения: файл должен быть открыт у сервера,
    // иначе варианты пришли бы по чужой версии текста.
    if (!m_openText.contains(path))
        return;
    if (LspClient *client = sessionForPath(path))
        client->requestCompletion(path, line, character);
}

void LspManager::requestSignatureHelp(const QString &path, int line, int character)
{
    // Требование то же, что у наведения: файл должен быть открыт у сервера,
    // иначе подписи пришли бы по чужой версии текста.
    if (!m_openText.contains(path))
        return;
    LspClient *client = sessionForPath(path);
    // Без signatureHelpProvider запрос ушёл бы в пустоту, и попап параметров
    // не открылся бы никогда — без объяснения почему.
    if (client && client->supportsSignatureHelp())
        client->requestSignatureHelp(path, line, character);
}

void LspManager::requestInlayHints(const QString &path, int startLine, int endLine)
{
    if (!m_openText.contains(path))
        return;
    LspClient *client = sessionForPath(path);
    if (client && client->supportsInlayHints())
        client->requestInlayHints(path, startLine, endLine);
}

void LspManager::requestPrepareRename(const QString &path, int line, int character)
{
    if (!m_openText.contains(path))
        return;
    LspClient *client = sessionForPath(path);
    if (client && client->supportsRename())
        client->requestPrepareRename(path, line, character);
}

void LspManager::requestRename(const QString &path, int line, int character, const QString &newName)
{
    if (!m_openText.contains(path) || newName.isEmpty())
        return;
    LspClient *client = sessionForPath(path);
    if (client && client->supportsRename())
        client->requestRename(path, line, character, newName);
}

bool LspManager::supportsRename(const QString &path)
{
    LspClient *client = sessionForPath(path);
    return client && client->supportsRename();
}

void LspManager::requestRangeFormatting(const QString &path, int startLine, int startCharacter,
                                        int endLine, int endCharacter)
{
    if (!m_openText.contains(path))
        return;
    LspClient *client = sessionForPath(path);
    if (client && client->supportsRangeFormatting())
        client->requestRangeFormatting(path, startLine, startCharacter, endLine, endCharacter);
}

bool LspManager::supportsRangeFormatting(const QString &path)
{
    LspClient *client = sessionForPath(path);
    return client && client->supportsRangeFormatting();
}

void LspManager::requestFormatting(const QString &path)
{
    if (!m_openText.contains(path))
        return;
    LspClient *client = sessionForPath(path);
    if (client && client->supportsFormatting())
        client->requestFormatting(path);
}

bool LspManager::supportsFormatting(const QString &path)
{
    LspClient *client = sessionForPath(path);
    return client && client->supportsFormatting();
}

void LspManager::requestCodeActions(const QString &path, int line, int character,
                                    const QVariantList &diagnostics)
{
    if (!m_openText.contains(path))
        return;
    LspClient *client = sessionForPath(path);
    if (client && client->supportsCodeActions())
        client->requestCodeActions(path, line, character, diagnostics);
}

void LspManager::requestApplyCodeAction(const QString &path, int line, int character, int index)
{
    if (!m_openText.contains(path))
        return;
    LspClient *client = sessionForPath(path);
    if (client && client->supportsCodeActions())
        client->requestApplyCodeAction(path, line, character, index);
}

bool LspManager::supportsCodeActions(const QString &path)
{
    LspClient *client = sessionForPath(path);
    return client && client->supportsCodeActions();
}

void LspManager::requestDiagnostics(const QString &path)
{
    // Документ должен быть открыт у сервера: иначе он считал бы диагностику по
    // своему тексту, а его у него нет.
    if (!m_openText.contains(path))
        return;
    if (LspClient *client = sessionForPath(path))
        client->requestDiagnostics(path);
}

QStringList LspManager::openDocuments() const
{
    return m_openText.keys();
}

bool LspManager::supportsSignatureHelp(const QString &path)
{
    LspClient *client = sessionForPath(path);
    return client && client->supportsSignatureHelp();
}

bool LspManager::supportsInlayHints(const QString &path)
{
    LspClient *client = sessionForPath(path);
    return client && client->supportsInlayHints();
}

void LspManager::scheduleUpdate(const QString &path)
{
    QTimer *timer = m_updateTimers.value(path);
    if (!timer) {
        timer = new QTimer(this);
        timer->setSingleShot(true);
        timer->setInterval(kUpdateDelayMs);
        connect(timer, &QTimer::timeout, this, [this, path]() { sendPendingChanges(path); });
        m_updateTimers.insert(path, timer);
    }
    timer->start();
}

void LspManager::sendPendingChanges(const QString &path)
{
    const auto session = m_sessions.constFind(m_openSession.value(path));
    LspClient *client = session == m_sessions.constEnd() ? nullptr : session->client;
    if (!client || !client->isReady()) {
        // Сервер не готов (ещё поднимается или упал): правки не теряем,
        // а вливаем в текст, который менеджер отдаст didOpen-ом. Без
        // этого сервер разошёлся бы с редактором до правки следующего
        // символа. Так же поступает restartLanguage (foldPendingChanges).
        foldPendingChanges(path);
        return;
    }
    const QVector<LspClient::TextChange> changes = m_pendingChanges.take(path);
    if (m_fullUpdates.contains(path)) {
        // Замена пришла целиком: правки после неё применяем к её тексту
        // и отдаём серверу итог — порядок тот же, что в редакторе.
        const QString text = applyChanges(m_fullUpdates.take(path), changes);
        m_openText.insert(path, text);
        client->changeDocument(path, text);
    } else {
        if (changes.isEmpty())
            return;
        client->changeDocument(path, changes);
        m_openText.insert(path, applyChanges(m_openText.value(path), changes));
    }
    // Токены приходят отдельным запросом: сервер пересчитывает их сам
    // после didChange, а клиент забирает результат — дельтой, если
    // сервер её умеет (тогда пересчитаны только изменившиеся строки).
    client->requestSemanticTokens(path);
    // Диагностика — тем же порядком: правка ушла, теперь можно спросить,
    // что с ней не так, не надеясь на push.
    client->requestDiagnostics(path);
}

void LspManager::flushPendingChanges(const QString &path)
{
    // Пауза больше не нужна: тот, кто спросил, считает координаты по тексту
    // документа — форматирование перед записью (см. ApplicationController).
    if (QTimer *timer = m_updateTimers.value(path))
        timer->stop();
    sendPendingChanges(path);
}

void LspManager::flushPendingDocuments(LspClient *client, const QString &key)
{
    if (!client)
        return;
    // Документы, открытые до готовности сервера: didOpen ушёл бы в пустоту,
    // поэтому их открывает именно этот проход.
    for (auto it = m_openSession.constBegin(); it != m_openSession.constEnd(); ++it) {
        // Документ открывает та сессия, к которой он приписан: файлы вне
        // проекта — второй сервер того же языка, и его didOpen — только его.
        if (it.value() != key)
            continue;
        // Правки, ещё не ушедшие серверу (пауза набора не успела выждать, а
        // сервер уже готов), вливаем в текст ДО didOpen: иначе сервер получил бы
        // текст на момент открытия, а следующий didChange считался бы по
        // другому — и координаты в его ответах разошлись бы с редактором.
        foldPendingChanges(it.key());
        client->openDocument(it.key(), m_openText.value(it.key()));
        // Документ ушёл серверу целиком — накопленные правки в нём уже есть.
        m_pendingChanges.remove(it.key());
        m_fullUpdates.remove(it.key());
        client->requestSemanticTokens(it.key());
        client->requestDiagnostics(it.key());
    }
}

void LspManager::stopAll()
{
    for (QTimer *timer : std::as_const(m_updateTimers))
        timer->deleteLater();
    m_updateTimers.clear();
    for (const Session &session : std::as_const(m_sessions)) {
        if (!session.client)
            continue;
        session.client->stop();
        session.client->deleteLater();
    }
    m_sessions.clear();
    m_failed.clear();
    m_openText.clear();
    m_openSession.clear();
    m_foreignRoot.clear();
    m_pendingChanges.clear();
    m_fullUpdates.clear();
}
