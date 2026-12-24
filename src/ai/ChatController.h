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
// выбором модели, поэтому уровень в композере сам переключает её на
// reasoning-вариант и задаёт бюджет ответа (см. setEffort и effortTokens).
// Без ключа и без своей базы панель не молчит: на вопрос приходит подсказка,
// как её подключить.
// Определения разложены по темам — ChatController.cpp (настройки и композер),
// ChatControllerFeed.cpp (лента), ChatControllerTurn.cpp (ход и стрим),
// ChatControllerContext.cpp (сборка запроса и бюджет), ChatControllerLsp.cpp,
// ChatControllerTools.cpp, ChatControllerWeb.cpp, ChatControllerThreads.cpp,
// ChatControllerPrompt.cpp, ChatControllerDebug.cpp (только CHUI_DEBUG_HOOKS).
// Общие помощники этих частей — ChatControllerPrivate.h, наружу он не выходит.
#include "ai/AiBalance.h"
#include "ai/AiSettings.h"
#include "ai/ApprovalRules.h"
#include "ai/ChatMessage.h"
#include "ai/ChatUsage.h"

#include <QAbstractListModel>
#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QQmlEngine>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

class BrowserSession;
class DiagnosticsModel;
class LspManager;
class QNetworkAccessManager;
class QNetworkReply;
class QProcess;
class QThreadPool;
class QTimer;

class ChatController : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    // Текст вопроса, который ждёт конца текущего хода (пусто — очереди нет).
    // Вопрос, набранный в занятом ходе, раньше пропадал молча; теперь он лежит
    // одним отложенным запросом и уходит сам, когда busy гаснет. Строка нужна
    // композеру: иначе единственным признаком был значок «стоп».
    Q_PROPERTY(QString queuedText READ queuedText NOTIFY queuedChanged)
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
    // Цифры бюджета уровней для подсказки пилюли («1024 / 4096 / 8192 ток.») —
    // считаются в C++ по той же таблице AiSettings::effortTokens, что и запрос,
    // и с учётом окна модели: зашитые в QML цифры при правке таблицы соврут.
    Q_PROPERTY(QString effortBudgetText READ effortBudgetText NOTIFY settingsChanged)
    // Признаки выбранной модели словами (TASKS.md, P6): что объявил профиль и что
    // сказал сервер про картинки, инструменты, окно и потолок вывода. В подсказке
    // пилюли модели и в настройках: по ним видно, что модель может, а что нет.
    Q_PROPERTY(QString modelTraits READ modelTraits NOTIFY modelChanged)
    // Плотность ленты чата: compact | balanced | detailed. Живёт в модели,
    // а не в QML: от неё зависит и вид строк ленты, и то, как раскрываются карточки.
    Q_PROPERTY(QString density READ density WRITE setDensity NOTIFY settingsChanged)
    // Группировка карточек вызовов в шаге (TASKS.md, P6): off — каждая
    // карточка отдельно, withThinking — сворачивать вызовы только в шагах
    // с размышлениями, always — сворачивать всегда. Сами группы считает
    // лента (ChatFeedModel): контроллер только хранит выбор и флаг раскрытия.
    Q_PROPERTY(QString stepGrouping READ stepGrouping WRITE setStepGrouping NOTIFY settingsChanged)
    // Пресет хода (TASKS.md): именованный набор mode|access|model|effort|density.
    // В композере вместо четырёх пилюль — одна; пустое имя — набор собран руками.
    Q_PROPERTY(QString preset READ preset WRITE setPreset NOTIFY settingsChanged)
    // Готовые варианты для этой пилюли: [{ key, title, hint }] — имя набора,
    // состав строкой и пустой ключ «свой набор» (текущие значения).
    Q_PROPERTY(QVariantList presetOptions READ presetOptions NOTIFY settingsChanged)
    // Профиль провайдера (TASKS.md, P2.6): ключ, база и модель вместе. Это не
    // пресет хода: тот про режим и глубину, этот — про то, к какому серверу
    // идти. Пустое имя — ключ и база собраны руками.
    Q_PROPERTY(QString profile READ profile WRITE setProfile NOTIFY settingsChanged)
    // Готовые варианты для переключателя: [{ key, title, hint }] — имя профиля,
    // «хост · модель» в подсказке и пустой ключ «свои настройки». Ключа
    // в подсказке нет никогда: её видно на скриншоте.
    Q_PROPERTY(QVariantList profileOptions READ profileOptions NOTIFY settingsChanged)
    // Правила подтверждений (TASKS.md, P6): по ним вызов в режиме «По одному
    // вызову» проходит без вопроса. Строки — [{ scope, scopeTitle, tool, kind,
    // value, label }]: «в этой сессии» живут в памяти, «всегда» — в ai.ini.
    Q_PROPERTY(QVariantList approvalRules READ approvalRules NOTIFY approvalsChanged)
    // Инструменты, которым правило осмысленно, и виды совпадения [{ key, title }]
    // — для формы добавления в окне «Правила подтверждений».
    Q_PROPERTY(QStringList approvalToolNames READ approvalToolNames CONSTANT)
    Q_PROPERTY(QVariantList approvalKinds READ approvalKinds CONSTANT)
    // Выключенные человеком инструменты (TASKS.md, волна 3): список для
    // галочек в настройках AI — [{ key, title, enabled }] на каждый инструмент.
    // От доступа не зависит: доступ режет схему отдельно, а тут привычка человека.
    Q_PROPERTY(QVariantList toolOptions READ toolOptions NOTIFY settingsChanged)

    // Понимает ли выбранная модель картинки (vision). По имени id не угадать:
    // OpenAI-совместимый сервер без vision отвечает 400 на часть image_url,
    // а локальная llava — понимает. Флаг подставляется из ответа /models,
    // если сервер сообщает возможности модели (ModelCaps), а ручной выбор
    // человека главнее — см. visionAuto.
    Q_PROPERTY(bool vision READ vision WRITE setVision NOTIFY settingsChanged)
    // true — флаг vision выставлен по ответу /models, а не руками: ручной
    // тумблер его перекрывает и запоминается (AiSettings::visionManual).
    Q_PROPERTY(bool visionAuto READ visionAuto NOTIFY settingsChanged)
    // Тихий системный сигнал о конце хода и о вопросе ask_user (выключатель —
    // в настройках AI). По умолчанию включён: статусбар видно только в окне,
    // и длинный ход иначе ждут глазами.
    Q_PROPERTY(bool notify READ notify WRITE setNotify NOTIFY settingsChanged)
    // Свой заголовок авторизации: имя пустое — Authorization, префикс
    // пустой — ключ без префикса. Шлюзы и прокси просят своё вместо
    // «Authorization: Bearer»; живёт вместе с ключом в профиле.
    Q_PROPERTY(QString authHeader READ authHeader WRITE setAuthHeader NOTIFY settingsChanged)
    Q_PROPERTY(QString authPrefix READ authPrefix WRITE setAuthPrefix NOTIFY settingsChanged)
    // Корень открытого проекта: инструменты агента работают только внутри него.
    // Пустая строка — проекта нет, режим «Агент» отвечает обычным текстом.
    Q_PROPERTY(QString projectRoot READ projectRoot WRITE setProjectRoot NOTIFY projectRootChanged)
    // Открытый разговор: id файла, заголовок (первый вопрос) и итог токенов по
    // всем его ходам. Заголовок и id меняются вместе со списком разговоров,
    // итог — вместе с ценой хода (turnUsageChanged).
    Q_PROPERTY(QString threadId READ threadId NOTIFY threadsChanged)
    Q_PROPERTY(QString threadTitle READ threadTitle NOTIFY threadsChanged)
    // Проект открытого разговора (корень, с которым работал агент): по нему
    // список разговоров делится на «свои» и чужие, а в шапке видно, откуда
    // разговор. Пусто — разговор записан без проекта.
    Q_PROPERTY(QString threadProject READ threadProject NOTIFY threadsChanged)
    Q_PROPERTY(QString threadUsageText READ threadUsageText NOTIFY turnUsageChanged)
    // Id моделей, которые реально ответил {base}/models — заполняется проверкой связи.
    Q_PROPERTY(QStringList availableModels READ availableModels NOTIFY availableModelsChanged)
    // Есть ли у провайдера модель с размышлениями и какая именно. Признак берётся
    // из ответа /models, имя — запасной путь (см. isReasoningModel): пилюля
    // композера не гадает, без такой модели ей нечего включать, и она гаснет.
    Q_PROPERTY(bool reasoningAvailable READ reasoningAvailable NOTIFY availableModelsChanged)
    Q_PROPERTY(QString reasoningModel READ reasoningModel NOTIFY availableModelsChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusTextChanged)
    // Стадия агентского хода для статусбара (qml/panels/StatusBar.qml): idle |
    // thinking | tool | answer. statusText — свободный текст («edit_file ·
    // 1200 ток.») без номера шага: номер остался в ленте. Стадия нужна
    // структурой: по ней видно, чем ход занят сейчас, и не встал ли он на
    // паузе ask_user. Живёт в модели, а не в QML: стадию ставят те же
    // места, что и busy, иначе они бы разъезжались.
    Q_PROPERTY(QString turnPhase READ turnPhase NOTIFY turnPhaseChanged)
    // true, пока агент ждёт ответа на ask_user: ход приостановлен, busy = false,
    // а композер подсказывает, что ответ можно дать в карточке вопроса.
    Q_PROPERTY(bool promptPending READ promptPending NOTIFY promptPendingChanged)
    // Незавершённый ход из файла треда: рабочий диалог шага сохранён, а
    // процесса, который его вёл, уже нет. Композер показывает кнопку
    // «продолжить ход» — ход идёт с того же шага, а не с вопроса.
    Q_PROPERTY(bool resumeAvailable READ resumeAvailable NOTIFY resumeChanged)
    Q_PROPERTY(QString resumeHint READ resumeHint NOTIFY resumeChanged)
    // Токены текущего хода: после первого ответа — usage сервера, до него —
    // оценка вложений (картинки). Живёт по ходу и сбрасывается новым вопросом.
    Q_PROPERTY(int turnTokens READ turnTokens NOTIFY turnUsageChanged)
    // Готовая строка для UI: «ход: 1234 ток. (900 → 334 · из кэша 800) ·
    // вложения ≈ 170». Считается в ChatUsage, а не в QML: формат должен
    // совпадать с строкой шага и с логом.
    Q_PROPERTY(QString turnUsageText READ turnUsageText NOTIFY turnUsageChanged)
    // Сколько токенов уйдёт следующим запросом и сколько влезает в окно модели
    // (см. ai/ContextBudget.h). Считается по тому же массиву сообщений, что и
    // сам запрос: отдельного «счётчика контекста», который мог бы разъехаться
    // с телом запроса, здесь нет намеренно.
    Q_PROPERTY(int contextTokens READ contextTokens NOTIFY contextChanged)
    Q_PROPERTY(int contextWindow READ contextWindow NOTIFY contextChanged)
    Q_PROPERTY(int contextPercent READ contextPercent NOTIFY contextChanged)
    // Готовая строка для окна «Информация о сессии»: «≈ 21 300 / 128 000 ток. ·
    // 17%». Формат — в модели, а не в QML: та же цифра уходит в лог.
    Q_PROPERTY(QString contextText READ contextText NOTIFY contextChanged)
    // Есть ли что сжимать прямо сейчас (кнопка «Сжать контекст»).
    Q_PROPERTY(bool canCompact READ canCompact NOTIFY contextChanged)
    // Остаток на счёте провайдера (GET {base}/user/balance — так умеет DeepSeek).
    // Пустая строка — сервер такого запроса не знает или его ещё не спрашивали.
    // Цену за миллион токенов не считаем: провайдер уже посчитал её сам, а
    // выдуманные ставки разошлись бы с его счётом.
    Q_PROPERTY(QString balanceText READ balanceText NOTIFY balanceChanged)
    // Пояснение к остатку: «спрашиваю…», ошибка связи или «сервер не отдаёт
    // остаток». Пустая строка — всё в порядке.
    Q_PROPERTY(QString balanceNote READ balanceNote NOTIFY balanceChanged)
    Q_PROPERTY(bool balanceBusy READ balanceBusy NOTIFY balanceChanged)

