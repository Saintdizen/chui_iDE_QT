#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QString>

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

// Ghost-text — предсказание продолжения строки той же моделью, что у чата.
//
// Почему отдельный клиент, а не шаг ChatController: ход агента упирается в
// модель (TASKS.md, P2), и подсказка, которая ждёт конца хода, только мешает.
// Здесь свой QNetworkAccessManager, свой таймер паузы и своя отмена: набор
// буквы обрывает запрос и заводит новый после паузы. Ни шаг агента, ни его
// лента об этом не знают — это отдельный поток сети.
//
// Запрос — обычный /chat/completions со stream: true; дельта приходит по
// readyRead и показывается сразу, поэтому подсказка растёт по мере ответа.
// Тело и чистка ответа — чистые функции: проверяются тестами без сети
// (FakeNetwork подменяет транспорт, как у ChatController).
class GhostTextClient : public QObject
{
    Q_OBJECT
    // Текущая подсказка. Пустая строка — показывать нечего.
    Q_PROPERTY(QString suggestion READ suggestion NOTIFY changed)
    // Место в документе, для которого эта подсказка пришла. Редактор сверяет
    // его с кареткой: ответ на прежнее место после движения показывать нельзя.
    Q_PROPERTY(int anchor READ anchor NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)

public:
    explicit GhostTextClient(QObject *parent = nullptr);
    ~GhostTextClient() override;

    // Подмена транспорта (тесты): nullptr — вернуть свой. Владение остаётся у
    // вызывающего, поэтому объект обязан жить дольше клиента.
    void setTransport(QNetworkAccessManager *manager);

    // Пауза набора: запрос уходит, только когда человек перестал печатать.
    // 250 мс — как у подсказок VS Code: на глаз «сразу», а набранное слово не
    // дробит запрос на буквы.
    static constexpr int kIdleMs = 250;
    // Окно файла вокруг каретки: большой файл целиком — это и задержка, и
    // лишние токены. Префикс режется по началу, суффикс — по концу.
    static constexpr int kPrefixChars = 3000;
    static constexpr int kSuffixChars = 800;
    // Потолок подсказки: столько символов показываем и вставляем; длиннее —
    // уже не подсказка, а чужой ответ, вставленный в файл.
    static constexpr int kMaxChars = 240;
    // Строк в подсказке не больше трёх: продолжение — это следующая мысль, а
    // не абзац.
    static constexpr int kMaxLines = 3;
    // Потолок ответа в токенах: режет и задержку, и счёт; в kMaxChars всё
    // умещается с запасом.
    static constexpr int kMaxTokens = 64;
    // Метка места каретки в запросе: по ней модель видит, откуда продолжать.
    static constexpr auto kCursorMark = "<CURSOR>";

    QString suggestion() const { return m_suggestion; }
    int anchor() const { return m_anchor; }
    bool busy() const { return m_reply != nullptr; }

    // Провайдер — тот же, что у чата (ai.ini): адрес базы, ключ, модель и
    // заголовок авторизации (пустое имя — Authorization). Заголовок нужен
    // здесь тоже: у шлюза с своим заголовком подсказка иначе получала бы 401.
    void setProvider(const QString &baseUrl, const QString &apiKey, const QString &model,
                     const QString &authHeader = QString(),
                     const QString &authPrefix = QStringLiteral("Bearer "));

    // Просьба подсказать продолжение по тексту файла и месту каретки.
    // Запрос уходит не сразу, а через kIdleMs; прошлый (если был) обрывается.
    Q_INVOKABLE void request(const QString &path, const QString &language, const QString &text,
                             int position);
    // Оборвать запрос и снять подсказку (набор, уход каретки, Esc).
    Q_INVOKABLE void cancel();

    // Тело запроса /chat/completions. prefix/suffix — уже урезанные окна
    // вокруг каретки: в user-тексте между ними стоит kCursorMark.
    static QJsonObject buildBody(const QString &model, const QString &language,
                                 const QString &prefix, const QString &suffix);
    // Приведение ответа модели к тому, что можно показать после каретки: без
    // markdown-заборов, без повтора текста, который уже стоит справа, не
    // длиннее kMaxChars и kMaxLines. Чистая функция — проверяется тестом без
    // сети и без документа.
    static QString cleanContinuation(const QString &raw, const QString &suffix);

signals:
    void changed();

private:
    void start();
    void abortReply();
    void readStream(QNetworkReply *reply);
    void consumeLine(const QByteArray &line);
    void finishStream(QNetworkReply *reply);
    void setSuggestion(int anchor, const QString &suggestion);

    QNetworkAccessManager *m_ownedNetwork = nullptr;
    QNetworkAccessManager *m_network = nullptr;
    QTimer *m_idle = nullptr;
    QNetworkReply *m_reply = nullptr;

    QString m_baseUrl;
    QString m_apiKey;
    QString m_model;
    QString m_authHeader;
    QString m_authPrefix = QStringLiteral("Bearer ");

    // Снимок просьбы: пока идёт пауза и запрос, текст файла мог смениться —
    // ответ всё равно сверяется с местом, а не с текущим текстом.
    QString m_language;
    QString m_prefix;
    QString m_suffix;
    int m_requestAnchor = -1;

    QByteArray m_streamBuf;
    QString m_raw;
    bool m_sawData = false;
    bool m_sse = false;

    int m_anchor = -1;
    QString m_suggestion;
};
