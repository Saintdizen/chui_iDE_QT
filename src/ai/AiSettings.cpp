#include "ai/AiSettings.h"

#include "app/SettingsFile.h"

#include <QDebug>
#include <QFile>
#include <QSettings>
#include <QStringList>
#include <QUrl>

#ifndef Q_OS_WIN
#include <sys/stat.h>
#endif

namespace {

// Файл с ключом API — только для владельца. На Windows права закрывает сам
// профиль пользователя, там этот вызов ничего не делает.
void closeFromOthers(const QString &path)
{
#ifndef Q_OS_WIN
    ::chmod(QFile::encodeName(path).constData(), S_IRUSR | S_IWUSR);
#else
    Q_UNUSED(path);
#endif
}

// Адрес базы уходит в сеть вместе с ключом API, поэтому только https.
// Исключение — http на loopback: локальный Ollama и подобные серверы
// ключа наружу не несут, а сертификата у них нет.
bool isLocalBaseHost(const QString &host)
{
    const QString h = host.toLower();
    return h == QLatin1String("localhost") || h == QLatin1String("127.0.0.1") ||
           h == QLatin1String("::1");
}

// Форма адреса: без пробелов по краям и хвостовой косой черты. Профили
// хранят форму как есть — даже отвергнутый адрес человек должен видеть в
// списке и править руками, а не искать, куда он делся.
QString shapeBaseUrl(const QString &value)
{
    QString base = value.trimmed();
    while (base.endsWith(QLatin1Char('/')))
        base.chop(1);
    return base;
}

// Пускать ли по этому адресу ключ API: https — да, http — только на свой
// же компьютер (localhost/127.0.0.1/::1).
bool allowedBaseUrl(const QString &base)
{
    const QUrl url(base);
    if (!url.isValid() || url.host().isEmpty())
        return false;
    const QString scheme = url.scheme().toLower();
    if (scheme == QLatin1String("https"))
        return true;
    return scheme == QLatin1String("http") && isLocalBaseHost(url.host());
}

} // namespace

QString AiSettings::filePath()
{
    // CHUI_AI_INI — отдельный файл настроек: смоук-тесты и портативный запуск
    // не должны трогать боевой ~/.config/.../ai.ini.
    return SettingsFile::path("CHUI_AI_INI", QStringLiteral("ai.ini"));
}

