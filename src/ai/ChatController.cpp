// Ядро: настройки, профили, уровни, ключ и модель, проверка связи,
// баланс, транспорт и всё, что читается и пишется из композера.
//
// Часть ChatController: см. src/ai/ChatControllerPrivate.h и ChatController.h.

#include "ai/ChatController.h"

#include "ai/ChatControllerPrivate.h"

using namespace chui::ai::chatdetail;

// Подмена транспорта: тестам нужны готовые ответы сервера без сети. Свой
// менеджер при этом остаётся в объекте и возвращается по nullptr.
void ChatController::setTransport(QNetworkAccessManager *manager)
{
    m_network = manager ? manager : m_ownedNetwork;
}

// Своя база без ключа — это локальный сервер (Ollama и подобные): он ключа
// не требует, поэтому такой режим считаем настроенным.
bool ChatController::isConfigured() const
{
    return !m_settings.apiKey.isEmpty() || m_settings.isCustomBase();
}

QString ChatController::defaultStatus() const
{
    if (!isConfigured())
        return QStringLiteral("ключ не задан");
    // Модель и режим выбираются пилюлями композера, здесь — только хост.
    return QUrl(m_settings.baseUrl).host();
}

void ChatController::setModelName(const QString &model)
{
    const QString trimmed = model.trimmed();
    if (trimmed.isEmpty() || trimmed == m_settings.model)
        return;
    m_settings.model = trimmed;
    // Смена модели руками разъехалась бы с сохранённым набором.
    m_settings.preset.clear();
    // Вместе с набором — и с профилем провайдера: он помнит модель тоже.
    syncProfileName();
    // Ручной выбор быстрой модели — это и есть та модель, в которую вернёт
    // снятие уровня: запоминаем её до того, как normalizeEffortForModel
    // погасит сам уровень (см. AiSettings::setReasoning).
    if (!reasoning())
        m_settings.prevModel = trimmed;
    normalizeEffortForModel();
    m_settings.save();
    // У другой модели другое окно — порог сжатия считается от него.
    m_contextWindow = resolveContextWindow(m_settings.model, m_windowCaps);
    emit contextChanged();
    // Модель сменилась — если про неё сервер уже сказал, понимает ли она
    // картинки, флаг подставляется сразу (если его не выставили руками).
    applyServerVision();
    emit modelChanged();
    emit settingsChanged();
    setStatus(defaultStatus());
}

QStringList ChatController::modelIds() const
{
    // /models — источник правды; запасной список из AiSettings — только пока
    // проверка связи не ответила (пустой конфиг, офлайн).
    return m_availableModels.isEmpty() ? AiSettings::knownModels() : m_availableModels;
}

bool ChatController::reasoningAvailable() const
{
    for (const QString &id : modelIds()) {
        if (isReasoningModel(id))
            return true;
    }
    return false;
}

QString ChatController::reasoningModel() const
{
    for (const QString &id : modelIds()) {
        if (isReasoningModel(id))
            return id;
    }
    return QString();
}

// Правило «модель думает» отдаётся в QML: шторка и значки композера раньше
// держали свои регулярки и расходились с C++ (o3-mini: галочка включала,
// пилюля гасла). Источник один: ответ /models (ModelCaps::thinkingModels),
// а имя — запасной путь для серверов, которые в списке отдают одни id
// (DeepSeek, Ollama): qwen3:8b думает без «reason» в имени, а «…-pro»
// у чужого провайдера может быть обычной моделью.
bool ChatController::isReasoningModel(const QString &id) const
{
    return AiSettings::isReasoningModel(id, m_thinkingCaps);
}

void ChatController::setReasoning(bool on)
{
    if (on == reasoning())
        return;

    // Переключение — это смена id модели, поэтому список берём реальный.
    if (!m_settings.setReasoning(on, modelIds(), m_thinkingCaps)) {
        setSettingsNote(
            on ? QStringLiteral("в списке нет думающей модели — ни по ответу сервера, "
                                "ни по имени; впишите её руками")
               : QStringLiteral(
                     "нет обычной модели для отключения размышлений — выберите её в списке"));
        return;
    }

    normalizeEffortForModel();
    m_settings.save();
    emit modelChanged();
    emit settingsChanged();
    setStatus(defaultStatus());
}

// Выбранная быстрая модель не умеет думать: уровень размышлений при ней
// ничего не значит, поэтому бюджет возвращается в «Авто» (maxTokens из настроек).
// true — уровень действительно сбросили: об этом надо сказать человеку.
bool ChatController::normalizeEffortForModel()
{
    if (reasoning() || m_settings.effort == QLatin1String("auto"))
        return false;
    m_settings.effort = QStringLiteral("auto");
    return true;
}

