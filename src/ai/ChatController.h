#pragma once

// ChatController — переписка с AI-ассистентом из правого островка.
// Транспорт — HTTP к OpenAI-совместимому /chat/completions: по умолчанию DeepSeek
// (https://api.deepseek.com/chat/completions), но так же работает с OpenAI
// и с локальным сервером (Ollama, llama.cpp).
// Настройки — в отдельном ini рядом с конфигом приложения (см. AiSettings),
// окружение — запасной путь: DEEPSEEK_API_KEY, CHUI_AI_BASE_URL, CHUI_AI_MODEL,
// CHUI_AI_MAX_TOKENS, CHUI_AI_TEMPERATURE.
// У размышляющей модели ответ приходит в двух частях: reasoning_content
// (цепочка размышлений, показываем серый блок) и content (сам ответ).
// Отдельного параметра «силы размышлений» в API DeepSeek нет: режим включается
// выбором модели, а глубина ограничивается max_tokens (пресеты в настройках).
// Без ключа и без своей базы панель не молчит: на вопрос приходит подсказка,
// как её подключить.
#include "ai/AiSettings.h"

#include <QAbstractListModel>
#include <QJsonArray>
#include <QJsonObject>
#include <QQmlEngine>
#include <QString>
#include <QVector>

class QNetworkAccessManager;
class QNetworkReply;

class ChatController : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(bool configured READ isConfigured NOTIFY settingsChanged)
    Q_PROPERTY(QString apiKey READ apiKey NOTIFY settingsChanged)
    Q_PROPERTY(QString baseUrl READ baseUrl NOTIFY settingsChanged)
    Q_PROPERTY(QString modelName READ modelName WRITE setModelName NOTIFY modelChanged)
    Q_PROPERTY(bool reasoning READ reasoning WRITE setReasoning NOTIFY settingsChanged)
    Q_PROPERTY(int maxTokens READ maxTokens NOTIFY settingsChanged)
    Q_PROPERTY(double temperature READ temperature NOTIFY settingsChanged)
    Q_PROPERTY(QString settingsNote READ settingsNote NOTIFY settingsNoteChanged)
    // Пилюли композера: режим, доступ, глубина размышлений. Значения строковые
    // (ask|agent|plan / ask|full / auto|low|medium|high) — QML просто подсвечивает.
    Q_PROPERTY(QString mode READ mode WRITE setMode NOTIFY settingsChanged)
    Q_PROPERTY(QString access READ access WRITE setAccess NOTIFY settingsChanged)
    Q_PROPERTY(QString effort READ effort WRITE setEffort NOTIFY settingsChanged)
    // Корень открытого проекта: инструменты агента работают только внутри него.
    // Пустая строка — проекта нет, режим «Агент» отвечает обычным текстом.
    Q_PROPERTY(QString projectRoot READ projectRoot WRITE setProjectRoot NOTIFY projectRootChanged)
    // Id моделей, которые реально ответил {base}/models — заполняется проверкой связи.
    Q_PROPERTY(QStringList availableModels READ availableModels NOTIFY availableModelsChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusTextChanged)

public:
    enum Roles {
        KindRole = Qt::UserRole + 1, // user | assistant | notice
        TextRole,
        ThinkingRole, // reasoning_content у размышляющей модели (может быть пустым)
        PendingRole, // true, пока ответ на это сообщение ещё не пришёл
    };

    explicit ChatController(QObject *parent = nullptr);
    ~ChatController() override;

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    bool busy() const { return m_busy; }
    bool isConfigured() const;
    QString apiKey() const { return m_settings.apiKey; }
    QString baseUrl() const { return m_settings.baseUrl; }
    QString modelName() const { return m_settings.model; }
    bool reasoning() const { return m_settings.reasoning(); }
    int maxTokens() const { return m_settings.maxTokens; }
    double temperature() const { return m_settings.temperature; }
    QString settingsNote() const { return m_settingsNote; }
    QStringList availableModels() const { return m_availableModels; }
    void setModelName(const QString &model);
    void setReasoning(bool on);
    QString mode() const { return m_settings.mode; }
    QString access() const { return m_settings.access; }
    QString effort() const { return m_settings.effort; }
    QString projectRoot() const { return m_projectRoot; }
    void setProjectRoot(const QString &root);
    void setMode(const QString &mode);
    void setAccess(const QString &access);
    void setEffort(const QString &effort);
    Q_INVOKABLE void setSettingsNote(const QString &note);
    QString statusText() const { return m_statusText; }

    // Одна точка сохранения: диалог настроек собирает поля и отдаёт разом,
    // чтобы ключ не писался на диск на каждый символ.
    Q_INVOKABLE void applySettings(const QString &apiKey,
                                   const QString &baseUrl,
                                   const QString &model,
                                   int maxTokens,
                                   double temperature);
    // GET {base}/models — дешёвый способ узнать, что ключ и URL живые.
    Q_INVOKABLE void testConnection();

    // contextName/contextText — активный файл: уходит перед вопросом отдельным
    // блоком, чтобы модель видела код. Пустые строки — вопрос без контекста.
    Q_INVOKABLE void send(const QString &text,
                          const QString &contextName = QString(),
                          const QString &contextText = QString());
    Q_INVOKABLE void clear();
    Q_INVOKABLE void cancel();

signals:
    void busyChanged();
    void modelChanged();
    void settingsChanged();
    void settingsNoteChanged();
    void availableModelsChanged();
    void statusTextChanged();
    void projectRootChanged();

private:
    struct Message
    {
        QString kind;
        QString text;
        QString thinking;
        bool pending = false;
    };

    int appendMessage(const QString &kind, const QString &text, bool pending = false);
    void setBusy(bool busy);
    void setStatus(const QString &status);
    QString defaultStatus() const;
    QByteArray buildBody() const;
    // Шаговый цикл агента: один запрос — либо tool_calls, либо финальный ответ.
    void postStep();
    void handleStep(QNetworkReply *reply);
    void handleReply(const QByteArray &payload, QNetworkReply *reply, int row);
    bool toolsEnabled() const;
    QJsonArray toolsSchema() const;
    QString runTool(const QString &name, const QJsonObject &arguments) const;
    QString resolveInProject(const QString &path, bool *ok) const;
    void handleProbe(QNetworkReply *reply);

    QString m_projectRoot;
    // Контекст активного файла на весь ход: шаги агента идут без аргументов из QML.
    QString m_contextName;
    QString m_contextText;
    // Рабочий диалог текущего хода: assistant(tool_calls) и tool-сообщения.
    // В m_messages такие роли не кладём — модель их не показывает.
    QJsonArray m_stepMessages;
    int m_step = 0;
    int m_answerRow = -1;

    QNetworkAccessManager *m_network = nullptr;
    QNetworkReply *m_reply = nullptr;
    QNetworkReply *m_probe = nullptr;
    QVector<Message> m_messages;
    AiSettings m_settings;
    QString m_statusText;
    QString m_settingsNote;
    QStringList m_availableModels;
    bool m_busy = false;
};