AiSettings AiSettings::load()
{
    AiSettings settings = fromEnvironment();

    const QString path = filePath();
    if (!QFile::exists(path))
        return settings;

    QSettings ini(path, QSettings::IniFormat);
    ini.beginGroup(QStringLiteral("ai"));
    const QString key = ini.value(QStringLiteral("apiKey")).toString();
    const QString base = ini.value(QStringLiteral("baseUrl")).toString();
    const QString model = ini.value(QStringLiteral("model")).toString();

    if (!key.isEmpty())
        settings.apiKey = key;
    if (!base.isEmpty())
        settings.baseUrl = base;
    if (!model.isEmpty())
        settings.model = model;
    if (ini.contains(QStringLiteral("maxTokens")))
        settings.maxTokens = ini.value(QStringLiteral("maxTokens")).toInt();
    if (ini.contains(QStringLiteral("temperature")))
        settings.temperature = ini.value(QStringLiteral("temperature")).toDouble();
    settings.mode = normalizeMode(ini.value(QStringLiteral("mode")).toString());
    settings.access = normalizeAccess(ini.value(QStringLiteral("access")).toString());
    settings.effort = normalizeEffort(ini.value(QStringLiteral("effort")).toString());
    settings.density = normalizeDensity(ini.value(QStringLiteral("density")).toString());
    settings.stepGrouping =
        normalizeStepGrouping(ini.value(QStringLiteral("stepGrouping")).toString());
    if (ini.contains(QStringLiteral("vision")))
        settings.vision = ini.value(QStringLiteral("vision")).toBool();
    // Ключа visionManual в старых файлах нет. Считать любое сохранённое
    // значение ручным нельзя: save() писал vision всегда, и подстановка из
    // /models оказалась бы выключена у всех навсегда. По умолчанию false.
    settings.visionManual = ini.value(QStringLiteral("visionManual")).toBool();
    // Прежняя модель до включения размышлений: без неё «снял уровень» уводит
    // в первый не-reasoning id списка (см. setReasoning).
    settings.prevModel = ini.value(QStringLiteral("prevModel")).toString();
    // Ключа notify в старых файлах нет — тогда уведомления включены: молчащий
    // по умолчанию сигнал никто бы и не нашёл в настройках.
    if (ini.contains(QStringLiteral("notify")))
        settings.notify = ini.value(QStringLiteral("notify")).toBool();
    // Свой заголовок авторизации. Ключей этих в старых файлах нет: пустое имя —
    // Authorization, префикс — «Bearer ». Префикс читается только когда ключ есть
    // в файле: пустая строка — это «без префикса», а не «не задано».
    settings.authHeader = ini.value(QStringLiteral("authHeader")).toString().trimmed();
    if (ini.contains(QStringLiteral("authPrefix")))
        settings.authPrefix = ini.value(QStringLiteral("authPrefix")).toString();
    // Выключенные инструменты: пустой ключ — включены все.
    settings.disabledTools = ini.value(QStringLiteral("disabledTools")).toStringList();
    // Пресеты хода — массив внутри той же группы: QSettings сам пишет индексы,
    // а строка «mode|access|model|…» разбиралась бы вручную и ломалась бы на
    // имени модели с чертой.
    const int presetCount = ini.beginReadArray(QStringLiteral("presets"));
    for (int i = 0; i < presetCount; ++i) {
        ini.setArrayIndex(i);
        Preset item;
        item.name = ini.value(QStringLiteral("name")).toString().trimmed();
        if (item.name.isEmpty())
            continue;
        item.mode = normalizeMode(ini.value(QStringLiteral("mode")).toString());
        item.access = normalizeAccess(ini.value(QStringLiteral("access")).toString());
        item.model = ini.value(QStringLiteral("model")).toString();
        item.effort = normalizeEffort(ini.value(QStringLiteral("effort")).toString());
        item.density = normalizeDensity(ini.value(QStringLiteral("density")).toString());
        settings.presets.append(item);
    }
    ini.endArray();
    // Имя выбранного пресета: если такого больше нет, набор считается своим.
    const QString active = ini.value(QStringLiteral("preset")).toString();
    settings.preset = settings.presetByName(active) ? active : QString();
    // Профили провайдеров — второй массив той же группы: имя, база, ключ и
    // модель. Ключ лежит рядом с обычным ключом в том же файле, то есть права
    // остаются те же (0600, только владелец).
    const int profileCount = ini.beginReadArray(QStringLiteral("profiles"));
    for (int i = 0; i < profileCount; ++i) {
        ini.setArrayIndex(i);
        Profile item;
        item.name = ini.value(QStringLiteral("name")).toString().trimmed();
        if (item.name.isEmpty())
            continue;
        item.baseUrl = shapeBaseUrl(ini.value(QStringLiteral("baseUrl")).toString());
        item.apiKey = ini.value(QStringLiteral("apiKey")).toString();
        item.model = ini.value(QStringLiteral("model")).toString().trimmed();
        item.authHeader = ini.value(QStringLiteral("authHeader")).toString().trimmed();
        if (ini.contains(QStringLiteral("authPrefix")))
            item.authPrefix = ini.value(QStringLiteral("authPrefix")).toString();
        // Признаки модели (TASKS.md, P6). Старый файл их не знает — остаются
        // умолчания: потолки не объявлены, инструменты разрешены.
        if (ini.contains(QStringLiteral("vision"))) {
            item.vision = ini.value(QStringLiteral("vision")).toBool();
            item.visionManual = ini.value(QStringLiteral("visionManual")).toBool();
        }
        if (ini.contains(QStringLiteral("tools")))
            item.tools = ini.value(QStringLiteral("tools")).toBool();
        item.maxInput = qMax(0, ini.value(QStringLiteral("maxInput")).toInt());
        item.maxOutput = qMax(0, ini.value(QStringLiteral("maxOutput")).toInt());
        settings.profiles.append(item);
    }
    ini.endArray();
    // Имя выбранного профиля читаем внутри группы: после endGroup это был бы
    // уже корневой ключ файла, а не «ai/profile».
    const QString activeProfile = ini.value(QStringLiteral("profile")).toString();
    ini.endGroup();

    const QString rawBase = settings.baseUrl.trimmed();
    settings.baseUrl = normalizeBaseUrl(rawBase);
    if (settings.baseUrl.isEmpty() && !rawBase.isEmpty())
        settings.refusedBaseUrl = rawBase;
    // Имя выбранного профиля: если такого больше нет (файл правили руками),
    // настройки считаются своими — ключ с базой остаются как есть. Имя
    // снимается и тогда, когда ключ, база или модель разъехались с профилем:
    // иначе подпись обещала бы не то, куда идёт запрос.
    settings.profile.clear();
    if (const Profile *item = settings.profileByName(activeProfile)) {
        settings.profile = item->name;
        if (item->baseUrl != settings.baseUrl || item->apiKey != settings.apiKey ||
            item->model != settings.model || item->authHeader != settings.authHeader ||
            item->authPrefix != settings.authPrefix ||
            (item->visionManual && item->vision != settings.vision))
            settings.profile.clear();
    }
    return settings;
}