// Цифры для подсказки пилюли уровня. Заодно видно, что окно модели может
// урезать обещанный бюджет: «1024 / 4096 / 4096 ток.» на маленьком окне.
QString ChatController::effortBudgetText() const
{
    // Оценка контекста — один раз на подсказку: до правки contextTokens()
    // звался на каждый уровень, то есть три полные сборки запроса ради трёх
    // одинаковых чисел.
    const int used = contextTokens();
    QStringList parts;
    for (const QString &level :
         {QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high")}) {
        parts.append(QString::number(ContextBudget::fitAnswerTokens(
            AiSettings::effortTokensFor(level), m_contextWindow, used)));
    }
    return QStringLiteral("%1 ток.").arg(parts.join(QStringLiteral(" / ")));
}

void ChatController::setMode(const QString &mode)
{
    const QString value = AiSettings::normalizeMode(mode);
    if (value == m_settings.mode)
        return;
    m_settings.mode = value;
    // Ручная правка — это уже свой набор: пилюля пресета не должна больше
    // показывать имя набора, состав которого разошёлся с ним.
    m_settings.preset.clear();
    m_settings.save();
    emit settingsChanged();
    // Набор инструментов зависит от режима — вместе с ним меняется цена схемы.
    emit contextChanged();
}

void ChatController::setAccess(const QString &access)
{
    const QString value = AiSettings::normalizeAccess(access);
    if (value == m_settings.access)
        return;
    m_settings.access = value;
    m_settings.preset.clear();
    m_settings.save();
    emit settingsChanged();
    // Схема инструментов зависит и от доступа (write_file только при full).
    emit contextChanged();
}

void ChatController::setEffort(const QString &effort)
{
    const QString value = AiSettings::normalizeEffort(effort);
    if (value == m_settings.effort)
        return;
    m_settings.effort = value;
    m_settings.preset.clear();
    // Глубина едет двумя путями: параметром reasoning_effort, если сервер сам
    // объявил уровни (см. buildBody), и сменой модели на reasoning-вариант
    // провайдера — для тех, у кого глубина кодируется только id (у живого
    // DeepSeek оба id думают, и модель не меняется). Без такого id уровень
    // остаётся обещанием и пилюля в композере гаснет (см. reasoningAvailable).
    if (value != QLatin1String("auto") && !reasoning() &&
        m_settings.setReasoning(true, modelIds(), m_thinkingCaps)) {
        m_contextWindow = resolveContextWindow(m_settings.model, m_windowCaps);
        applyServerVision();
        emit modelChanged();
        emit contextChanged();
        setStatus(defaultStatus());
    }
    m_settings.save();
    emit settingsChanged();
}

// Флаг vision: сервер без поддержки картинок отвечает 400 на часть image_url,
// и по имени модели этого не видно (llava понимает, deepseek — нет). Пока
// флаг выключен, картинки в запрос не идут вовсе — см. contextImageParts.
// Поставлен руками — значит главнее сервера: см. applyServerVision.
void ChatController::setVision(bool on)
{
    if (on == m_settings.vision && m_settings.visionManual)
        return;
    m_settings.vision = on;
    m_settings.visionManual = true;
    m_settings.save();
    emit settingsChanged();
}

// Свой заголовок авторизации (TASKS.md, волна 3): шлюзы просят своё
// вместо Authorization: Bearer. Сохраняется сразу, как и ключ, но в отличие
// от ключа — без черновика: это не секрет, а имя заголовка и префикс.
// Ручная правка разъезжается с профилем — имя профиля снимается.
void ChatController::setAuthHeader(const QString &name)
{
    const QString trimmed = name.trimmed();
    if (trimmed == m_settings.authHeader)
        return;
    m_settings.authHeader = trimmed;
    syncProfileName();
    m_settings.save();
    emit settingsChanged();
}

void ChatController::setAuthPrefix(const QString &prefix)
{
    if (prefix == m_settings.authPrefix)
        return;
    m_settings.authPrefix = prefix;
    syncProfileName();
    m_settings.save();
    emit settingsChanged();
}

// Уведомления — такая же настройка, как пилюли: сохраняется сразу, чтобы
// выключатель пережил перезапуск (он же в окне настроек AI).
void ChatController::setNotify(bool on)
{
    if (on == m_settings.notify)
        return;
    m_settings.notify = on;
    m_settings.save();
    emit settingsChanged();
}

bool ChatController::visionKnown() const
{
    return m_modelCaps.contains(m_settings.model);
}

// Флаг vision из ответа /models: сервер сам сказал, понимает ли выбранная
// модель картинки (см. ModelCaps). Догадок по имени нет: если сервер молчит,
// флаг остаётся ручным. Ручной выбор человека сервер не перекрывает.
bool ChatController::applyServerVision()
{
    if (m_settings.visionManual || !visionKnown())
        return false;
    const bool images = m_modelCaps.value(m_settings.model);
    if (images == m_settings.vision)
        return false;
    m_settings.vision = images;
    m_settings.save();
    emit settingsChanged();
    qInfo("[INFO] VISION %s from /models", images ? "on" : "off");
    return true;
}

// Плотность ленты — состояние модели: от неё зависит, раскрыты ли карточки
// и размышления. «Подробная» раскрывает уже накопленное, не дожидаясь новых
// записей, поэтому по строкам идёт один dataChanged.
void ChatController::setDensity(const QString &density)
{
    const QString value = AiSettings::normalizeDensity(density);
    if (value == m_settings.density)
        return;
    m_settings.density = value;
    m_settings.preset.clear();
    m_settings.save();
    applyDensityToFeed(value);
    emit settingsChanged();
}

// Пилюля пресета: «свой набор» плюс сохранённые пресеты. Ключ — имя набора
// (пусто — свой), подсказка — состав строкой: по коду модели и уровня, что
// выберешь, не догадаться.
QVariantList ChatController::presetOptions() const
{
    QVariantList options;
    options.append(
        QVariantMap{{QStringLiteral("key"), QString()},
                    {QStringLiteral("title"), QStringLiteral("свой набор")},
                    {QStringLiteral("hint"), QStringLiteral("текущие значения пилюль")}});
    for (const AiSettings::Preset &preset : m_settings.presets) {
        options.append(QVariantMap{{QStringLiteral("key"), preset.name},
                                   {QStringLiteral("title"), preset.name},
                                   {QStringLiteral("hint"), preset.summary()}});
    }
    return options;
}

// Применить пресет. Не через сеттеры: они сбрасывают имя активного набора,
// а здесь набор и есть источник значений; кроме того, save() нужен один на
// всю смену режима, а не пять.
void ChatController::setPreset(const QString &name)
{
    const QString trimmed = name.trimmed();
    if (trimmed == m_settings.preset)
        return;
    if (trimmed.isEmpty()) {
        // «Свой набор»: состав остаётся как есть, снимается только имя.
        m_settings.preset.clear();
        m_settings.save();
        emit settingsChanged();
        return;
    }
    const AiSettings::Preset *preset = m_settings.presetByName(trimmed);
    if (!preset)
        return;

    const bool otherModel = !preset->model.isEmpty() && preset->model != m_settings.model;
    m_settings.mode = AiSettings::normalizeMode(preset->mode);
    m_settings.access = AiSettings::normalizeAccess(preset->access);
    m_settings.effort = AiSettings::normalizeEffort(preset->effort);
    m_settings.density = AiSettings::normalizeDensity(preset->density);
    if (otherModel) {
        m_settings.model = preset->model;
        // Та же логика, что у ручного выбора: быстрая модель запоминается как
        // та, в которую вернёт снятие уровня размышлений.
        if (!reasoning())
            m_settings.prevModel = m_settings.model;
        normalizeEffortForModel();
    }
    m_settings.preset = trimmed;
    m_settings.save();

    if (otherModel) {
        // У другой модели другое окно — порог сжатия считается от него.
        m_contextWindow = resolveContextWindow(m_settings.model, m_windowCaps);
        applyServerVision();
        emit modelChanged();
    }
    applyDensityToFeed(m_settings.density);
    emit contextChanged();
    emit settingsChanged();
    setStatus(defaultStatus());
}

// «Сохранить набор»: текущие пилюли под именем. Перезапись по имени — пресет
// должен обновляться, а не копиться одинаковыми именами (иначе в меню два
// «агента» и не отличить, какой свежий).
void ChatController::savePreset(const QString &name)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return;
    AiSettings::Preset preset;
    preset.name = trimmed;
    preset.mode = m_settings.mode;
    preset.access = m_settings.access;
    preset.model = m_settings.model;
    preset.effort = m_settings.effort;
    preset.density = m_settings.density;

    bool replaced = false;
    for (AiSettings::Preset &item : m_settings.presets) {
        if (item.name.compare(trimmed, Qt::CaseInsensitive) == 0) {
            item = preset;
            replaced = true;
            break;
        }
    }
    if (!replaced)
        m_settings.presets.append(preset);
    m_settings.preset = trimmed;
    m_settings.save();
    emit settingsChanged();
}