public:
    enum Roles {
        // user | assistant | notice | tool | prompt | error | usage | thinking.
        // usage — служебная строка ленты (демо-набор в отладочной сборке),
        // thinking — размышления шага (ступень лестницы над карточками вызовов).
        KindRole = Qt::UserRole + 1,
        TextRole,
        ThinkingRole, // reasoning_content у размышляющей модели (может быть пустым)
        PendingRole, // true, пока ответ на это сообщение ещё не пришёл
        BlocksRole, // text, разобранный Markdown на блоки (см. ai/Markdown.h)
        // Карточка инструмента: шапка живёт в модели, а не в строке ленты —
        // иначе «развёрнуто» уехало бы на чужую карточку при пересборке.
        ToolNameRole,     // list_dir, read_file, …
        ToolMsRole,       // сколько выполнялся вызов
        ToolOkRole,       // false — инструмент вернул ошибку
        ToolExpandedRole, // карточка раскрыта
        ToolSummaryRole, // первая строка вывода: короткая сводка в шапке
        // Путь относительно корня, если вызов сохранил снимок прежнего текста
        // (см. ai/FileHistory.h): в шапке карточки появляется «вернуть как
        // было». Пустая строка — откатывать нечего.
        ToolUndoRole,
        // Дифф правки, открытый прямо в ленте: пустая строка — блок спрятан.
        // Считается по требованию (toggleToolDiff), а не на каждую вставку
        // строки: дифф читает файл с диска, а роль спрашивают на каждой
        // пересборке вёрстки.
        ToolDiffRole,
        ThinkingExpandedRole, // размышления раскрыты целиком
        ThinkingMsRole, // сколько заняли размышления (0 — неизвестно)
        // Карточка вопроса ask_user: варианты и ответ тоже в модели, чтобы
        // чужой выбор не уехал на соседнюю строку при пересборке.
        PromptOptionsRole, // готовые варианты ответа (кнопки)
        PromptAnsweredRole, // вопрос уже закрыт (ответили, пропустили, отменили)
        PromptAnswerRole, // что выбрал/написал пользователь
        // Карточка подтверждения вызова (доступ «у каждого вызова») — та же
        // форма, что у вопроса, но шапка говорит, что решают не вопрос,
        // а разрешение на вызов (см. startApproval).
        PromptApprovalRole,
        // Готовый остаток времени на ответ («осталось 14:59»; пусто — таймаута
        // нет или вопрос закрыт). Строку собирает модель, а не QML: во-первых,
        // формат должен совпадать со statusText, во-вторых, свой таймер
        // на строке переехал бы на чужой вопрос.
        PromptCountdownRole,
        // Ответ оборван потолком ответа (finish_reason=length): у строки
        // появляется «продолжить» — досыл без повтора вопроса (см.
        // continueAnswer).
        TruncatedRole,
        // Куда ведёт вывод карточки: [{ path, line, label }] — разобранные
        // строки «путь:строка» (TASKS.md, «Чат»). Считается один раз при
        // создании карточки: лента не должна разбирать текст на каждой
        // пересборке строки.
        ToolTargetsRole,
        // Вложения вопроса в виде чипов ленты: [{ name, path, type, image,
        // previewUrl }]. Собираются из строки (Message::attachments), а не из
        // композера: после отправки видно, что именно ушло модели. Файлов не
        // читают — только путь и тип, поэтому роль не дороже прочих.
        AttachmentsRole,
        // Группа вызовов шага раскрыта (TASKS.md, P6). Флаг живёт на первом
        // вызове группы; шаг читает его оттуда и раздаёт остальным строкам
        // группы (см. ChatFeedStepModel).
        GroupExpandedRole,
    };

    // Готовый вывод инструмента и снимок отката — отдельные типы
    // (ai/ChatMessage.h): данные в них чистые, а заголовок контроллера держать
    // их описания незачем. Имена внутри класса остались прежними.
    using ToolFeed = ChatToolFeed;
    using UndoInfo = ChatUndoInfo;

    // Чистая функция без состояния модели: вызывается и в потоке агента.
    static ToolFeed prepareToolFeed(const QString &output);

    // «Вернуть как было» в карточке шага: файл возвращается к снимку, который
    // сделала эта правка. Снимки файла лежат стеком (ai/FileHistory), поэтому
    // повторное нажатие откатывает на шаг глубже — пока снимки есть.
    // Возвращает строку с итогом (она же уходит в статус).
    Q_INVOKABLE QString revertToolWrite(int row);

    // Правки последнего хода — ревизия перед тем, как верить агенту:
    // [{ row, path, summary, stamp }] по строкам ленты с живым снимком.
    // Честная граница: правки одного файла откатываются по одной, сверху
    // стека, а файл, изменённый после агента, не возвращается вовсе.
    Q_INVOKABLE QVariantList turnWrites() const;
    // Дифф «что на диске сейчас» против снимка (FileTools::changedDiff):
    // панель показывает его readonly. Пустая строка — файл не менялся снимка.
    Q_INVOKABLE QString turnWriteDiff(int row) const;
    // «Вернуть весь ход»: откат по одному файлу в обратном порядке правок.
    // Возвращает строку с итогом (она же уходит в статус).
    Q_INVOKABLE QString revertTurnWrites();

    // Точка стопа (TASKS.md, волна 3): ход остановлен после правок — строки
    // этих правок запоминаются в момент «стоп». Отличается от «вернуть весь
    // ход» тем, что не выводится из последнего вопроса: после стопа человек
    // задаёт новый вопрос, и старые правки остались бы без отката.
    Q_PROPERTY(bool stopMarkAvailable READ stopMarkAvailable NOTIFY stopMarkChanged)
    Q_PROPERTY(QString stopMarkHint READ stopMarkHint NOTIFY stopMarkChanged)
    bool stopMarkAvailable() const { return !m_stopRows.isEmpty(); }
    QString stopMarkHint() const;
    // Откатить правки, сделанные до стопа (в обратном порядке), и снять
    // отметку. Возвращает строку с итогом (она же уходит в статус).
    Q_INVOKABLE QString revertToStopMark();
    // Оставить как есть: правки до стопа остаются, отметка уходит.
    Q_INVOKABLE void dismissStopMark();

    // Общая часть «вернуть как было» для карточки и для «вернуть весь ход»:
    // ok — файл действительно вернулся (у откатившейся карточки снимок при
    // этом может остаться: под ним есть ещё шаг назад).
    QString revertToolWriteImpl(int row, bool *ok);

    // Дифф правки у самой карточки шага (TASKS.md, «Чат»: «дифф хода в ленте»).
    // Возвращает текст, который ленте надо показать под карточкой; пусто —
    // блок закрыт. Первый вызов считает дифф тем же turnWriteDiff, второй
    // закрывает блок: состояние живёт в модели, а не в строке ленты.
    Q_INVOKABLE QString toggleToolDiff(int row);
    // «Оставить как есть» у карточки: правка принята, откат по ней больше не
    // предлагается. Файл не трогаем — на диске уже то, что записал агент.
    Q_INVOKABLE QString acceptToolWrite(int row);

    explicit ChatController(QObject *parent = nullptr);
    ~ChatController() override;

    // Языковой сервер, который уже держит редактор: find_references спрашивает
    // его, а не поднимает второй clangd/qmlls. nullptr — серверов нет, и
    // инструмент честно советует search_text.
    void setLsp(LspManager *lsp);
    LspManager *lsp() const { return m_lsp; }

    // Диагностика, которую языковые серверы уже прислали (панель «Проблемы»):
    // инструмент `diagnostics` читает её срез, а не поднимает второй сервер.
    // nullptr — панели нет, и инструмент честно говорит об этом.
    void setDiagnostics(DiagnosticsModel *diagnostics);
    DiagnosticsModel *diagnostics() const { return m_diagnostics; }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    bool busy() const { return m_busy; }
    // Текст отложенного вопроса: пустая строка — очередь пуста.
    QString queuedText() const { return m_queuedText; }
    bool isConfigured() const;
    QString apiKey() const { return m_settings.apiKey; }
    QString baseUrl() const { return m_settings.baseUrl; }
    QString modelName() const { return m_settings.model; }
    // Думает ли выбранная модель: ответ /models главнее имени.
    bool reasoning() const { return isReasoningModel(m_settings.model); }
    int maxTokens() const { return m_settings.maxTokens; }
    double temperature() const { return m_settings.temperature; }
    QString settingsNote() const { return m_settingsNote; }
    QStringList availableModels() const { return m_availableModels; }
    // Список id для решений о размышлениях: ответ /models, а пока его не
    // спрашивали — запасной список AiSettings::knownModels.
    QStringList modelIds() const;
    bool reasoningAvailable() const;
    // Первая reasoning-модель провайдера (пусто — такой нет).
    QString reasoningModel() const;
    // «1024 / 4096 / 8192 ток.» — бюджеты уровней после клампа по окну модели
    // (см. ContextBudget::fitAnswerTokens).
    QString effortBudgetText() const;
    QString modelTraits() const;
    // Правило «модель думает» для QML: шторка настроек и значки композера
    // спрашивают его, а не держат свои регулярки (расходились на o3-mini).
    // Главный источник — ответ /models, имя — только запасной путь.
    Q_INVOKABLE bool isReasoningModel(const QString &id) const;
    bool promptPending() const { return m_promptRow >= 0; }
    int turnTokens() const;
    QString turnUsageText() const;
    int contextTokens() const;
    int contextWindow() const { return m_contextWindow; }
    int contextPercent() const;
    // Замер оценки токенов на живом счёте: отношение накопленных est≈ и prompt
    // сервера в процентах (0 — живого счёта ещё не было). Ту же цифру печатает
    // лог CALIB полем cum; по ней видно, править ли веса
    // ChatUsage::estimateTokens (TASKS.md, P2.6).
    int calibrationPercent() const;
    // Сколько раз composeMessages собирался с создания контроллера. Оценка
    // токенов и тело запроса делят один массив, поэтому прирост за шаг —
    // единица (TASKS.md, P5): по счётчику это видно без секундомера.
    int composeCount() const { return m_composeCalls; }
    QString contextText() const;
    bool canCompact() const;
    void setModelName(const QString &model);
    void setReasoning(bool on);
    QString mode() const { return m_settings.mode; }
    QString access() const { return m_settings.access; }
    QString effort() const { return m_settings.effort; }
    QString density() const { return m_settings.density; }
    QString stepGrouping() const { return m_settings.stepGrouping; }
    QString preset() const { return m_settings.preset; }
    QVariantList presetOptions() const;
    bool vision() const { return m_settings.vision; }
    bool notify() const { return m_settings.notify; }
    QString authHeader() const { return m_settings.authHeader; }
    QString authPrefix() const { return m_settings.authPrefix; }
    void setAuthHeader(const QString &name);
    void setAuthPrefix(const QString &prefix);
    bool visionAuto() const { return !m_settings.visionManual && visionKnown(); }
    QString projectRoot() const { return m_projectRoot; }
    void setProjectRoot(const QString &root);
    // Можно ли открыть url в окне превью: только вложение картинки из текущей
    // переписки. Лента — недоверенная страница (в ней текст модели), а
    // Image.source по file: открыл бы любой файл с диска.
    Q_INVOKABLE bool isAttachmentPreview(const QString &url) const;
    void setMode(const QString &mode);
    void setAccess(const QString &access);
    void setEffort(const QString &effort);
    void setDensity(const QString &density);
    void setStepGrouping(const QString &grouping);
    // Применить пресет к ходу: режим, доступ, модель, уровень и плотность сразу.
    // Пустое имя — «свой набор»: состав остаётся как есть, имя только снимается.
    void setPreset(const QString &name);
    // Сохранить текущий набор под именем (перезапись по имени): именно это
    // делает пресет привычкой, а не разовой настройкой.
    Q_INVOKABLE void savePreset(const QString &name);
    Q_INVOKABLE bool removePreset(const QString &name);
    QString profile() const { return m_settings.profile; }
    QVariantList profileOptions() const;
    // Переключить профиль: ключ, база и модель сразу, а следом — сброс того,
    // что от сервера знали (модели, окна, модальности). Пустое имя — «свои
    // настройки»: значения остаются, имя только снимается.
    void setProfile(const QString &name);
    // Сохранить текущие ключ, базу и модель под именем (перезапись по имени).
    Q_INVOKABLE void saveProfile(const QString &name);
    Q_INVOKABLE bool removeProfile(const QString &name);
    // Выключить или включить инструмент насовсем (до обратного включения):
    // имя уходит из схемы запроса, а его вызов (если модель всё же назовёт)
    // отвергается словами. Живёт в ai.ini рядом с остальными настройками AI.
    QVariantList toolOptions() const;
    Q_INVOKABLE void setToolEnabled(const QString &name, bool on);
    void setVision(bool on);
    // Выключатель уведомлений: живёт в настройках AI вместе с пилюлями.
    void setNotify(bool on);
    // Разворот карточек — состояние модели, а не строки ленты.
    Q_INVOKABLE void toggleTool(int row);
    // Свернуть/раскрыть группу вызовов шага: row — первый вызов группы
    // (GroupKeyRole у ступени лестницы).
    Q_INVOKABLE void toggleGroup(int row);
    Q_INVOKABLE void toggleThinking(int row);
    Q_INVOKABLE void setSettingsNote(const QString &note);
    QString statusText() const { return m_statusText; }
    QString turnPhase() const { return m_turnPhase; }
    // Готовая строка остатка (см. AiBalance::format) — в окне «Информация
    // о сессии» рядом с токенами хода.
    QString balanceText() const { return AiBalance::format(m_balance); }
    QString balanceNote() const { return m_balanceNote; }
    bool balanceBusy() const { return m_balanceBusy; }

    // Одна точка сохранения: диалог настроек собирает поля и отдаёт разом,
    // чтобы ключ не писался на диск на каждый символ.
    Q_INVOKABLE void applySettings(const QString &apiKey, const QString &baseUrl,
                                   const QString &model, int maxTokens, double temperature);
    // GET {base}/models — дешёвый способ узнать, что ключ и URL живые.
    Q_INVOKABLE void testConnection();
    // То же, но тихо: только возможности и окно модели, без слов о связи.
    // Зовётся один раз при старте (main.cpp) — до первого вопроса.
    Q_INVOKABLE void refreshModelCaps();
    // GET {base}/user/balance — остаток на счёте. Спрашивается по требованию
    // (окно «Информация о сессии» открыли, кнопка «Обновить»), а не фоном:
    // у Ollama и llama.cpp такого запроса нет, и каждый ход давал бы 404.
    Q_INVOKABLE void refreshBalance();
    // Сжать контекст сейчас, не дожидаясь порога (кнопка в окне «Информация
    // о сессии»): видимая история и рабочий диалог хода заменяются сводкой
    // модели. Лента при этом не меняется — из запроса уходит, а не с экрана.
    Q_INVOKABLE void compactNow();

    // Правила подтверждений: добавить и снять. scope — "session" (до закрытия
    // окна) или "always" (ai.ini). addApprovalRule возвращает пустую строку,
    // если правило добавлено (или уже было), иначе причину отказа — её видно в
    // окне. removeApprovalRule и clearSessionApprovals — то же хозяйство.
    QVariantList approvalRules() const;
    QStringList approvalToolNames() const;
    QVariantList approvalKinds() const;
    Q_INVOKABLE QString addApprovalRule(const QString &scope, const QString &tool,
                                        const QString &kind, const QString &value);
    Q_INVOKABLE bool removeApprovalRule(const QString &scope, const QString &tool,
                                        const QString &kind, const QString &value);
    Q_INVOKABLE void clearSessionApprovals();

    // contextName/contextText — активный файл: уходит перед вопросом отдельным
    // блоком, чтобы модель видела код. Пустые строки — вопрос без контекста.
    Q_INVOKABLE void send(const QString &text, const QString &contextName = QString(),
                          const QString &contextText = QString());
    // Композер собирает запрос одним словарём — QML не решает, что уйдёт
    // модели. Ключи: text, command (/explain, /fix, /tests, /review, /plan,
    // /rewrite),
    // attachments [{ name, path }], mentions [{ name, path }],
    // contextName/contextText (активный файл, текст уже прочитан документом).
    // Файлы читает C++: путь из QML — не доверенный источник, размер режется.
    Q_INVOKABLE void sendRequest(const QVariantMap &payload);
    // Ответ на ask_user: закрывает карточку вопроса и продолжает шаговый цикл
    // с того же вызова. Пустая строка — «пропустить»: модели уходит честное
    // «пользователь не ответил», иначе следующий шаг упрётся в tool_calls
    // без ответа. Строка проверяется: клик по чужой/закрытой карточке — no-op.
    Q_INVOKABLE void answerPrompt(int row, const QString &answer);
    // Сколько ждём ответа на ask_user, прежде чем пропустить вопрос (мс).
    // 0 — ждать сколько угодно. Задаётся окружением CHUI_AI_PROMPT_TIMEOUT
    // (секунды), по умолчанию 15 минут: висящий без таймаута вопрос
    // замораживает ход навсегда (busy = false, шаг не продолжается).
    int promptTimeoutMs() const { return m_promptTimeoutMs; }
    // Подмена транспорта (тесты): контроллер общается с API через этот
    // менеджер. nullptr — вернуть свой. Владение остаётся у вызывающего,
    // поэтому объект обязан жить дольше контроллера.
    void setTransport(QNetworkAccessManager *manager);
    // Отладочные входы модели: нужны смоуку и тестам, в продукте их нет вовсе
    // (CHUI_DEBUG_HOOKS) — иначе в боевой бинарник уезжали бы и готовые ленты,
    // и пути, которых пользователь не вызывает.