void AiSettings::save() const
{
    const QString path = filePath();
    // Отказ показать некому: ai.ini пишется фоном. Каталог всё равно нужен —
    // без него QSettings молча ничего не запишет.
    SettingsFile::prepareDirectory(path, nullptr);

    // Ключ доступа — секрет: чужим читать файл незачем. Права ставим и до, и
    // после записи: QSettings пишет новый файл по umask (миг, когда он 0644
    // с ключом внутри), а после sync() права надо вернуть, если файл
    // пересоздался. Существующий файл закрываем сразу — окна чтения нет вовсе.
    closeFromOthers(path);

    QSettings ini(path, QSettings::IniFormat);
    ini.beginGroup(QStringLiteral("ai"));
    ini.setValue(QStringLiteral("apiKey"), apiKey);
    // Хвостовая косая в адресе базы дала бы «//models»— нормализуем на записи,
    // чтобы ai.ini, правленый руками, читался так же, как записанный нами.
    ini.setValue(QStringLiteral("baseUrl"), normalizeBaseUrl(baseUrl));
    ini.setValue(QStringLiteral("model"), model);
    ini.setValue(QStringLiteral("maxTokens"), maxTokens);
    if (temperature >= 0)
        ini.setValue(QStringLiteral("temperature"), temperature);
    else
        ini.remove(QStringLiteral("temperature"));
    ini.setValue(QStringLiteral("mode"), normalizeMode(mode));
    ini.setValue(QStringLiteral("access"), normalizeAccess(access));
    ini.setValue(QStringLiteral("effort"), normalizeEffort(effort));
    ini.setValue(QStringLiteral("density"), normalizeDensity(density));
    ini.setValue(QStringLiteral("stepGrouping"), normalizeStepGrouping(stepGrouping));
    ini.setValue(QStringLiteral("vision"), vision);
    ini.setValue(QStringLiteral("visionManual"), visionManual);
    ini.setValue(QStringLiteral("prevModel"), prevModel);
    ini.setValue(QStringLiteral("notify"), notify);
    ini.setValue(QStringLiteral("authHeader"), authHeader);
    ini.setValue(QStringLiteral("authPrefix"), authPrefix);
    if (disabledTools.isEmpty())
        ini.remove(QStringLiteral("disabledTools"));
    else
        ini.setValue(QStringLiteral("disabledTools"), disabledTools);
    ini.remove(QStringLiteral("presets"));
    if (!presets.isEmpty()) {
        ini.beginWriteArray(QStringLiteral("presets"), int(presets.size()));
        for (int i = 0; i < presets.size(); ++i) {
            ini.setArrayIndex(i);
            ini.setValue(QStringLiteral("name"), presets.at(i).name);
            ini.setValue(QStringLiteral("mode"), normalizeMode(presets.at(i).mode));
            ini.setValue(QStringLiteral("access"), normalizeAccess(presets.at(i).access));
            ini.setValue(QStringLiteral("model"), presets.at(i).model);
            ini.setValue(QStringLiteral("effort"), normalizeEffort(presets.at(i).effort));
            ini.setValue(QStringLiteral("density"), normalizeDensity(presets.at(i).density));
        }
        ini.endArray();
    }
    ini.setValue(QStringLiteral("preset"), preset);
    // Профили провайдеров — тот же файл, те же права: ключ профиля — такой же
    // секрет, как и основной (closeFromOthers выше и ниже).
    ini.remove(QStringLiteral("profiles"));
    if (!profiles.isEmpty()) {
        ini.beginWriteArray(QStringLiteral("profiles"), int(profiles.size()));
        for (int i = 0; i < profiles.size(); ++i) {
            ini.setArrayIndex(i);
            ini.setValue(QStringLiteral("name"), profiles.at(i).name);
            ini.setValue(QStringLiteral("baseUrl"), profiles.at(i).baseUrl);
            ini.setValue(QStringLiteral("apiKey"), profiles.at(i).apiKey);
            ini.setValue(QStringLiteral("model"), profiles.at(i).model);
            ini.setValue(QStringLiteral("authHeader"), profiles.at(i).authHeader);
            ini.setValue(QStringLiteral("authPrefix"), profiles.at(i).authPrefix);
            ini.setValue(QStringLiteral("vision"), profiles.at(i).vision);
            ini.setValue(QStringLiteral("visionManual"), profiles.at(i).visionManual);
            ini.setValue(QStringLiteral("tools"), profiles.at(i).tools);
            ini.setValue(QStringLiteral("maxInput"), profiles.at(i).maxInput);
            ini.setValue(QStringLiteral("maxOutput"), profiles.at(i).maxOutput);
        }
        ini.endArray();
    }
    ini.setValue(QStringLiteral("profile"), profile);
    ini.endGroup();
    ini.sync();

    closeFromOthers(path);
}