bool ChatController::removePreset(const QString &name)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return false;
    bool removed = false;
    for (int i = m_settings.presets.size() - 1; i >= 0; --i) {
        if (m_settings.presets.at(i).name.compare(trimmed, Qt::CaseInsensitive) == 0) {
            m_settings.presets.removeAt(i);
            removed = true;
        }
    }
    if (!removed)
        return false;
    // Выбранный набор исчез — значения остались у человека в руках, имя снимаем.
    if (m_settings.preset.compare(trimmed, Qt::CaseInsensitive) == 0)
        m_settings.preset.clear();
    m_settings.save();
    emit settingsChanged();
    return true;
}

// Меню профилей: «свои настройки» плюс сохранённые. Подсказка — хост и модель:
// по имени профиля не видно, куда он ведёт, а ключ в подсказку не идёт никогда
// (её видно и на скриншоте, и в журнале).
QVariantList ChatController::profileOptions() const
{
    QVariantList options;
    options.append(
        QVariantMap{{QStringLiteral("key"), QString()},
                    {QStringLiteral("title"), QStringLiteral("свои настройки")},
                    {QStringLiteral("hint"), QStringLiteral("текущие ключ, база и модель")}});
    for (const AiSettings::Profile &profile : m_settings.profiles) {
        options.append(QVariantMap{{QStringLiteral("key"), profile.name},
                                   {QStringLiteral("title"), profile.name},
                                   {QStringLiteral("hint"), profile.summary()}});
    }
    return options;
}

