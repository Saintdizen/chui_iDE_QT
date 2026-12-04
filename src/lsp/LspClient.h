#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

// LspClient — транспорт и протокол Language Server Protocol поверх stdio
// сервера: рамки Content-Length, JSON-RPC, рукопожатие initialize/initialized,
// уведомления о документах и разбор того, что сервер присылает сам
// (publishDiagnostics, semanticTokens, showMessage).
//
// Клиент намеренно ничего не знает про вкладки, расширения и корень проекта:
// он умеет «открой такой-то документ таким-то текстом» и отдаёт наружу
// диагностику/токены по пути файла. Кто и когда это зовёт — дело LspManager.
//
// Синхронизация — полным текстом (сервер объявляет TextDocumentSyncKind.Full):
// инкрементальные правки потребовали бы диффа на каждый символ, а в редакторе
// всё равно есть только итоговый текст.
class LspClient : public QObject
{
    Q_OBJECT

public:
    struct ServerConfig
    {
        QString program;
        QStringList arguments;
        // languageId для didOpen: cpp, qml, python, javascript…
        QString languageId;
    };

    explicit LspClient(QObject *parent = nullptr);
    ~LspClient() override;

    // Запуск сервера. false — процесс не поднялся (см. statusText), и повторять
    // запуск на каждый документ смысла нет: этим занимается LspManager.
    bool start(const ServerConfig &config, const QString &rootPath);
    void stop();

    bool running() const;
    // initialized отправлен: только после этого можно открывать документы.
    // Имя не ready(): так называется сигнал, одноимённые метод и сигнал moc
    // не разводит.
    bool isReady() const { return m_ready; }
    QString statusText() const { return m_status; }
    // Имя типа токена по индексу легенды сервера — по нему LspManager выбирает
    // цвет. Пусто, если сервер семантических токенов не умеет.
    QStringList tokenTypes() const { return m_tokenTypes; }
    bool supportsSemanticTokens() const { return !m_tokenTypes.isEmpty(); }

    // Документы. Путь — локальный файл; версия считается внутри клиента.
    void openDocument(const QString &path, const QString &text);
    void changeDocument(const QString &path, const QString &text);
    void closeDocument(const QString &path);
    void saveDocument(const QString &path);

    // Запрос полного набора семантических токенов. Ответ приходит асинхронно
    // сигналом semanticTokens().
    void requestSemanticTokens(const QString &path);

    // Наведение и переход к определению. Позиция — LSP: строка и колонка
    // с нуля, в UTF-16. Ответ приходит сигналом; если документ успел
    // измениться (версия не та), ответ молча отбрасывается: координаты уже
    // съехали, и подсказка оказалась бы про другое место.
    void requestHover(const QString &path, int line, int character);
    void requestDefinition(const QString &path, int line, int character);

    // Автодополнение. Параметры те же (документ и позиция каретки), ответ —
    // сигналом completionResult(); устаревший ответ отбрасывается так же, как
    // у наведения: пока сервер думал, текст мог измениться.
    void requestCompletion(const QString &path, int line, int character);

    // Для тестов и лога.
    int receivedCount() const { return m_received; }
    int sentCount() const { return m_sent; }

signals:
    void ready();
    // Сервер не поднялся или сломался: дальше звать его бессмысленно.
    void failed(const QString &reason);
    // Диагностика по файлу: {line, character, endLine, endCharacter, severity,
    // message, source, code} — строки и колонки с нуля, как в LSP.
    void diagnostics(const QString &path, const QVariantList &items);
    // Семантические токены: {line, character, length, type, modifiers} —
    // type уже имя из легенды, а не индекс.
    void semanticTokens(const QString &path, const QVariantList &tokens);
    // Наведение: text — содержимое contents, уже склеенное в обычный текст.
    // Пустая строка — сервер ничего не сказал (или ответ устарел).
    void hoverResult(const QString &path, int line, int character, const QString &text);
    // Определение: {path, line, character} — целей может быть несколько
    // (перегрузки, объявления в разных файлах).
    void definitionResult(const QString &path, int line, int character,
                          const QVariantList &locations);
    // Автодополнение: {label, detail, kind, kindName, sortText, filterText,
    // newText, edit:{line, character, endLine, endCharacter, newText},
    // additionalEdits:[то же]} — уже в порядке выдачи (sortText, затем label).
    // Пустой edit — сервер диапазон не задал, заменять набранный префикс
    // должен интерфейс. Пустой список — вариантов нет.
    void completionResult(const QString &path, int line, int character,
                          const QVariantList &items);
    void message(const QString &text);

private:
    void onReadyRead();
    void onProcessError(QProcess::ProcessError error);
    void onFinished(int exitCode, QProcess::ExitStatus status);

    void sendMessage(const QJsonObject &message);
    void sendNotification(const QString &method, const QJsonObject &params = QJsonObject());
    void sendRequest(const QString &method, const QJsonObject &params, int id);

    void handleMessage(const QJsonObject &message);
    void handleResponse(const QJsonObject &response);
    void handleNotification(const QJsonObject &notification);
    void handleServerRequest(const QJsonObject &request);
    void handleInitializeResult(const QJsonObject &result);
    void handleSemanticTokensResponse(int id, const QJsonObject &result);
    void handleHoverResponse(int id, const QJsonValue &result);
    void handleDefinitionResponse(int id, const QJsonValue &result);
    void handleCompletionResponse(int id, const QJsonValue &result);
    void handleDiagnostics(const QJsonObject &params);
    // Общий путь запросов с позицией: textDocument/{hover,definition,completion}.
    void requestAtPosition(const QString &method, const QString &path, int line, int character);
    // Версия документа та же, что была при запросе: иначе ответ устарел.
    bool responseIsFresh(int id, const QString &path) const;
    // Забыть всё, что в полёте: сервер остановлен или упал.
    void clearPendingRequests();

    void sendInitialize();
    void fail(const QString &reason);

    QProcess *m_process = nullptr;
    ServerConfig m_config;
    QString m_rootPath;
    QString m_rootUri;

    QByteArray m_buffer;
    // Плановое завершение: QProcess и в этот момент шлёт finished, и без флага
    // штатный выход выглядел бы в логе как падение сервера.
    bool m_stopping = false;
    int m_nextId = 1;
    int m_received = 0;
    int m_sent = 0;
    bool m_ready = false;
    QString m_status;

    // Легенда сервера: по индексу в данных токенов берутся имена.
    QStringList m_tokenTypes;
    QStringList m_tokenModifiers;

    // Версии открытых документов (didOpen=1, дальше +1 на didChange).
    QHash<QString, int> m_versions;
    // Запросы в полёте: id → метод. По методу решается, что делать с ответом.
    QHash<int, QString> m_requests;
    // Запросы в полёте: id → путь файла и версия документа на момент запроса.
    // Путь нужен всем ответам (токены, наведение, определение), версия — для
    // отбрасывания устаревших.
    QHash<int, QString> m_requestPaths;
    QHash<int, int> m_requestVersions;
    // Позиция запроса (line, character): ответ несёт её обратно, чтобы QML
    // сопоставил подсказку с тем местом, где сейчас мышь, а не с тем, где она
    // была на момент отправки.
    QHash<int, QVariantMap> m_requestContexts;
};