AiSettings AiSettings::fromEnvironment()
{
    AiSettings settings;
    settings.apiKey = qEnvironmentVariable("DEEPSEEK_API_KEY");
    if (settings.apiKey.isEmpty())
        settings.apiKey = qEnvironmentVariable("CHUI_AI_API_KEY");
    if (settings.apiKey.isEmpty())
        settings.apiKey = qEnvironmentVariable("OPENAI_API_KEY");

    const QString envBase =
        qEnvironmentVariable("CHUI_AI_BASE_URL", QString::fromLatin1(kDefaultBaseUrl)).trimmed();
    settings.baseUrl = normalizeBaseUrl(envBase);
    if (settings.baseUrl.isEmpty() && !envBase.isEmpty())
        settings.refusedBaseUrl = envBase;

    settings.model = qEnvironmentVariable("CHUI_AI_MODEL", QString::fromLatin1(kChatModel));
    settings.maxTokens = qEnvironmentVariableIntValue("CHUI_AI_MAX_TOKENS");

    const QString temperature = qEnvironmentVariable("CHUI_AI_TEMPERATURE");
    if (!temperature.isEmpty())
        settings.temperature = temperature.toDouble();

    settings.mode = normalizeMode(qEnvironmentVariable("CHUI_AI_MODE"));
    settings.access = normalizeAccess(qEnvironmentVariable("CHUI_AI_ACCESS"));
    settings.effort = normalizeEffort(qEnvironmentVariable("CHUI_AI_EFFORT"));
    settings.density = normalizeDensity(qEnvironmentVariable("CHUI_AI_DENSITY"));

    // Свой заголовок из окружения: та же по смыслу подстановка, что и у ключа.
    settings.authHeader = qEnvironmentVariable("CHUI_AI_AUTH_HEADER").trimmed();
    if (qEnvironmentVariableIsSet("CHUI_AI_AUTH_PREFIX"))
        settings.authPrefix = qEnvironmentVariable("CHUI_AI_AUTH_PREFIX");

    const QString vision = qEnvironmentVariable("CHUI_AI_VISION").trimmed().toLower();
    if (!vision.isEmpty()) {
        settings.vision = vision == QLatin1String("1") || vision == QLatin1String("true") ||
                          vision == QLatin1String("yes") || vision == QLatin1String("on");
        // Окружение — явное указание человека: сервер его не перекрывает.
        settings.visionManual = true;
    }
    return settings;
}