// Переключение профиля — это смена сервера, а не только модели: кроме ключа,
// базы и модели сбрасывается всё, что от этого сервера узнали (/models: id,
// окна, модальности). Иначе пилюля уровня считала бы окно чужой модели.
// Не через applySettings: тот пишет ещё и лимиты ответа, а они — про человека,
// а не про сервер, и save() нужен один на всю смену.
void ChatController::setProfile(const QString &name)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        // «Свои настройки»: сервер остаётся тот же, снимается только имя.
        if (m_settings.profile.isEmpty())
            return;
        m_settings.profile.clear();
        m_settings.save();
        emit settingsChanged();
        return;
    }
    const AiSettings::Profile *profile = m_settings.profileByName(trimmed);
    if (!profile || profile->name == m_settings.profile)
        return;
    // Идёт ход (или висит вопрос): tool_call из ответа одного сервера другому
    // не отправить — у него свои id вызовов, и шаг упадёт на 400. Честнее
    // отказать словами, чем сломать ход.
    if (busy() || promptPending()) {
        setSettingsNote(QStringLiteral("идёт ход — профиль не переключён: "
                                       "смените его после ответа"));
        return;
    }

    // База профиля проверяется тем же normalizeBaseUrl: старый ai.ini мог
    // хранить http на удалённый хост, а такой адрес больше не принимается.
    // Отказ — всему переключению: иначе ключ этого профиля ушёл бы на
    // прежнюю базу, а это ровно та утечка, от которой защищаемся.
    const QString profileBase = AiSettings::normalizeBaseUrl(profile->baseUrl);
    if (!profile->baseUrl.trimmed().isEmpty() && profileBase.isEmpty()) {
        setSettingsNote(baseRefusedNote(profile->baseUrl));
        return;
    }

    const QString previousModel = m_settings.model;
    m_settings.apiKey = profile->apiKey;
    m_settings.baseUrl = profileBase;
    m_settings.model = profile->model;
    // Заголовок авторизации — часть того же «куда идти»: у шлюза и у прямого
    // сервера он разный, и переключение профиля должно менять его вместе с ключом.
    m_settings.authHeader = profile->authHeader;
    m_settings.authPrefix = profile->authPrefix;
    m_settings.profile = profile->name;
    // Профиль сменил модель — пресет хода (он тоже про модель) больше не про
    // эти настройки: имя снимаем, значения остаются.
    if (m_settings.model != previousModel)
        m_settings.preset.clear();
    // Быстрая модель запоминается как та, в которую вернёт снятие уровня
    // размышлений (та же логика, что у ручного выбора).
    if (!reasoning())
        m_settings.prevModel = m_settings.model;
    const bool effortReset = normalizeEffortForModel();
    m_settings.save();

    // Другой сервер — другие модели, окна и модальности: старые ответы /models
    // к нему не относятся.
    m_availableModels.clear();
    m_modelCaps.clear();
    m_thinkingCaps.clear();
    m_effortCaps.clear();
    m_windowCaps.clear();
    m_contextWindow = resolveContextWindow(m_settings.model, m_windowCaps);

    emit availableModelsChanged();
    applyServerVision();
    emit modelChanged();
    emit contextChanged();
    emit settingsChanged();
    setStatus(defaultStatus());
    // Запрос /models нового сервера — тихий: список моделей и окно нужны чату,
    // а не отчёту о связи. В настройках «Проверить» сходит отдельно и скажет
    // словами.
    refreshModelCaps();
    // Смена сервера — тоже смена настроек: сброшенный уровень и открытый http
    // должны быть сказаны, как и в applySettings. Иначе быстрый профиль
    // молча гасил «Высокую», а ключ уходил по проводу без слова.
    QString note = QStringLiteral("профиль «%1»: %2").arg(profile->name, profile->summary());
    if (effortReset)
        note += QLatin1Char('\n') + effortResetNote();
    setSettingsNote(note);
}