#if defined(CHUI_DEBUG_HOOKS)
    // Отладочный вход: вставить готовое сообщение без сети (CHUI_DEBUG_AI_TEXT).
    Q_INVOKABLE int debugAppend(const QString &kind, const QString &text);
    // Отладочный вход: ответить на висящий ask_user, не кликая карточку
    // (CHUI_DEBUG_AI_ANSWER). false — вопроса сейчас нет.
    Q_INVOKABLE bool debugAnswerPrompt(const QString &answer);
    // Отладочный вход: сработать таймаутом ask_user, не дожидаясь часов.
    // stale = true — событие от прошлого вопроса: оно обязано быть
    // проигнорировано, иначе запоздавший таймаут закрыл бы чужой вопрос.
    Q_INVOKABLE bool debugFirePromptTimeout(bool stale);
    // Отладочная лента (CHUI_DEBUG_AI_FEED=1): все виды записей без сети —
    // для пиксельных проверок вёрстки вместе с CHUI_DEBUG_SHOT. mode — то же
    // самое без окружения (all|short|prompt): его задаёт драйвер окна
    // ({"cmd":"seed","what":"feed","mode":"prompt"}); пусто — окружение.
    Q_INVOKABLE void debugSeedFeed(const QString &mode = QString());
    // Порядок ленты текстом: kind, pending, имя инструмента и начало текста.
    // Нужен, чтобы проверять машинно то, что глазами видно только по скроллу:
    // финальный ответ обязан идти ПОСЛЕ карточек инструментов своего хода.
    Q_INVOKABLE QString debugDumpFeed() const;
    // Отладочная карточка инструмента без сети (CHUI_DEBUG_UI=chat-tools):
    // нужны шапка со сводкой длинного адреса и текст под ней — то, что иначе
    // видно только на живом web_fetch. Возвращает строку ленты.
    Q_INVOKABLE int debugToolResult(const QString &name, const QString &output, int elapsedMs,
                                    bool ok);
    // Разговор из файла (драйвер окна, {"cmd":"seed","what":"thread"}):
    // пишет готовую ленту в историю и открывает её — так карточка
    // подтверждения, вложения и оборванный ход видны без живой модели.
    Q_INVOKABLE bool debugSeedThread(const QString &id, const QJsonObject &meta,
                                     const QJsonArray &feed);
    // Подмена транспорта заготовками: каждая строка — тело ответа
    // /chat/completions (JSON или SSE), по одной на шаг хода. Нужна драйверу
    // ({"cmd":"chat","fake":…}): карточка подтверждения требует настоящего
    // вызова инструмента от модели, а сети у смоука нет. Пустой список —
    // вернуть настоящую сеть.
    Q_INVOKABLE void debugScriptReplies(const QStringList &bodies);