QStringList AiSettings::knownModels()
{
    // Живой GET /models у api.deepseek.com отдаёт именно эти два id.
    // Список запасной: как только /models ответит, UI берёт его оттуда.
    return {QStringLiteral("deepseek-flash"), QStringLiteral("deepseek-v4-pro")};
}

bool AiSettings::isReasoningModel(const QString &name)
{
    // Единственное правило «модель думает» на проект: по нему решают шторка
    // настроек (QML спрашивает ChatController::isReasoningModel), пилюля
    // размышлений и смена id в setReasoning. Своих регулярок в QML быть не
    // должно: расходились на o3-mini — галочка включала, пилюля гасла.
    // Токены в id: reason*/think*, o-серия (o1, o3-mini), конец на -pro//pro
    // (deepseek-v4-pro) и -r1 (deepseek-r1); deepseek-flash — быстрая.
    const QString lower = name.trimmed().toLower();
    if (lower.isEmpty())
        return false;
    if (lower.contains(QLatin1String("reason")) || lower.contains(QLatin1String("think")))
        return true;
    if (lower.size() > 1 && lower.at(0) == QLatin1Char('o') && lower.at(1).isDigit())
        return true;
    if (lower.contains(QLatin1String("-r1")))
        return true;
    return lower.endsWith(QLatin1String("-pro")) || lower.endsWith(QLatin1String("/pro")) ||
           lower == QLatin1String("pro");
}

// Ответ /models главнее имени: сервер может сказать про модель явно
// (ModelCaps::thinkingModels). Имя — только запасной путь для тех серверов,
// которые в списке отдают одни id (DeepSeek, Ollama).
bool AiSettings::isReasoningModel(const QString &name, const QHash<QString, bool> &caps)
{
    const auto it = caps.constFind(name);
    if (it != caps.constEnd())
        return it.value();
    return isReasoningModel(name);
}

bool AiSettings::supportsReasoning(const QStringList &known)
{
    for (const QString &id : known) {
        if (isReasoningModel(id))
            return true;
    }
    return false;
}

bool AiSettings::supportsReasoning(const QStringList &known, const QHash<QString, bool> &caps)
{
    for (const QString &id : known) {
        if (isReasoningModel(id, caps))
            return true;
    }
    return false;
}

bool AiSettings::setReasoning(bool on, const QStringList &known, const QHash<QString, bool> &caps)
{
    // Уже в нужном режиме — проверка с той же поправкой на ответ сервера, иначе
    // «vendor-x-pro» по имени сошёл бы за думающую и модель не сменилась бы.
    if (on == reasoning(caps))
        return true;

    if (on) {
        // Включение: запоминаем модель, к которой человек вернётся, когда
        // уровень снимет (её же сохраняем в ai.ini — prevModel).
        if (!model.isEmpty() && !isReasoningModel(model, caps))
            prevModel = model;
    } else if (!prevModel.isEmpty() && !isReasoningModel(prevModel, caps) &&
               (known.isEmpty() || known.contains(prevModel))) {
        // Выключение — туда, откуда пришли, а не в первый не-reasoning id:
        // раньше здесь всегда оказывался deepseek-flash, даже если работали
        // на qwen2.5-coder:32b. Модель, которой у провайдера больше нет
        // (её нет в known), кандидатом не считается — иначе получили бы 400.
        model = prevModel;
        return true;
    }

    for (const QString &id : known) {
        if (isReasoningModel(id, caps) != on)
            continue;
        model = id;
        return true;
    }

    // Менять не на что: у провайдера нет модели с нужным режимом (ни по ответу
    // сервера, ни по имени).
    return false;
}