// «Сохранить профиль»: текущие ключ, база и модель под именем. Перезапись по
// имени — профиль должен обновляться, а не копиться одинаковыми пунктами.
void ChatController::saveProfile(const QString &name)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return;
    AiSettings::Profile profile;
    profile.name = trimmed;
    profile.baseUrl = AiSettings::normalizeBaseUrl(m_settings.baseUrl);
    profile.apiKey = m_settings.apiKey;
    profile.model = m_settings.model;
    profile.authHeader = m_settings.authHeader;
    profile.authPrefix = m_settings.authPrefix;

    bool replaced = false;
    for (AiSettings::Profile &item : m_settings.profiles) {
        if (item.name.compare(trimmed, Qt::CaseInsensitive) == 0) {
            // Имя берём из первого сохранения: «DeepSeek» не должен стать
            // «deepseek» только потому, что его набрали с другой раскладкой.
            profile.name = item.name;
            item = profile;
            replaced = true;
            break;
        }
    }
    if (!replaced)
        m_settings.profiles.append(profile);
    m_settings.profile = profile.name;
    m_settings.save();
    emit settingsChanged();
}

bool ChatController::removeProfile(const QString &name)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return false;
    bool removed = false;
    for (int i = m_settings.profiles.size() - 1; i >= 0; --i) {
        if (m_settings.profiles.at(i).name.compare(trimmed, Qt::CaseInsensitive) == 0) {
            m_settings.profiles.removeAt(i);
            removed = true;
        }
    }
    if (!removed)
        return false;
    // Удалённый профиль был активным — ключ, база и модель остаются у человека
    // в руках, снимается только имя.
    if (m_settings.profile.compare(trimmed, Qt::CaseInsensitive) == 0)
        m_settings.profile.clear();
    m_settings.save();
    emit settingsChanged();
    return true;
}

// Ручная правка ключа, базы или модели разъезжается с выбранным профилем: имя
// снимается, а подпись перестаёт обещать не тот сервер.
void ChatController::syncProfileName()
{
    const AiSettings::Profile *active = m_settings.profileByName(m_settings.profile);
    if (!active)
        return;
    if (active->baseUrl == AiSettings::normalizeBaseUrl(m_settings.baseUrl) &&
        active->apiKey == m_settings.apiKey && active->model == m_settings.model &&
        active->authHeader == m_settings.authHeader && active->authPrefix == m_settings.authPrefix)
        return;
    m_settings.profile.clear();
}

void ChatController::toggleTool(int row)
{
    if (row < 0 || row >= m_messages.size())
        return;
    Message &message = m_messages[row];
    if (message.kind != QLatin1String("tool"))
        return;
    message.toolExpanded = !message.toolExpanded;
    const QModelIndex changed = index(row);
    emit dataChanged(changed, changed, {ToolExpandedRole});
}

void ChatController::toggleThinking(int row)
{
    if (row < 0 || row >= m_messages.size())
        return;
    Message &message = m_messages[row];
    if (message.thinking.isEmpty())
        return;
    message.thinkingExpanded = !message.thinkingExpanded;
    const QModelIndex changed = index(row);
    emit dataChanged(changed, changed, {ThinkingExpandedRole});
}