#endif // CHUI_DEBUG_HOOKS

    Q_INVOKABLE void clear();
    Q_INVOKABLE void cancel();

    // Правка своего вопроса и «ещё раз» (TASKS.md, «Чат»). Строка вопроса —
    // точка отката хода: всё, что появилось после неё, уходит из ленты.
    Q_INVOKABLE QString questionText(int row) const;
    // «Ещё раз»: тот же вопрос без второй пары в ленте. Контекст (файл,
    // вложения) и команда берутся из самой строки, а не из композера.
    Q_INVOKABLE bool retryQuestion(int row);
    // «Продолжить» у оборванного ответа (finish_reason=length): досыл
    // последнего assistant-сообщения без повтора вопроса — он уже едет
    // в истории запроса. false — продолжать нечего или ход занят.
    Q_INVOKABLE bool continueAnswer(int row);
    // Незавершённый ход (падение, закрытое окно): в файле треда лежит рабочий
    // диалог шага — сделанные вызовы повторять незачем. Продолжение идёт с того
    // же места, а не с вопроса; вопрос, контекст и вложения — из строки.
    // false — продолжать нечего, ход занят или модель не настроена.
    Q_INVOKABLE bool resumeTurn();
    // Отказ от продолжения: состояние из файла забывается, лента остаётся.
    Q_INVOKABLE void dropResume();
    bool resumeAvailable() const { return !m_resumeSteps.isEmpty(); }
    // «ход не доведён: шагов N» — подпись у кнопки, собирается здесь, а не в QML.
    QString resumeHint() const;

    // Треды: файл на разговор (chat/<id>.json), список и переключение.
    // allProjects — показать разговоры всех проектов, а не только открытого.
    // Разговор без записанного проекта (файл старше поля) виден всегда: иначе
    // после обновления список оказался бы пустым.
    Q_INVOKABLE QVariantList threads(bool allProjects = false) const;
    // Поиск по переписке: строки ленты с совпадением, по строке на совпадение
    // — { row, kind, tool, snippet, html }. Пустой запрос — пустой список:
    // искать «всё» — это не поиск.
    Q_INVOKABLE QVariantList searchMessages(const QString &needle) const;
    // Поиск по разговорам: тот же список, что у threads(), но только те, где
    // совпал заголовок или текст строки. Совпадение в тексте даёт сниппет и
    // номер строки — разговор открывается сразу на нём.
    Q_INVOKABLE QVariantList searchThreads(const QString &needle, bool allProjects = false) const;
    QString threadId() const { return m_threadId; }
    QString threadTitle() const { return m_threadTitle; }
    QString threadProject() const { return m_threadProject; }
    // Переименование заголовка: первый вопрос — заголовок по умолчанию, но
    // разговор ищут по смыслу, а не по первой фразе. Пустое имя и неизвестный
    // id — false (заголовок не меняется). Открытый разговор пишется сразу,
    // закрытый — перечитывается из файла и записывается обратно.
    Q_INVOKABLE bool renameThread(const QString &id, const QString &title);
    // «тред: 1234 ток.» — сумма по всем вопросам разговора; цена текущего хода
    // остаётся в turnUsageText и с ней не складывается.
    QString threadUsageText() const;
    // Новый разговор: текущий уходит на диск, лента начинается с пустой.
    Q_INVOKABLE void newThread();
    Q_INVOKABLE bool openThread(const QString &id);
    Q_INVOKABLE bool removeThread(const QString &id);
    // Записать текущий разговор сейчас (выход из приложения, тесты):
    // при обычной работе запись отложена таймером.
    Q_INVOKABLE bool saveThread();

signals:
    void busyChanged();
    // Очередь отложенного вопроса изменилась: встал, ушёл или снят.
    void queuedChanged();
    void modelChanged();
    void settingsChanged();
    void settingsNoteChanged();
    void availableModelsChanged();
    void statusTextChanged();
    void turnPhaseChanged();
    void projectRootChanged();
    void promptPendingChanged();
    void turnUsageChanged();
    // Незавершённый ход найден (открыт разговор) или начат заново.
    void resumeChanged();
    // Точка стопа: появилась в момент «стоп» или снята откатом/новым ходом.
    void stopMarkChanged();
    // Изменился бюджет контекста: другая модель/окно, новое сообщение, сжатие.
    void contextChanged();
    void balanceChanged();
    // Список разговоров, заголовок текущего или его итог токенов изменились.
    void threadsChanged();
    // Правка агента легла на диск: относительный путь и id снимка FileHistory.
    // По ним редактор открывает обзор правки прямо в файле (EditReviewModel),
    // а не карточкой в ленте. Испускается и у отменённого шага: запись уже
    // состоялась, и в файле она есть.
    void fileEdited(const QString &path, const QString &snapshot);
    // Список правил подтверждений изменился: добавили, сняли или очистили
    // сессию. Окно «Правила подтверждений» перечитывает список по нему.
    void approvalsChanged();