// Значения пилюль — канонические строки: неизвестное или пустое -> дефолт.
QString AiSettings::normalizeMode(const QString &value)
{
    const QString v = value.trimmed().toLower();
    if (v == QStringLiteral("agent") || v == QStringLiteral("plan"))
        return v;
    return QStringLiteral("ask");
}

QString AiSettings::normalizeAccess(const QString &value)
{
    const QString v = value.trimmed().toLower();
    // Три режима, а не два (TASKS.md, P2.6): «Полный» выполняет всё сразу,
    // «Спрашивать у каждого вызова» (confirm) объявляет те же инструменты, но
    // ждёт разрешения на каждый вызов, «Спрашивать» (ask) их не даёт вовсе.
    // Старые файлы знают только ask|full — их значение разбирается как есть.
    if (v == QStringLiteral("full") || v == QStringLiteral("confirm"))
        return v;
    return QStringLiteral("ask");
}

QString AiSettings::normalizeEffort(const QString &value)
{
    const QString v = value.trimmed().toLower();
    if (v == QStringLiteral("low") || v == QStringLiteral("medium") || v == QStringLiteral("high"))
        return v;
    return QStringLiteral("auto");
}

QString AiSettings::normalizeDensity(const QString &value)
{
    const QString v = value.trimmed().toLower();
    if (v == QStringLiteral("compact") || v == QStringLiteral("detailed"))
        return v;
    return QStringLiteral("balanced");
}

QString AiSettings::normalizeStepGrouping(const QString &value)
{
    const QString v = value.trimmed().toLower();
    if (v == QStringLiteral("withthinking") || v == QStringLiteral("always"))
        return v == QStringLiteral("always") ? QStringLiteral("always")
                                             : QStringLiteral("withThinking");
    return QStringLiteral("off");
}

// Уровень глубины в терминах сервера. Порядок уровней — тот, что живой
// DeepSeek называет в ответе на неверное значение параметра:
// none|minimal|low|medium|high|xhigh|ultra|max. Наш набор (low|medium|high)
// его подмножество, но лишние уровни в лестнице нужны: чужой сервер вправе
// объявить minimal или ultra, и тогда medium обязан стать ближайшим к нему.
QString AiSettings::effortParam(const QString &effort, const QStringList &supported)
{
    const QString level = normalizeEffort(effort);
    if (level == QLatin1String("auto") || supported.isEmpty())
        return QString();

    static const QStringList ladder = {"none", "minimal", "low",   "medium",
                                       "high", "xhigh",   "ultra", "max"};
    const int wanted = ladder.indexOf(level);
    if (wanted < 0)
        return QString();

    QString best;
    int bestDistance = -1;
    for (const QString &candidate : supported) {
        const int index = ladder.indexOf(candidate);
        if (index < 0)
            continue;
        const int distance = qAbs(index - wanted);
        // Равное расстояние — берём более глубокий уровень: обещать меньше
        // запрошенного (medium → low) значит врать про глубину.
        if (bestDistance < 0 || distance < bestDistance ||
            (distance == bestDistance && index > ladder.indexOf(best))) {
            best = candidate;
            bestDistance = distance;
        }
    }
    return best;
}

// Потолок ответа под выбранную глубину: глубина у части провайдеров едет ещё
// и параметром reasoning_effort, но и потолок остаётся — он ограничивает
// длину цепочки (живой deepseek-v4-pro на простом вопросе упёрся в него).
// auto — не навязывать ничего, берём maxTokens из конфига.
int AiSettings::effortTokensFor(const QString &effort)
{
    if (effort == QStringLiteral("low"))
        return 1024;
    if (effort == QStringLiteral("medium"))
        return 4096;
    if (effort == QStringLiteral("high"))
        return 8192;
    return 0;
}

int AiSettings::effortTokens() const
{
    return effortTokensFor(normalizeEffort(effort));
}