void ChatController::applySettings(const QString &apiKey, const QString &baseUrl,
                                   const QString &model, int maxTokens, double temperature)
{
    // Адрес из шторки: http на удалённый хост не принимается — ключ уходит в
    // каждом запросе, а в чужой сети его видно. Отказ — всей кучке: применить
    // ключ и модель, оставив старую базу, значит отправить новый ключ на
    // старый сервер. Ничего не меняем, объясняем словами.
    const QString requestedBase = baseUrl.trimmed();
    const QString base = AiSettings::normalizeBaseUrl(requestedBase);
    if (!requestedBase.isEmpty() && base.isEmpty()) {
        setSettingsNote(baseRefusedNote(requestedBase));
        return;
    }

    // Модель из шторки могла разойтись с сохранённым набором — тогда пресет
    // больше не про эти настройки: имя снимается, значения остаются.
    const bool otherModel = model.trimmed() != m_settings.model;
    m_settings.apiKey = apiKey.trimmed();
    m_settings.baseUrl = base;
    m_settings.model = model.trimmed();
    // Правка ключа, базы или модели руками — уже не выбранный профиль.
    syncProfileName();
    m_settings.maxTokens = maxTokens;
    m_settings.temperature = temperature;
    if (otherModel)
        m_settings.preset.clear();
    // Настройки приходят из шторки одной кучей: если там выбрана быстрая
    // модель, уровень размышлений от прежней не переносится — и об этом
    // говорим словами, а не молчим (ниже — в settingsNote).
    const bool effortReset = normalizeEffortForModel();
    m_settings.save();
    m_contextWindow = resolveContextWindow(m_settings.model, m_windowCaps);

    emit modelChanged();
    emit settingsChanged();
    emit contextChanged();
    setStatus(defaultStatus());
    QString note = effortReset ? effortResetNote()
                               : (m_settings.isCustomBase() || !m_settings.apiKey.isEmpty()
                                      ? QStringLiteral("сохранено в %1").arg(AiSettings::filePath())
                                      : QStringLiteral("ключ пуст: чат будет просить настройки"));
    setSettingsNote(note);
}

void ChatController::testConnection()
{
    probeModels(false);
}

void ChatController::refreshModelCaps()
{
    // Без ключа (и без своей базы) запрос заведомо 401 — как у refreshBalance.
    if (m_settings.apiKey.isEmpty() && !m_settings.isCustomBase())
        return;
    probeModels(true);
}

// Тихая проверка при старте: нужен только ответ (id, глубины, окно, модальности),
// а не слова о связи. Заметку в настройках такой запрос не трогает: человек её
// не просил, а сбой покажет первый же ответ чата.
void ChatController::probeModels(bool silent)
{
    if (m_probe) {
        m_probe->abort();
        m_probe = nullptr;
    }
    m_probeSilent = silent;

    const QString base = m_settings.baseUrl;
    QNetworkRequest request{QUrl(base + QStringLiteral("/models"))};
    if (!m_settings.apiKey.isEmpty())
        request.setRawHeader(m_settings.authHeaderName(), m_settings.authHeaderValue());
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("chui_iDE"));

    if (!silent)
        setSettingsNote(QStringLiteral("проверяю %1/models…").arg(base));
    QNetworkReply *reply = m_network->get(request);
    m_probe = reply;
    // Ответ устаревшего запроса (его прервали новым) игнорируем: у aborted-реплая
    // устройство уже закрыто, readAll() дал бы «device not open».
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        if (reply != m_probe) {
            reply->deleteLater();
            return;
        }
        handleProbe(reply);
    });
}