private:
    // Строка ленты — тот же ChatMessage (ai/ChatMessage.h). Псевдоним внутри
    // класса: части контроллера зовут её просто Message, как и раньше.
    using Message = ChatMessage;
    using BatchCall = ChatBatchCall;
    // Вложения строки в виде чипов ленты: имя, путь, тип и ссылка на превью у
    // картинки. Файлов не читает — миниатюру грузит Image по sourceSize.
    QVariantList attachmentChips(const Message &message) const;

    // Общий хвост send/sendRequest: запись вопроса, проверка настроек, старт шага.
    // appendUser = false — вопрос уже стоит в ленте: так идут правка вопроса и
    // «ещё раз», и второй пары «вопрос-ответ» в ленте не появляется.
    void beginTurn(const QString &prompt, bool appendUser = true);
    // Откат ленты до строки вопроса: хвост уходит и из ленты, и из рабочего
    // диалога хода. Возвращает текст вопроса (пусто — откатывать нельзя);
    // контекст хода и команду берёт из самой строки.
    QString rewindToQuestion(int row);
    // Начало «этого хода»: строка последнего вопроса (0 — вопросов нет).
    int turnStart() const;
    // Заголовок разговора из первого вопроса.
    QString titleFromPrompt(const QString &prompt) const;
    // Новый id разговора: имя файла, по которому его находят в списке.
    QString newThreadId() const;
    // Лента и всё, что по ней считается (токены, сжатие, стадия хода) — общая
    // часть «Очистить переписку» и «Новый разговор»: разница только в файле.
    void dropFeed();
    // Файл разговора: шапка (заголовок, время, токены, границы сжатия), лента
    // и — если ход не доведён — его рабочий диалог (см. resumeTurn).
    QJsonObject threadJson() const;
    // Ход оборван сбоем: его рабочий диалог становится основанием для
    // «продолжить» (тот же путь, что у загруженного из файла хода).
    void offerResume();
    bool loadThreadJson(const QJsonObject &root);
    void scheduleThreadSave();
    // Итог токенов по разговору: сумма по строкам вопросов.
    int threadTokens() const;
    // Строки списка разговоров. Пустой запрос — все разговоры (так работает
    // threads()), непустой — только совпавшие: поиск и список идут одним
    // путём, иначе у поиска был бы свой формат строки. allProjects — не
    // отбрасывать разговоры других проектов.
    QVariantList threadRows(const QString &needle, bool allProjects) const;
    // Уровень размышлений существует только у думающей модели: при смене на
    // быструю он возвращается в «Авто» — иначе пилюля обещала бы глубину,
    // которой у выбранной модели нет.
    // Сброс уровня при быстрой модели; true — сброс случился (о нём говорим
    // в settingsNote, иначе человек не понимает, почему уровня нет).
    bool normalizeEffortForModel();
    // Ручная правка ключа, базы или модели разъезжается с выбранным профилем:
    // имя снимается, значения остаются (как у пресета хода).
    void syncProfileName();
    // Контекст хода одним блоком: активный файл, вложения, упоминания.
    // Собирается здесь, а не в QML: существование и размер файла проверяет C++.
    // compact — без текстов: только пути, выделение и имена (нужен текст —
    // read_file): на шаге ≥ kContextCompactFromStep тексты уже были в диалоге.
    QString contextBlock(const QVariantMap &payload, bool compact = false) const;
    // Едет ли контекст хода без текстов на этом шаге (см. kContextCompactFromStep).
    bool contextCompact() const;
    // Картинки-вложения отдельными частями content (image_url + data URL):
    // текстом их не прочитать, а в контекст-блок они попасть не должны.
    // Формат — OpenAI-совместимый; сервер без vision вернёт 400 на таком шаге.
    // На вход — вложения хода (Message::attachments или payload композера).
    QJsonArray contextImageParts(const QVariantList &attachments) const;
    int appendMessage(const QString &kind, const QString &text, bool pending = false);
    // Карточка вопроса: вид "prompt", варианты ответа и отметка «ждёт ответа».
    int appendPrompt(const QString &question, const QStringList &options);
    // ask_user: цикл останавливается до ответа пользователя (busy = false),
    // а вызов запоминается — с него же продолжится шаг (см. answerPrompt).
    void startAskUser(const QJsonObject &call, const QJsonObject &arguments);
    // Закрыть висящий вопрос: ответ, «пропустить» или отмену хода.
    void closePrompt(const QString &answer);
    // Общий хвост закрытия вопроса: карточка получает подпись для показа,
    // а шаговый цикл — tool-сообщение с тем же смыслом, после чего шаг
    // продолжается с того же места очереди. Используется и ответом человека,
    // и таймаутом (у него подпись и текст разведены).
    void finishPrompt(const QString &toolContent, const QString &cardAnswer);
    // Третий режим доступа (TASKS.md, P2.6): вызовы, которые «Спрашивать»
    // запрещает целиком, в режиме confirm ждут разрешения человека.
    static bool approvalRequired(const QString &tool);
    // Проходит ли вызов без вопроса: подходит под правило сессии или «всегда»
    // (см. ai/ApprovalRules.h). Правила спрашиваются только в режиме confirm —
    // в полном доступе вопроса и так нет, а в «Спрашивать» правила не разрешают
    // запрещённое.
    bool approvalGranted(const QString &name, const QJsonObject &arguments) const;
    // Запомнить одобрение вызова: rule для "session" ложится в память, для
    // "always" — ещё и в ai.ini. Возвращает причину, если запись на диск не
    // удалась (пусто — записано или незачем).
    QString rememberApproval(const QString &scope, const QString &name,
                             const QJsonObject &arguments);
    // Решение по ответу карточки: только этот вызов, в этой сессии, всегда или
    // отказ. «Разрешить»/«разрешаю»/«да» — этот вызов; «В этой сессии» — правило
    // в памяти; «Всегда» — оно же в ai.ini. Пустое, «Отклонить» и любое
    // пояснение — отказ (пояснение уйдёт модели причиной).
    enum class ApprovalScope { Deny, Once, Session, Always };
    static ApprovalScope approvalDecision(const QString &answer);
    // Карточка подтверждения: вопрос, четыре ответа, шаг на паузе (busy = false).
    // Стоит в m_promptRow — форма и механика те же, что у ask_user.
    void startApproval(const QJsonObject &call, const QString &name, const QJsonObject &arguments);
    // Хвост закрытия: разрешено — вызов идёт своим обычным путём (а «сессия» и
    // «всегда» ещё и запоминаются правилом), отклонено — модели уходит отказ
    // решением человека, а шаг продолжается.
    void finishApproval(const QString &answer, const QString &cardAnswer);
    // Что именно разрешают, одной строкой: «edit_file · src/a.cpp»,
    // «run_command · ctest -R TestChat», «web_fetch · https://…».
    static QString approvalText(const QString &name, const QJsonObject &arguments);
    // Выполнение вызова: ветки инструментов, вынесенные из runNextCall, чтобы
    // разрешённый вызов шёл ровно тем же путём, что и обычный.
    void dispatchCall(const QJsonObject &call, const QString &name, const QJsonObject &arguments);
    // Таймаут вопроса: вопрос закрывается как пропущенный, ход продолжается.
    // seq — поколение вопроса, которому ставился таймер: срабатывание от
    // прошлого вопроса (человек ответил, а следующий уже спросил) игнорируется.
    void timeoutPrompt(quint64 seq);
    // Тик остатка времени: раз в секунду уменьшает его и обновляет карточку
    // со statusText. Пока вопроса нет — таймер стоит (см. startAskUser).
    void tickPrompt();
    // Остаток времени готовой строкой для карточки и статуса.
    QString promptCountdownText() const;
    // Статус паузы вопроса: с таймаутом — с остатком времени, без — просто
    // «ждёт ответа».
    QString promptWaitStatus() const;
    // Единая точка записи текста: текст и его блоки не должны разъезжаться.
    void setMessageText(int row, const QString &text, bool pending = false);
    // Размышления — своя строка (kind "thinking"), поэтому и запись своя:
    // текст ответа и мысли шага больше не делят одну запись.
    void setThinkingText(int row, const QString &thinking, bool pending = false,
                         int thinkingMs = 0);
    // Блоки markdown для строки: короткий текст разбирается сразу, длинный —
    // в пуле агента, и тогда в модель прилетает отдельное dataChanged(BlocksRole).
    // Синхронная ветка сама сигнал не шлёт — это делает вызывающий (setMessageText).
    void updateBlocks(int row, const QString &text);
    // Ответ модели: блоки markdown считаются в потоке агента, а не в UI-потоке
    // (ответ приходит целиком и бывает длинным).
    void applyAnswer(int row, const QString &text);
    void setBusy(bool busy);
    // Отложить вопрос до конца хода: слот один, новый вопрос заменяет прежний
    // (второй текст человек набрал позже и он важнее).
    void queueRequest(const QVariantMap &payload);
    // Отправить отложенный вопрос, если ход уже закончился, а не просто встал
    // на паузу ask_user: иначе новый ход снял бы карточку, на которую человек
    // ещё не ответил.
    void flushQueued();
    void setStatus(const QString &status);
    // Плотность ленты → разворот карточек: общая часть setDensity и applyPreset.
    void applyDensityToFeed(const QString &density);
    // Стадия хода: одна точка записи, чтобы QML не собирал её из statusText.
    void setTurnPhase(const QString &phase);
    QString defaultStatus() const;
    // usage из ответа сервера: копится по шагам хода, сбрасывается в beginTurn.
    // Возвращает разобранный usage этого шага — из него собирается строка шага.
    ChatUsage::Usage addUsage(const QJsonObject &root);
    // Сервер сообщил возможности модели в /models — подставить флаг vision,
    // если человек его не выставлял. true — значение изменилось.
    bool applyServerVision();
    // true — про выбранную модель сервер сказал, понимает ли она картинки.
    bool visionKnown() const;
    // Сообщения запроса как есть: system, видимая история (с учётом сжатия),
    // сводка выпавшего и рабочий диалог текущего хода. Один источник правды
    // и для тела запроса, и для оценки бюджета.
    QJsonArray composeMessages() const;
    // Оценка токенов по уже собранному массиву: то же, что contextTokens(), но
    // без второй сборки — она и есть самая дорогая часть шага (system с
    // правилами проекта плюс вся история).
    int contextTokensFor(const QJsonArray &messages) const;
    // Оценка токенов сообщений с запоминанием. contextTokens() зовут часто и по
    // разным поводам: contextText/contextPercent — на каждый пересчёт вёрстки из
    // QML, toolClipLimit — на каждый вызов инструмента, addUsage — на каждый шаг
    // цикла. Сборка всего массива заново (JSON-объекты, копии текстов, проход
    // оценки по всем символам) на каждый такой зов — плата ни за что: вход у них
    // один и тот же, это тот же запрос, что уедет следующим.
    int contextMessagesTokens() const;
    // Опись состояния запроса для кэша выше: версия содержимого плюс то, что
    // меняется мимо неё (размеры ленты и шага, поля system, правила проекта).
    // Сверяется по полям, без строки-ключа: склейка через join на каждый зов
    // (а зовут contextTokens из вёрстки QML) — выделение памяти ради сравнения,
    // которое и так поэлементное. QString-поля разделяемые: пока строка не
    // менялась, сравнение отсекается по указателю на общие данные.
    struct ContextStamp
    {
        quint64 state = 0;
        int messages = -1;
        int historyStart = -1;
        int stepMessages = -1;
        int contextBlock = -1;
        bool compact = false;
        int summary = -1;
        int images = -1;
        int rulesSize = -1;
        QString mode;
        QString access;
        QString commandHint;
        QString projectRoot;
        QStringList disabledTools;
        bool vision = false;
    };
    // Размер правил проекта для описи: ProjectRules::text кэширует текст, но
    // файл на диске (stat) проверяет на каждый зов, а опись сверяется из вёрстки
    // на каждый пересчёт — поэтому диск опрашивается не чаще kRulesRecheckMs.
    int rulesCacheSize() const;
    // Содержимое запроса изменилось: строки ленты, рабочий диалог шага, контекст
    // хода, сводка, границы истории. Зовётся в местах записи — там же, где
    // меняется то, что уедет модели.
    void touchContextState();
    // Инструкция для system: режим, доступ, команда композера.
    QString systemPrompt() const;
    // Тело запроса из уже собранных сообщений: оценка бюджета и тело — один
    // массив, второй раз composeMessages не зовётся (TASKS.md, P5).
    QByteArray buildBody(const QJsonArray &messages) const;
    // Сжатие контекста перед запросом. Возвращает true, если что-то выпало
    // и ушло в сводку: тогда запрос надо отложить до её прихода.
    bool compactContext(bool force, const QJsonArray &messages);
    // Запрос сводки (тот же /chat/completions, но вне шагового цикла).
    void requestCompaction(const QString &dump);
    void applyCompaction(QNetworkReply *reply);
    // Ступень перед postStep: ушли за порог — сжимаем и ждём сводку.
    bool compactBeforeStep(const QJsonArray &messages);
    // Токены схемы инструментов с кэшем по настройкам: JSON строится тяжело,
    // а contextTokens читается из QML на каждый пересчёт вёрстки.
    int toolsTokens() const;
    // Работает ли у сервера кэш префикса запроса: usage с cached_tokens > 0
    // уже приходил. От этого зависит порог сжатия (ContextBudget): там, где
    // кэша нет, каждый пересланный килобайт платится полностью.
    bool promptCacheActive() const;
    // Сколько байт вывода инструмента уходит модели в этом шаге (см.
    // toolClipLimitFor): на большом окне потолок kToolClipLimit, на маленьком —
    // доля остатка окна, иначе один read_file съедает весь контекст шага.
    int toolClipLimit() const;
    // Текст выпавших сообщений для сводки: роли, вызовы и начала выводов.
    QString dumpForSummary(const QVector<int> &historyRows, const QJsonArray &stepMessages) const;
    // Ужимает старые выводы инструментов в рабочем диалоге хода (см. шаг 1026
    // и ChatControllerTurn.cpp): каждый следующий шаг пересылает их целиком,
    // а модель уже с ними поработала. Зовётся из postStep перед сборкой запроса.
    void shrinkStepMessages();
    // Шаговый цикл агента: один запрос — либо tool_calls, либо финальный ответ.
    void postStep();
    void handleStep(QNetworkReply *reply);
    // Разбор уже разобранного ответа: handleStep отдаёт готовый JSON, чтобы
    // тело ответа не парсилось второй раз (оно бывает в сотни килобайт).
    // Возвращает номер строки ответа: строку размышлений он мог убрать.
    int handleReply(const QJsonObject &root, QNetworkReply *reply, int row);
    // Стриминг ответа (SSE): readyRead копит байты, разбирает строки
    // «data: {…}» и дописывает текст в открытую строку ленты. Из дельт
    // собирается тот же JSON, что приходит без stream, поэтому дальше путь
    // один — handleStep: разбор дельт и целого ответа не разъезжаются.
    enum class StreamMode { Unknown, Sse, Plain };
    void readStream(QNetworkReply *reply);
    void consumeStreamLine(const QByteArray &line);
    // Дописать накопленный текст в строку ленты — не чаще раза в
    // kStreamPaintMs: пересборка вёрстки на каждую дельту дороже самого ответа.
    void flushStreamText(bool force = false);
    // Собранный из дельт ответ в том виде, в каком его ждёт handleStep.
    QJsonObject streamRoot() const;
    void resetStream();
    // Повтор шага при 429/5xx и обрыве сети: пауза растёт, «стоп» её снимает
    // (см. cancel). true — повтор назначен и шаг ещё не завершён.
    // status и error — код ответа и вид сбоя того запроса, который сорвался.
    bool scheduleRetry(const QString &reason, int status, int error);
    // Где в тексте карточки «путь:строка»: путь абсолютный, строка с 1.
    QVariantList toolTargetsFor(const QString &text) const;
    bool toolsEnabled() const;
    QJsonArray toolsSchema() const;
    // ok выставляется в false на ошибке инструмента: карточка красит шапку.
    // Файловые инструменты (list_dir/read_file/search_text/write_file) считаются
    // в пуле потоков: результат приходит в finished QFutureWatcher, и только оттуда
    // продолжается шаговый цикл (см. runNextCall). UI-поток не замирает.
    void startFileTool(const QJsonObject &call, const QString &name, const QJsonObject &arguments);
    // find_references — единственный файловый инструмент с ответом не сразу:
    // сначала запрос к серверу, потом чтение строк-контекста в finishReferences.
    void startReferences(const QJsonObject &call, const QJsonObject &arguments);
    // find_symbol: «где объявлен» — workspace/symbol по имени. Позиция и
    // открытый документ не нужны: сервер ищет по своему индексу проекта.
    void startFindSymbol(const QJsonObject &call, const QJsonObject &arguments);
    void finishWorkspaceSymbols(const QString &query, const QVariantList &items);
    // file_skeleton: карта файла от сервера (documentSymbol) — точные границы
    // и detail там, где своя эвристика угадывает. false — сервер не умеет или
    // файла нет у него: тогда вызов уходит в FileTools::run.
    bool startSkeletonFromServer(const QJsonObject &call, const QJsonObject &arguments);
    void finishDocumentSymbols(const QString &path, const QVariantList &items);
    // Сервер промолчал — карта строится своим путём (Skeleton), а не пропадает.
    void timeoutSkeleton();
    // diagnostics — срез модели панели. Перед срезом файлы (или всё, что
    // открыто у сервера) спрашиваются у сервера запросом textDocument/diagnostic:
    // агент пишет файлы мимо редактора, а clangd 3.17 push после такой правки
    // не шлёт — без запроса шаг видел бы устаревшее «чисто».
    void startDiagnostics(const QJsonObject &call, const QJsonObject &arguments);
    // Ответ сервера по одному файлу: ждём все запрошенные, потом отдаём срез.
    void finishPullDiagnostics(const QString &path, const QVariantList &items);
    // Хвост вызова: срез модели и карточка (сразу или после ответов сервера).
    void completeDiagnostics();
    // Сервер не ответил за kDiagnosticsTimeoutMs — отдаём то, что уже есть.
    void timeoutPullDiagnostics();
    void finishReferences(const QString &path, int line, int character,
                          const QVariantList &locations);
    // call_hierarchy — «кто это зовёт»: два ответа сервера (prepareCallHierarchy,
    // incomingCalls), своим путём по той же причине, что у find_references.
    void startCallHierarchy(const QJsonObject &call, const QJsonObject &arguments);
    void finishCallHierarchy(const QString &path, int line, int character,
                             const QVariantMap &hierarchy);
    // rename_symbol: три шага — prepareRename (можно ли и какое слово имя),
    // rename (правки по проекту) и запись этих правок в пуле агента.
    void startRename(const QJsonObject &call, const QJsonObject &arguments);
    void finishPrepareRename(const QString &path, int line, int character, const QVariantMap &info);
    void finishRename(const QString &path, int line, int character, const QVariantMap &edit);
    // code_action: быстрые правки сервера к диагностике. Два ответа подряд, как
    // у rename: сначала список действий, потом правки выбранного. Номер действия
    // без аргументов не угадывается — первый вызов без index/title возвращает
    // список, второй применяет выбранное.
    void startCodeAction(const QJsonObject &call, const QJsonObject &arguments);
    void finishCodeActions(const QString &path, int line, int character,
                           const QVariantList &actions);
    void finishCodeActionEdit(const QString &path, int line, int character,
                              const QVariantMap &edit);
    // Сервер не ответил за kCodeActionTimeoutMs: вызов завершается без правки.
    void timeoutCodeAction();
    // Журнал чтения после вызова: обзор по маске приносит отпечатки сразу по
    // многим файлам, остальные — один (stampPath/stamp). Запись на диск ещё и
    // сбрасывает индекс проекта: search_text должен видеть файлы как есть.
    void mergeReadStamps(const QHash<QString, QString> &stamps, bool wrote);
    // Сказать языковым серверам, что файлы изменились мимо редактора:
    // FileTools::Result::writtenPaths. Иначе сервер считает текст старым, и
    // диагностика в панели врёт до перезапуска сервера.
    void notifyLspFilesChanged(const QStringList &paths);
    // Форматирование сразу после своей правки: диапазон знает FileTools
    // (changeStartLine/EndLine), а выровнять его просим у сервера. true —
    // вызов отложен и завершится из finishFormat (или по таймауту).
    bool startFormatAfterEdit(const QJsonObject &call, const QString &output,
                              const QString &stampPath, int startLine, int endLine,
                              const UndoInfo &undo = UndoInfo());
    void finishFormat(const QString &path, const QVariantList &edits);
    // Свой хвост вызова: сервер не ответил — завершаем без форматирования,
    // а не держим шаг агента.
    void timeoutFormat();
    // Автопроверка правки (TASKS.md: «диагностика в ответ инструмента»): срез
    // панели «Проблемы» по записанному файлу дописывается в текст результата
    // edit_file/write_file, чтобы модель видела сломанный код сразу, а не
    // следующим `diagnostics`. Спрашивает сервер так же, как этот инструмент
    // (pull), и ждёт не дольше kDiagnosticsTimeoutMs. true — вызов завершится
    // из completePostEditCheck; false — проверять нечего или некому.
    bool startPostEditCheck(const QJsonObject &call, const QString &output, int elapsedMs, bool ok,
                            const UndoInfo &undo, const QString &absolutePath);
    // Хвост проверки: строка «новых ошибок N» в выводе и обычное завершение вызова.
    void completePostEditCheck();
    // Ход отменён или начат новый: ждать ответ сервера больше не для кого.
    void dropPostEditCheck();
    // Забыть висящие вызовы сервера (ссылки, скелет, карта файла, переименование,
    // диагностика) и погасить их таймеры. Одно место на два повода — новый
    // вопрос и «стоп»: поколение вызова (m_toolSeq) сдвигает вызывающий, а
    // список забываемых полей обязан быть один, иначе один из поводов
    // оставит чужой ответ в шаге.
    void resetPendingCalls();
    // Вывод инструмента — отдельной записью в ленте (kind "tool"), чтобы шаг
    // агента было видно, а не только в подсказке статуса. Вставка идёт только
    // из готового ToolFeed: разбор markdown живёт в потоке агента.
    int appendToolCard(const QString &name, const ToolFeed &feed, int elapsedMs, bool ok,
                       const UndoInfo &undo = UndoInfo());
    // Синхронный путь — для отладочной ленты (CHUI_DEBUG_AI_FEED).
    int appendToolResult(const QString &name, const QString &output, int elapsedMs, bool ok);
    // Асинхронный путь: вывод готовится в потоке агента, карточка — по finished.
    void appendToolCardAsync(const QString &name, const QString &output, int elapsedMs, bool ok,
                             const UndoInfo &undo = UndoInfo());
    // Строка ответа текущего шага. «думает…» открывается заново ПОД карточками
    // инструментов: иначе финальный текст дописывается в строку, созданную до
    // первого вызова, и оказывается выше карточек — то есть вне видимой области,
    // потому что лента держится за низ. Пустую заглушку прошлого шага убираем.
    // Строка размышлений шага открывается РАНЬШЕ строки ответа: в ленте она
    // стоит над ответом и над карточками вызовов, а ChatFeedModel собирает её
    // с ними в одну лестницу (её рисует ChatFeedHtml). Пустую заглушку (модель без
    // размышлений) убирает finishThinkingRow.
    int beginThinkingRow(int beforeRow);
    int insertMessageRow(int row, const QString &kind, const QString &text, bool pending);
    void removeEmptyThinkingRow();
    void finishThinkingRow();
    // Удаление строки ленты с поправкой всех номеров, что на неё завязаны:
    // строка размышлений стоит выше ответа, и его номер после удаления съезжает.
    void removeMessageRow(int row);
    int beginAnswerRow();
    void removeEmptyAnswerRow();
    void finishAnswerRow();
    void handleProbe(QNetworkReply *reply);
    // Вторая половина громкой проверки: /models говорит только «ключ живой».
    // Довольно ли этого для чата (модель на месте, тип API тот же, вызов
    // инструментов разрешён) — говорит дешёвый запрос на один токен.
    void probeChat();
    void handleChatProbe(QNetworkReply *reply);
    // Словами: код, причина от сервера и что это значит для человека.
    QString failureText(int status, const QByteArray &payload, QNetworkReply *reply) const;
    void handleBalance(QNetworkReply *reply);

    // Вызовы инструментов одного шага идут по очереди: run_command асинхронный,
    // поэтому следующий стартует уже из его finished, а UI-поток не блокируется.
    // Исключение — пачка независимых read-only вызовов (см. parallelSafe):
    // карточки и ответы инструментов пишутся в порядке вызовов.
    void runNextCall();

    // Можно ли звать инструмент одновременно с соседями: только чтение, ничего
    // не пишется и не ждёт одного на всех ресурса (процесса, сети, сервера).
    static bool parallelSafe(const QString &name);
    // Конец пачки подряд идущих read-only вызовов начиная с from.
    int parallelBatchEnd(int from) const;
    // Запуск пачки: все вызовы — в пул агента сразу.
    void startParallelCalls(int from, int to);
    // Готовы все — карточки и ответы инструментов по порядку, потом шаг дальше.
    void commitParallelCalls();
    // Пачка ещё считается. Граница шага (threadJson) ждёт и её: иначе в файл
    // попал бы assistant(tool_calls) без ответов инструментов.
    bool parallelBusy() const { return !m_parallel.isEmpty(); }
    void completeCall(const QJsonObject &call, const QString &output, const ToolFeed &feed,
                      int elapsedMs, bool ok, const UndoInfo &undo = UndoInfo());
    // run_command: вывод бывает в сотни килобайт — карточка готовится в фоне,
    // шаговый цикл продолжается из finished (порядок шага не меняется).
    void completeCallAsync(const QJsonObject &call, const QString &output, int elapsedMs, bool ok,
                           const UndoInfo &undo = UndoInfo());
    // web_fetch/web_answer: асинхронный GET, как run_command, но без QProcess —
    // ответ приходит в finished QNetworkReply. Сеть — исходящий трафик, поэтому
    // инструменты доступны только при полном доступе (проверка в startWeb, там же
    // адрес и аргументы).
    void startWeb(const QJsonObject &call, const QString &name, const QJsonObject &arguments);
    // Один GET. Редиректы разбираются вручную: каждый следующий адрес обязан
    // снова пройти WebTools::checkUrl, иначе приватный адрес достаточно было бы
    // отдать публичным редиректом. Резолв имени — в пуле агента, поэтому
    // настоящий запрос уходит из sendWebRequest.
    void requestWeb(const QUrl &url, int hop);
    void sendWebRequest(const QUrl &url);
    void handleWebReply(QNetworkReply *reply);
    // Завершение вызова: таймер долой, результат — модели и в карточку.
    void finishWeb(const QString &output, bool ok);
    // Обрывает запрос в полёте: «стоп», новый ход, деструктор.
    void abortWeb();
    // browser: отдельный процесс Chrome и CDP по WebSocket (см. ai/BrowserSession.h).
    // Доступ, бюджет хода и проверка аргументов — здесь, как у web_fetch: браузер
    // тоже уводит запрос наружу. Сам вызов асинхронный и закрывается сигналом
    // finished сессии.
    void startBrowser(const QJsonObject &call, const QJsonObject &arguments);
    // Запуск после проверки адреса (и резолва имени для open).
    void launchBrowser(const QString &action, const QJsonObject &arguments);
    void finishBrowser(const QString &output, bool ok);
    // «Стоп»: бросить вызов и погасить браузер с его группой процессов.
    void abortBrowser();
    // Потолок ответа для запроса: уровень размышлений или maxTokens, урезанные
    // по окну модели (ContextBudget::fitAnswerTokens). Нужен buildBody и
    // подсказке пилюли: они обязаны считать одинаково.
    // contextTokens — оценка того массива, который уйдёт в теле запроса.
    int responseBudget(int contextTokens) const;
    // Сказать в settingsNote, что окно модели урезало бюджет ответа (один раз
    // за ход): молча урезанная «Высокая» — это обман пилюли.
    void noteClampedBudget(int budget);
    // Пустая строка — команду запускать можно, иначе причина отказа.
    // trusted — команда собрана инструментом (`git_diff`), а не моделью:
    // политика доступа её не касается, проверка на sudo остаётся.
    QString commandRefusal(const QString &command, bool trusted = false) const;
    void startCommand(const QString &command, const QJsonObject &call, int timeoutMs,
                      bool trusted = false);
    void drainCommand();
    void finishCommand(int exitCode, bool timedOut, const QString &startError);
    // Убивает команду вместе с её группой процессов (таймаут, «стоп», новый ход).
    void abortCommand();

    QString m_projectRoot;
    // Счётчик сборок запроса (см. composeCount): mutable — composeMessages const.
    mutable int m_composeCalls = 0;
    // Кэш оценки сообщений (см. contextMessagesTokens): версия содержимого
    // запроса, которую поднимает touchContextState, и опись, по которой сверяется
    // кэш. mutable — contextTokens() const.
    quint64 m_contextState = 1;
    mutable ContextStamp m_contextStamp;
    mutable int m_contextCacheTokens = -1;
    // Замер размера правил проекта (см. rulesCacheSize): корень, для которого он
    // снят, и часы, по которым диск опрашивается заново.
    mutable int m_rulesSize = -1;
    mutable QString m_rulesRoot;
    mutable QElapsedTimer m_rulesClock;
    // Контекст хода (активный файл, вложения, упоминания) — уже собранный блок:
    // buildBody приклеивает его к последнему вопросу пользователя.
    QString m_contextBlock;
    // Тот же контекст без текстов активного файла и вложений — для шагов, где
    // он уже был в диалоге (см. kContextCompactFromStep). Пусто — компакт не
    // собрать, едет полный блок (старые треды, контекст без файлов).
    QString m_contextShort;
    // Вложения того же хода (см. Message::attachments): из них собираются и
    // m_contextImages, и m_attachmentTokens — при старте хода, «ещё раз» и
    // правке вопроса. Живут весь ход: контекст приклеивается к последнему
    // вопросу на каждом шаге агента.
    QVariantList m_contextAttachments;
    // Картинки того же хода: готовые части content. Живут весь ход, потому что
    // контекст приклеивается к последнему вопросу на каждом шаге агента.
    QJsonArray m_contextImages;
    // Команда композера (/explain, …): добавляет инструкцию к system на весь ход.
    QString m_commandHint;
    // Рабочий диалог текущего хода: assistant(tool_calls) и tool-сообщения.
    // В m_messages такие роли не кладём — модель их не показывает.
    QJsonArray m_stepMessages;
    int m_step = 0;
    int m_answerRow = -1;
    // Строка размышлений текущего шага (kind "thinking"); -1 — шаг их не открывал.
    int m_thinkingRow = -1;

    // Очередь вызовов текущего шага и позиция в ней.
    QJsonArray m_calls;
    int m_callIndex = 0;
    // Считающаяся сейчас пачка read-only вызовов (TASKS.md, P2.6): пусто —
    // вызовы идут по одному, как раньше.
    QVector<BatchCall> m_parallel;
    QElapsedTimer m_toolClock;
    // Часы шага: по ним считается длительность размышлений.
    QElapsedTimer m_stepClock;

    // Висящий ask_user: строка карточки и сам вызов. Пока вопрос не закрыт,
    // шаг не продолжается: ответ пользователя и есть вывод инструмента.
    int m_promptRow = -1;
    QJsonObject m_pendingCall;
    // Висящее подтверждение вызова: карточка стоит в m_promptRow (та же форма,
    // что у ask_user), а решение относится к этому вызову. Пустой
    // m_approvalCall — карточка спрашивает человека, а не разрешает вызов.
    QJsonObject m_approvalCall;
    QString m_approvalName;
    QJsonObject m_approvalArguments;
    // Правила подтверждений: сессия (в памяти) и «всегда» (ai.ini, читается в
    // конструкторе). Спрашиваются в runNextCall до карточки — вызов, который
    // подходит под правило, идёт сразу.
    QVector<ApprovalRules::Rule> m_sessionApprovals;
    QVector<ApprovalRules::Rule> m_alwaysApprovals;
    // Таймаут висящего вопроса: без него ход замирает навсегда (см. startAskUser).
    int m_promptTimeoutMs = 0;
    // Поколение вопроса: таймер ставится на номер, поэтому запоздавшее
    // срабатывание прошлого вопроса не закроет следующий (см. timeoutPrompt).
    quint64 m_promptSeq = 0;
    // Остаток времени на ответ, секунды. -1 — таймаута нет (или вопрос закрыт).
    // Тикает m_promptTick: карточка показывает его, пока ждёт ответа.
    int m_promptSecondsLeft = -1;
    QTimer *m_promptTick = nullptr;

    // Токены хода: usage сервера по шагам (prompt/completion/кэш) плюс оценка
    // вложений — она нужна, пока ответа ещё нет. Оценка не суммируется с usage:
    // серверный prompt_tokens картинки уже включает.
    ChatUsage::Usage m_turnUsage;
    ChatUsage::Usage m_stepUsage;
    int m_attachmentTokens = 0;
    // Делитель потолка вывода для пачки шага: сколько вызовов идёт разом
    // (см. batchClipLimit). У одиночного вызова — 1.
    int m_batchClipDiv = 1;
    // Калибровка оценки токенов по живому счёту: накопленные за сеанс est и
    // prompt сервера. Отношение в логе CALIB — поправка для
    // ChatUsage::estimateTokens на десятке шагов, а не на одной паре (TASKS.md).
    qint64 m_calibEst = 0;
    qint64 m_calibPrompt = 0;
    // Разброс одиночных пар за сеанс (лог CALIB, поле spread): cum у 100% при
    // широком разбросе — признак того, что веса верны, а гуляет состав шага.
    int m_calibLow = 0;
    int m_calibHigh = 0;
    // Кэш префикса у сервера: -1 — ещё не знаем (usage без cached не видели),
    // 0 — usage приходит, а cached_tokens всегда нулевой, 1 — попадания были.
    // Несколько шагов выборки на «нет кэша» — чтобы промах первого запроса
    // (кэша ещё не с чем сравнивать) не считался отсутствием кэша.
    int m_promptCache = -1;
    int m_usageSteps = 0;

    // Бюджет контекста (ai/ContextBudget.h). Окно — по id модели, а окружение
    // (CHUI_AI_CONTEXT_TOKENS) перекрывает: у локального сервера окно задано
    // при запуске, и угадать его по имени модели нельзя.
    int m_contextWindow = 0;
    // С какого сообщения видимая история едет в запрос: всё, что раньше, уже
    // заменено сводкой. Лента при этом показывает историю целиком — сжатие
    // касается запроса, а не экрана.
    int m_historyStart = 0;
    // Ход открыт: начат и ещё не закончен ни ответом, ни ошибкой, ни «стоп». По
    // нему видно, стоит ли писать рабочий диалог шага в файл треда: у
    // завершённого хода продолжать нечего.
    bool m_turnOpen = false;
    // Рабочий диалог шага из файла треда: assistant(tool_calls) и tool-ответы
    // на границе шага (очередь вызовов пуста). Отсюда resumeTurn поднимает ход
    // после перезапуска: в памяти этих сообщений уже нет.
    QJsonArray m_resumeSteps;
    int m_resumeRow = -1;
    // Строки правок, сделанных до «стоп» (см. stopMarkAvailable).
    QVector<int> m_stopRows;
    // Сводка выпавшей истории. Живёт до конца сеанса: переживает ходы, потому
    // что вопрос следующего хода опирается на то же, на что и предыдущий.
    QString m_contextSummary;
    // Сжатие в полёте: запрос сводки уже отправлен.
    QNetworkReply *m_compactReply = nullptr;
    // Сводка придёт — и шаг надо будет отправить (автосжатие перед postStep).
    bool m_compactPending = false;
    // Оценка контекста до сжатия — для честной строки «было → стало».
    int m_compactBefore = 0;
    // Кэш цены схемы инструментов: ключ — от чего она зависит.
    mutable int m_toolsTokens = 0;
    mutable QString m_toolsTokensKey;
    // Возможности моделей из последнего ответа /models: id -> понимает ли
    // картинки. Пусто — сервер ничего не сообщил, флаг vision остаётся ручным.
    QHash<QString, bool> m_modelCaps;
    // То же про размышления: id -> думает ли. Пусто — сервер молчал, и признак
    // берётся из имени (AiSettings::isReasoningModel).
    QHash<QString, bool> m_thinkingCaps;
    // Объявленные сервером уровни глубины: id -> supported_levels. Пусто —
    // значит параметр reasoning_effort этому серверу слать нечем: живой
    // DeepSeek валидирует его строго и отвечает 400 на чужое значение.
    QHash<QString, QStringList> m_effortCaps;
    // Окно модели из /models: id -> context_window. Главнее таблицы
    // ContextBudget (живой DeepSeek: 1048576 против 128000 в таблице).
    QHash<QString, int> m_windowCaps;
    // Вызов инструментов и потолок вывода из /models (TASKS.md, P6): id ->
    // умеет ли модель звать инструменты, id -> сколько токенов ей можно
    // ответить. Пусто — сервер молчал, и решает профиль или человек.
    QHash<QString, bool> m_toolCaps;
    QHash<QString, int> m_outputCaps;

    // Тихий запрос /models при старте: заметку в настройках он не трогает —
    // человек её не просил. Нужен ради того, что сервер говорит о модели сам
    // (глубина, окно): без этого уровень шёл бы только потолком ответа,
    // а окно бралось бы из таблицы.
    void probeModels(bool silent);
    bool m_probeSilent = false;
    // Ответ на однотокенный запрос чата и заметка от /models: при отказе
    // к ней дописывается причина, чтобы строка проверки читалась целиком.
    QNetworkReply *m_chatProbe = nullptr;
    QString m_checkNote;

    // Живая команда: указатель нужен, чтобы таймаут и cancel() могли убить
    // процесс, а не только оборвать HTTP-ответ.
    QProcess *m_command = nullptr;
    // pid лидера группы процессов (setsid в startCommand). По нему «стоп» и
    // таймаут убивают всю группу, а не только sh: иначе make → gcc доживают
    // сборку после того, как пользователь её отменил.
    qint64 m_commandPid = 0;
    QTimer *m_commandTimeout = nullptr;
    QByteArray m_commandOutput;
    QJsonObject m_commandCall;
    int m_commandTimeoutMs = 0;
    bool m_commandTruncated = false;
    // Живой GET сетевых инструментов: без указателя «стоп» не оборвал бы
    // запрос, а таймаут не закрыл бы вызов. Один на контроллер — вызовы шага
    // идут строго по очереди.
    QNetworkReply *m_webReply = nullptr;
    QTimer *m_webTimeout = nullptr;
    // Таймаут одного сетевого вызова: WebTools::kFetchTimeoutMs, окружение
    // CHUI_AI_FETCH_TIMEOUT (секунды) перекрывает; 0 — не взводить таймер.
    int m_webTimeoutMs = 0;
    // Бюджет сети на ход: сколько вызовов отпущено (kFetchCallsPerTurn,
    // CHUI_AI_WEB_CALLS перекрывает) и сколько уже потрачено. Кончился —
    // вызов получает отказ, а шаг идёт дальше по уже прочитанному.
    int m_webCallBudget = 0;
    int m_webCalls = 0;
    // Тот же бюджет, но в секундах (kWebSecondsPerTurn, CHUI_AI_WEB_SECONDS):
    // считаются все вызовы хода вместе, а миллисекунды — потому что три
    // быстрых страницы не должны обнулять счётчик. Остаток режет таймаут
    // текущего вызова; 0 — без предела.
    int m_webBudgetMs = 0;
    qint64 m_webSpentMs = 0;
    QElapsedTimer m_webClock;
    // Фактическая длительность взведённого таймаута: остаток бюджета может её
    // урезать, и в тексте ошибки должно стоять то же число, что и в таймере.
    int m_webTimerMs = 0;
    // Текущий вызов закрыл таймер, а не ответ: урезанный таймаут означает, что
    // вызов выбрал остаток бюджета до конца, хотя таймер вправе сработать на
    // миллисекунду раньше.
    bool m_webTimedOut = false;
    // Об урезанном бюджете ответа уже сказали в этом ходу (сброс в beginTurn).
    bool m_budgetNoteShown = false;
    QJsonObject m_webCall;
    QByteArray m_webBody;
    QUrl m_webUrl; // адрес текущего запроса (уже после редиректов)
    // Запрос Instant Answer — для шапки ответа: без него модель не поймёт,
    // к чему относится найденный факт.
    QString m_webQuery;
    int m_webHop = 0;
    // Номер резолва: ответ DNS из прошлого запроса (или после «стоп») не
    // должен уйти в сеть по чужому вызову.
    quint64 m_webResolveSeq = 0;
    int m_webStatus = 0;
    QString m_webContentType;
    // web_answer: тело — JSON Instant Answer, а не страница для разбора в текст.
    bool m_webAnswer = false;
    bool m_webTruncated = false;
    // Браузер агента: сессия поднимается первым вызовом browser и живёт до
    // конца хода (+минута тишины), поэтому указатель один на контроллер.
    // Вызов в полёте — m_browserCall: по нему finished сессии понимает, что
    // результат ещё нужен (после «стоп» вызов уже ничей).
    BrowserSession *m_browser = nullptr;
    QJsonObject m_browserCall;
    // Бюджет браузера на ход: вызовы и секунды, как у сети. Отдельный от
    // сети, потому что цена у него другая (процесс, а не GET).
    int m_browserCallBudget = 0;
    int m_browserCalls = 0;
    int m_browserBudgetMs = 0;
    qint64 m_browserSpentMs = 0;
    QElapsedTimer m_browserClock;
    // Номер резолва имени для browser open: как у web_fetch, ответ DNS из
    // прошлого вызова не должен запускать браузер.
    quint64 m_browserResolveSeq = 0;
    // Номер запуска файлового инструмента: по нему finished понимает, что его
    // результат устарел (нажали «стоп» или начался новый ход). Указатель на
    // задачу для этого не годится — брошенные задачи доживают в пуле потоков.
    quint64 m_toolSeq = 0;
    // Диагностика (см. setDiagnostics): срез модели в UI-потоке, без запроса.
    DiagnosticsModel *m_diagnostics = nullptr;

    // Висящий запрос к языковому серверу: ответ приходит сигналом, а не сразу,
    // поэтому между запросом и ответом живёт его состояние — сам вызов
    // инструмента, место, о котором спросили, и поколение (его сдвигают «стоп» и
    // новый ход: пришедший после отмены ответ ничего не завершает). Место нужно
    // ещё и потому, что тем же сигналом отвечает сервер на запрос редактора:
    // чужой ответ вызов агента не закрывает.
    struct PendingServerCall
    {
        QJsonObject call; // пусто — не ждём
        QString path;
        int line = 0;
        int character = 0;
        quint64 seq = 0;

        bool waiting() const { return !call.isEmpty(); }
        void reset()
        {
            call = QJsonObject();
            path.clear();
            line = 0;
            character = 0;
        }
        bool samePlace(const QString &p, int l, int c) const
        {
            return path == p && line == l && character == c;
        }
    };

    // Языковой сервер (см. setLsp) и висящий запрос ссылок: ответ приходит
    // сигналом, а вызов инструмента завершается им, а не сразу.
    LspManager *m_lsp = nullptr;
    PendingServerCall m_ref; // find_references
    // find_symbol: ответ на workspace/symbol. Позиции нет — свой ответ от
    // чужого отличаем по имени запроса (сервер отвечает тем же сигналом).
    QJsonObject m_symbolCall;
    QString m_symbolQuery;
    quint64 m_symbolSeq = 0;
    // file_skeleton от сервера: путь — по нему отличаем свой ответ от чужого
    // (сигналом ходит и редактор), вызов — чтобы завершить его из сигнала.
    QJsonObject m_skelCall;
    QString m_skelPath;
    QJsonObject m_skelArguments; // для отката в FileTools по таймауту
    QTimer *m_skelTimer = nullptr;
    // call_hierarchy: ожидание ответа сервера; состояние — как у ссылок.
    PendingServerCall m_call;
    // Направление спрашивали (incoming — кто зовёт, outgoing — кого зовёт):
    // тем же сигналом отвечает сервер и на запрос редактора.
    bool m_callOutgoing = false;
    // Форматирование после правки: вызов ждёт ответа сервера не дольше
    // kFormatTimeoutMs. m_formatPath — абсолютный путь, по нему же сверяется
    // ответ: сигналом ходит и редактор.
    QJsonObject m_formatCall;
    QString m_formatPath;
    QString m_formatOutput;
    bool m_formatOk = true;
    int m_formatElapsedMs = 0;
    // Автопроверка правки: ошибок в файле до записи (сколько было — снимается
    // в startFileTool) и сам вызов, чей ответ ждёт срез панели «Проблемы».
    int m_editBaseline = -1;
    QJsonObject m_checkCall;
    QString m_checkOutput;
    QString m_checkPath;
    int m_checkBefore = 0;
    int m_checkElapsedMs = 0;
    bool m_checkOk = true;
    UndoInfo m_checkUndo;
    QTimer *m_checkTimer = nullptr;
    // Откат вызова, который ждёт форматирования: сервер переписывает файл ещё
    // раз, поэтому отпечаток в undo обновляется по результату форматирования
    // (снимок при этом тот же — прежний текст правки).
    UndoInfo m_formatUndo;
    QTimer *m_formatTimer = nullptr;
    // Диагностика по запросу: вызов ждёт ответов по m_diagPending (пути, по
    // которым спросили) не дольше kDiagnosticsTimeoutMs. m_diagFilter — путь
    // из аргументов (пусто — весь проект): по нему же фильтруется срез.
    QJsonObject m_diagCall;
    QString m_diagFilter;
    QSet<QString> m_diagPending;
    quint64 m_diagSeq = 0;
    QTimer *m_diagTimer = nullptr;
    // rename_symbol: вызов ждёт два ответа сервера подряд, поэтому состояние
    // живёт между ними. m_renamePrepared отличает ответ rename от prepareRename.
    PendingServerCall m_rename;
    QString m_renameNewName;
    bool m_renamePrepared = false;
    // code_action: два ответа сервера подряд, состояние живёт между ними.
    // m_actionApplied отличает ответ на применение действия от списка: сигналы
    // разные, но проверка позиции у них общая.
    PendingServerCall m_action;
    int m_actionIndex = 0;
    bool m_actionApplied = false;
    QTimer *m_actionTimer = nullptr;
    // Отпечатки последнего чтения: путь от корня -> sha1, который модель видела
    // (см. FileTools::Context::readStamps). Нужны, чтобы правка без base_sha1
    // не легла поверх файла, изменённого после чтения командой run_command.
    QHash<QString, QString> m_readStamps;
    // Что модель уже прочитала в этом ходе: путь -> «sha1|first-last;…»
    // (см. FileTools::coverMerge). По нему повторное чтение того же диапазона
    // при неизменном файле отвечает шапкой «без изменений», а не текстом.
    // Живёт ровно столько, сколько текст живёт в диалоге: новый ход, сжатие
    // и сокращённый шаг журнал снимают.
    QHash<QString, QString> m_readCovers;

    // Свой пул агента: файловые инструменты и подготовка ленты не занимают
    // глобальный пул QtConcurrent (там же могут считаться чужие задачи) — и
    // наоборот, чужое не тормозит агента. Один поток: вызовы шага идут по очереди.
    QThreadPool *m_agentPool = nullptr;

    // Свой менеджер создаётся всегда: транспорт можно подменить (тесты),
    // и тогда m_network указывает на подмену, а свой остаётся для возврата.
    QNetworkAccessManager *m_ownedNetwork = nullptr;
    QNetworkAccessManager *m_network = nullptr;
    QNetworkReply *m_reply = nullptr;
    // Стриминг текущего шага (см. readStream): режим разбора, недочитанная
    // строка, накопленные дельты и строка ленты, куда они дописываются.
    StreamMode m_streamMode = StreamMode::Unknown;
    QByteArray m_streamBuf;
    QString m_streamText;
    QString m_streamThinking;
    QJsonArray m_streamCalls;
    QJsonObject m_streamUsage;
    QJsonObject m_streamError;
    QString m_streamFinish;
    bool m_streamSawData = false;
    int m_streamRow = -1;
    QElapsedTimer m_streamPaint;
    // Дописывание не чаще kStreamPaintMs, но последний кусок терять нельзя:
    // если дельты кончились между двумя тиками, хвост допишет этот таймер.
    QTimer *m_streamPaintTimer = nullptr;
    // Сервер не понял stream_options (include_usage): второй раз не шлём,
    // иначе шаг упирался бы в 400 на каждом запросе, а счётчика токенов нет.
    bool m_usageOptOut = false;
    // Попытка отправки шага: 1 — первая, дальше 2 и 3 с паузой (см.
    // scheduleRetry). Сбрасывается в beginTurn.
    int m_tryIndex = 1;
    QTimer *m_retryTimer = nullptr;
    QNetworkReply *m_probe = nullptr;
    // Остаток на счёте: последний удачный ответ, пояснение к нему (ошибка
    // связи пишется сюда, а не в settingsNote: окно про сессию, не про ключ)
    // и признак «запрос в полёте» — кнопка «Обновить» по нему гаснет.
    QNetworkReply *m_balanceReply = nullptr;
    AiBalance::Info m_balance;
    QString m_balanceNote;
    bool m_balanceBusy = false;
    QVector<Message> m_messages;
    AiSettings m_settings;
    QString m_statusText;
    // idle | thinking | tool | answer. Не сохраняется на диск: это состояние
    // текущего хода, а не настройка.
    QString m_turnPhase = QStringLiteral("idle");
    QString m_settingsNote;
    QStringList m_availableModels;
    bool m_busy = false;
    // Отложенный вопрос целиком, а не один текст: команда композера, вложения
    // и контекст хода живут ровно один ход, и собирать их заново из QML
    // пришлось бы уже без файлов на экране.
    QVariantMap m_queued;
    QString m_queuedText;

    // Разговор на диске: id файла (пусто — ещё не записан), заголовок из
    // первого вопроса и отложенная запись. Один файл на разговор: имя файла и
    // есть id, поэтому список разговоров — это список файлов.
    QString m_threadId;
    QString m_threadTitle;
    // Проект разговора: корень, с которым работал агент (meta.project в файле).
    // Пишется текущим корнем — разговор, продолженный в другом проекте,
    // переезжает в него, а не остаётся в старом списке.
    QString m_threadProject;
    QTimer *m_threadSaveTimer = nullptr;
    // Строка вопроса текущего хода: по ней видно, чей контекст (файл,
    // вложения) ещё жив при «ещё раз», и куда писать токены хода.
    int m_turnRow = -1;
};