// Подпись пресета для меню и настроек: коды через «·». Человеческие названия
// (modeOptions, densityOptions) живут в QML — их дублировать здесь незачем.
QString AiSettings::Preset::summary() const
{
    QStringList parts{normalizeMode(mode), normalizeAccess(access)};
    if (!model.isEmpty())
        parts.append(model);
    parts.append(normalizeEffort(effort));
    parts.append(normalizeDensity(density));
    return parts.join(QStringLiteral(" · "));
}

const AiSettings::Preset *AiSettings::presetByName(const QString &name) const
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return nullptr;
    for (const Preset &item : presets) {
        if (item.name.compare(trimmed, Qt::CaseInsensitive) == 0)
            return &item;
    }
    return nullptr;
}

// Заголовок авторизации: имя и значение. Одна точка на все запросы: имя по
// умолчанию — Authorization, значение — префикс плюс ключ. Профили и окружение
// меняют то и другое одним местом, без отдельной развилки на каждый запрос.
QByteArray AiSettings::authHeaderName() const
{
    const QString name = authHeader.trimmed();
    return (name.isEmpty() ? QStringLiteral("Authorization") : name).toUtf8();
}

QByteArray AiSettings::authHeaderValue() const
{
    return (authPrefix + apiKey).toUtf8();
}

// Адрес базы без хвостовой косой черты и пробелов: «https://api.deepseek.com/»
// и «https://api.deepseek.com» — один сервер, а склеенный с ним «/models»
// у первого — уже другой путь. Заодно проверка схемы: ключ API уходит на этот
// адрес открытым текстом, поэтому http допустим только на loopback.
QString AiSettings::normalizeBaseUrl(const QString &value)
{
    const QString base = shapeBaseUrl(value);
    if (base.isEmpty())
        return base;
    if (!allowedBaseUrl(base)) {
        qWarning("baseUrl %s: нужен https (http — только для localhost)", qUtf8Printable(base));
        return QString();
    }
    return base;
}

// Хост профиля: только имя сервера, без схемы, порта и пути — по ним профили
// и различаются в меню. Ключ в подпись не попадает никогда: её видно и на
// скриншоте, и в журнале.
QString AiSettings::Profile::host() const
{
    // Форма, а не проверка схемы: отвергнутый адрес всё равно должен быть
    // виден в подписи — по нему человек и поймёт, что править в ai.ini.
    const QString base = shapeBaseUrl(baseUrl);
    const int scheme = base.indexOf(QStringLiteral("://"));
    const QString rest = scheme >= 0 ? base.mid(scheme + 3) : base;
    const int slash = rest.indexOf(QLatin1Char('/'));
    return slash >= 0 ? rest.left(slash) : rest;
}

QString AiSettings::Profile::summary() const
{
    QStringList parts;
    const QString where = host();
    if (!where.isEmpty())
        parts.append(where);
    if (!model.isEmpty())
        parts.append(model);
    // Объявленные признаки модели — коротко и только те, о которых профиль
    // сказал: «не объявлено» в подписи было бы шумом.
    if (vision)
        parts.append(QStringLiteral("картинки"));
    if (!tools)
        parts.append(QStringLiteral("без инструментов"));
    if (maxInput > 0)
        parts.append(QStringLiteral("вход %1K").arg(maxInput / 1000));
    if (maxOutput > 0)
        parts.append(QStringLiteral("выход %1K").arg(maxOutput / 1000));
    return parts.join(QStringLiteral(" · "));
}

int AiSettings::profileMaxInput() const
{
    const Profile *item = profileByName(profile);
    return item ? qMax(0, item->maxInput) : 0;
}

int AiSettings::profileMaxOutput() const
{
    const Profile *item = profileByName(profile);
    return item ? qMax(0, item->maxOutput) : 0;
}

bool AiSettings::profileAllowsTools() const
{
    const Profile *item = profileByName(profile);
    return item ? item->tools : true;
}

const AiSettings::Profile *AiSettings::profileByName(const QString &name) const
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return nullptr;
    for (const Profile &item : profiles) {
        if (item.name.compare(trimmed, Qt::CaseInsensitive) == 0)
            return &item;
    }
    return nullptr;
}