void ChatController::handleProbe(QNetworkReply *reply)
{
    if (!reply)
        return;
    reply->deleteLater();
    if (reply == m_probe)
        m_probe = nullptr;

    if (!reply->isReadable())
        return;
    const QByteArray payload = reply->readAll();
    if (reply->error() != QNetworkReply::NoError) {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        qInfo("[INFO] CAPS fail status=%d %s", status, qUtf8Printable(reply->errorString()));
        if (!m_probeSilent)
            setSettingsNote(
                QStringLiteral("нет связи: %1%2")
                    .arg(status > 0 ? statusHint(status) + ": " : QString(), reply->errorString()));
        return;
    }

    const QJsonObject root = QJsonDocument::fromJson(payload).object();
    const QJsonArray models = root.value(QStringLiteral("data")).toArray();
    QStringList ids;
    for (const QJsonValue &value : models)
        ids.append(value.toObject().value(QStringLiteral("id")).toString());

    if (ids.isEmpty()) {
        if (!m_probeSilent)
            setSettingsNote(QStringLiteral("сервер ответил, но моделей в ответе нет"));
        return;
    }

    // Список от сервера — источник правды для выпадушки в настройках:
    // id моделей меняются, хардкодить их не надо.
    ids.sort();
    const bool idsChanged = ids != m_availableModels;
    if (idsChanged)
        m_availableModels = ids;

    // Возможности моделей: часть серверов сообщает их прямо в /models
    // (OpenRouter — architecture.input_modalities и supported_parameters,
    // обёртки llama.cpp/vLLM/Ollama — capabilities). Молчание сервера остаётся
    // молчанием: флаг vision тогда ручной, а «думает» решает имя.
    m_modelCaps = ModelCaps::visionModels(root);
    const bool visionApplied = applyServerVision();
    // Признак «думает» берётся из того же ответа (см. isReasoningModel): от него
    // зависят пилюля уровня и смена модели, поэтому об изменении сообщаем тем же
    // сигналом, что и о списке моделей.
    const QHash<QString, bool> thinkingCaps = ModelCaps::thinkingModels(root);
    const bool capsChanged = thinkingCaps != m_thinkingCaps;
    m_thinkingCaps = thinkingCaps;
    // Уровни глубины и окно контекста — из того же ответа. Без первых уровень
    // размышлений подменялся потолком max_tokens (глубину он не задаёт), без
    // второго окно бралось из таблицы (живой deepseek: 128000 в таблице против
    // 1048576 в ответе сервера).
    m_effortCaps = ModelCaps::effortLevels(root);
    m_windowCaps = ModelCaps::contextWindows(root);
    const int window = resolveContextWindow(m_settings.model, m_windowCaps);
    if (window != m_contextWindow) {
        m_contextWindow = window;
        emit contextChanged();
    }
    if (idsChanged || capsChanged)
        emit availableModelsChanged();

    // Цифры для живого лога: что сервер сказал о моделях (глубина, окно).
    // Без этого тихий запрос при старте был бы неотличим от «ничего не пришло».
    qInfo("[INFO] CAPS model=%s effort=%s window=%d", qUtf8Printable(m_settings.model),
          qUtf8Printable(m_effortCaps.value(m_settings.model).isEmpty()
                             ? QStringLiteral("-")
                             : m_effortCaps.value(m_settings.model).join(QLatin1Char('/'))),
          m_windowCaps.value(m_settings.model));
    if (m_probeSilent)
        return;

    QString note = ids.contains(m_settings.model)
                       ? QStringLiteral("связь есть: %1").arg(ids.join(QStringLiteral(", ")))
                       : QStringLiteral("ключ живой, но модели %1 в списке нет: %2")
                             .arg(m_settings.model, ids.join(QStringLiteral(", ")));
    if (visionKnown()) {
        note += m_settings.vision ? QStringLiteral(" · сервер сообщает: %1 понимает изображения")
                                        .arg(m_settings.model)
                                  : QStringLiteral(" · сервер сообщает: %1 не понимает изображения")
                                        .arg(m_settings.model);
        if (visionApplied)
            note += QStringLiteral(" (флаг «понимает изображения» выставлен сам)");
    }
    if (m_thinkingCaps.contains(m_settings.model)) {
        note += m_thinkingCaps.value(m_settings.model)
                    ? QStringLiteral(" · сервер сообщает: %1 думает").arg(m_settings.model)
                    : QStringLiteral(" · сервер сообщает: %1 не думает").arg(m_settings.model);
    }
    // Уровни глубины и окно — словами: иначе «Высокая» на сервере, который
    // глубину не объявил, обещает то, чего не шлёт (только потолок).
    if (!m_effortCaps.value(m_settings.model).isEmpty())
        note += QStringLiteral(" · глубина: %1")
                    .arg(m_effortCaps.value(m_settings.model).join(QLatin1Char('/')));
    if (m_windowCaps.contains(m_settings.model))
        note += QStringLiteral(" · окно: %1 ток.").arg(m_windowCaps.value(m_settings.model));
    setSettingsNote(note);
}

void ChatController::setSettingsNote(const QString &note)
{
    if (note == m_settingsNote)
        return;
    m_settingsNote = note;
    emit settingsNoteChanged();
}

// Остаток на счёте. Ставки за токены не считаются: провайдер знает свой счёт
// точнее любой арифметики по usage, а у локальных баз цена всё равно нулевая.
void ChatController::refreshBalance()
{
    if (m_balanceReply) {
        m_balanceReply->abort();
        m_balanceReply = nullptr;
    }

    const QString base = m_settings.baseUrl;
    const bool keyless = m_settings.apiKey.isEmpty();
    if (keyless && !m_settings.isCustomBase()) {
        // Без ключа запрос заведомо 401: подсказка полезнее, чем ошибка сети.
        m_balanceBusy = false;
        m_balanceNote = QStringLiteral("ключ не задан: остаток спросить не у кого");
        emit balanceChanged();
        return;
    }

    QNetworkRequest request{QUrl(base + QStringLiteral("/user/balance"))};
    if (!keyless)
        request.setRawHeader(m_settings.authHeaderName(), m_settings.authHeaderValue());
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("chui_iDE"));

    QNetworkReply *reply = m_network->get(request);
    m_balanceReply = reply;
    m_balanceBusy = true;
    m_balanceNote = QStringLiteral("спрашиваю %1/user/balance…").arg(base);
    emit balanceChanged();

    // Устаревший ответ (его прервали новым запросом) игнорируется: у aborted-
    // реплая устройство закрыто, а его число всё равно уже неактуально.
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        if (reply != m_balanceReply) {
            reply->deleteLater();
            return;
        }
        handleBalance(reply);
    });
}

void ChatController::handleBalance(QNetworkReply *reply)
{
    if (!reply)
        return;
    reply->deleteLater();
    if (reply == m_balanceReply)
        m_balanceReply = nullptr;
    m_balanceBusy = false;

    if (!reply->isReadable()) {
        emit balanceChanged();
        return;
    }
    const QByteArray payload = reply->readAll();
    if (reply->error() != QNetworkReply::NoError) {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 404) {
            // Штатный случай для Ollama/llama.cpp/OpenAI: такого запроса у них нет.
            m_balanceNote = QStringLiteral("сервер не отдаёт остаток: /user/balance "
                                           "есть у DeepSeek, у остальных — нет");
        } else if (status == 401 || status == 403) {
            // Ключ живой, но счёта не видит: часть прокси пускает к чату и
            // закрывает служебные ручки — это не повод менять ключ.
            m_balanceNote =
                QStringLiteral("остаток закрыт: %1 — %2").arg(status).arg(reply->errorString());
        } else {
            m_balanceNote =
                QStringLiteral("нет связи: %1%2")
                    .arg(status > 0 ? statusHint(status) + ": " : QString(), reply->errorString());
        }
        // Прежний остаток остаётся на месте: он был верен на момент ответа,
        // а пояснение выше говорит, почему он не обновился.
        emit balanceChanged();
        return;
    }

    const AiBalance::Info info = AiBalance::parse(QJsonDocument::fromJson(payload).object());
    if (info.isEmpty()) {
        m_balanceNote = QStringLiteral("сервер ответил, но остатка в ответе нет");
        emit balanceChanged();
        return;
    }

    m_balance = info;
    // is_available = false уже сказано в самой строке остатка (AiBalance::format).
    m_balanceNote.clear();
    emit balanceChanged();
}

void ChatController::setBusy(bool busy)
{
    if (m_busy == busy)
        return;
    m_busy = busy;
    emit busyChanged();
    // Отложенный вопрос уходит по концу хода, а не в этом же стеке: вызывающий
    // (cancel, конец хода) ещё дочищает состояние хода после setBusy(false),
    // и новый ход из середины чужой чистки испортил бы ленту.
    if (!busy && !m_queued.isEmpty())
        QTimer::singleShot(0, this, &ChatController::flushQueued);
}

void ChatController::setStatus(const QString &status)
{
    if (m_statusText == status)
        return;
    m_statusText = status;
    emit statusTextChanged();
}

// Ставится в тех же местах, что и busy: отправка запроса — «думает»,
// запуск вызова — «инструмент», финальный ответ — «ответ», конец хода — idle.
// Значение строкой, как и пилюли композера: QML только сравнивает и рисует.
void ChatController::setTurnPhase(const QString &phase)
{
    if (m_turnPhase == phase)
        return;
    m_turnPhase = phase;
    emit turnPhaseChanged();
}

void ChatController::setProjectRoot(const QString &root)
{
    // Пустая строка — проекта нет: инструменты агента в этом случае не предлагаем.
    const QString clean = root.trimmed().isEmpty() ? QString() : QDir(root).absolutePath();
    if (clean == m_projectRoot)
        return;
    // Индекс search_text привязан к корню: без сброса новый проект искался бы
    // по путям старого.
    ProjectIndex::invalidate(m_projectRoot);
    m_projectRoot = clean;
    // Свежесть полнотекстового индекса search_text держат события файловой
    // системы: контроллер живёт в UI-потоке с циклом событий, а инвалидация
    // после записи и run_command остаётся вторым путём.
    if (!m_projectRoot.isEmpty())
        ProjectIndex::attachWatcher();
    emit projectRootChanged();
    // Без проекта инструментов нет — цена схемы в бюджете меняется.
    emit contextChanged();
}

bool ChatController::toolsEnabled() const
{
    return m_settings.mode == QLatin1String("agent") && !m_projectRoot.isEmpty() &&
           QFileInfo(m_projectRoot).isDir();
}

// Схема инструментов: имена, аргументы и правила живут в ToolSchema (там же
// замер их цены в токенах), контроллер только решает, когда их давать.
QJsonArray ChatController::toolsSchema() const
{
    // Род задачи — команда композера на этот ход (/explain, /review, /plan,
    // /tests): подмножество схемы вместо всех инструментов, потому что цена
    // схемы платится на каждом шаге цикла. Без команды — вся схема.
    // Выключенное человеком уходит из схемы навсегда: галочки — в настройках AI.
    return ToolSchema::definitions(m_settings.access, m_commandHint, m_settings.disabledTools);
}
