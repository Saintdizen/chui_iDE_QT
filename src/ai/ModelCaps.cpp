#include "ai/ModelCaps.h"

#include <QJsonArray>
#include <QStringList>

#include <initializer_list>

namespace {

// Есть ли в перечислении возможностей один из токенов. Пустой массив (или его
// отсутствие) — молчание сервера, а не «не умеет»: вызывающий сам решает, что
// считать ответом, и выставляет known только на непустом списке.
bool listed(const QJsonArray &list, std::initializer_list<const char *> tokens)
{
    for (const QJsonValue &value : list) {
        const QString item = value.toString().trimmed().toLower();
        if (item.isEmpty())
            continue;
        for (const char *token : tokens) {
            if (item == QLatin1String(token))
                return true;
        }
    }
    return false;
}

// Понимает ли модель изображения по одной из возможностей-массивов.
// known выставляется в true, если сервер вообще что-то сказал: пустой массив
// (или его отсутствие) — это молчание, а не «картинок не понимает».
bool imageSupport(const QJsonObject &model, bool *known)
{
    const QJsonObject architecture = model.value(QStringLiteral("architecture")).toObject();
    const QJsonArray lists[] = {
        architecture.value(QStringLiteral("input_modalities")).toArray(),
        model.value(QStringLiteral("input_modalities")).toArray(),
        model.value(QStringLiteral("capabilities")).toArray(),
        model.value(QStringLiteral("modalities")).toArray(),
    };

    for (const QJsonArray &list : lists) {
        if (list.isEmpty())
            continue;
        *known = true;
        if (listed(list, {"image", "images", "vision"}))
            return true;
    }
    return false;
}

// Объявленные уровни глубины: effort.supported_levels (живой DeepSeek:
// {"low","high","max"}, default_level "high") либо reasoning_effort с тем же
// полем у совместимых обёрток. Пустой список — сервер про глубину молчит.
QStringList effortLevelsOf(const QJsonObject &model)
{
    for (const char *key : {"effort", "reasoning_effort"}) {
        const QJsonObject object = model.value(QLatin1String(key)).toObject();
        const QJsonArray levels = object.value(QStringLiteral("supported_levels")).toArray();
        QStringList result;
        for (const QJsonValue &value : levels) {
            const QString item = value.toString().trimmed().toLower();
            if (!item.isEmpty() && !result.contains(item))
                result.append(item);
        }
        if (!result.isEmpty())
            return result;
    }
    return {};
}

// Думает ли модель. Перечисление возможностей — это ответ (и «нет» в нём тоже
// ответ: qwen3 без thinking в capabilities обычная модель), отсутствие списка —
// молчание, и тогда признак берётся из имени (AiSettings::isReasoningModel).
bool thinkingSupport(const QJsonObject &model, bool *known)
{
    // Уровни глубины — ответ посильнее перечисления: сервер описал, как
    // размышлениями управлять, значит они есть. Без этого живой DeepSeek
    // (id и effort, других полей нет) попадал в запасной путь по имени,
    // где deepseek-flash записан «быстрой», — и уровень гас в «Авто»,
    // хотя reasoning_content приходил в каждом ответе.
    if (!effortLevelsOf(model).isEmpty()) {
        *known = true;
        return true;
    }

    const QJsonArray lists[] = {
        // Ollama и совместимые обёртки: capabilities: ["completion", "thinking"].
        model.value(QStringLiteral("capabilities")).toArray(),
        // OpenRouter: supported_parameters с «reasoning» у думающих моделей.
        model.value(QStringLiteral("supported_parameters")).toArray(),
        model.value(QStringLiteral("features")).toArray(),
    };

    for (const QJsonArray &list : lists) {
        if (list.isEmpty())
            continue;
        *known = true;
        if (listed(list, {"thinking", "reasoning", "reasoning_content", "reasoning_effort",
                          "include_reasoning"}))
            return true;
    }

    // Флаг вместо перечисления: сервер ответил прямо. Объект вместо true —
    // тоже ответ: сервер описал настройки размышлений, значит поддержка есть.
    for (const char *key : {"reasoning", "thinking", "supports_reasoning", "supports_thinking"}) {
        const QJsonValue value = model.value(QLatin1String(key));
        if (value.isBool()) {
            *known = true;
            return value.toBool();
        }
        if (value.isObject() && !value.toObject().isEmpty()) {
            *known = true;
            return true;
        }
    }
    return false;
}

// Общий обход списка: check отвечает про одну модель и выставляет known.
// В карту попадают только те модели, про которые сервер сказал явно.
template <typename Check>
QHash<QString, bool> capsByModel(const QJsonObject &modelsReply, Check check)
{
    QHash<QString, bool> result;
    const QJsonArray models = modelsReply.value(QStringLiteral("data")).toArray();
    for (const QJsonValue &value : models) {
        const QJsonObject model = value.toObject();
        const QString id = model.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty())
            continue;
        bool known = false;
        const bool yes = check(model, &known);
        if (known)
            result.insert(id, yes);
    }
    return result;
}

// Умеет ли модель звать инструменты. Ответом считается только явное слово
// сервера: непустой список возможностей (supported_parameters у OpenRouter,
// capabilities у Ollama и vLLM) или флаг. Пустой список — молчание: часть
// локальных серверов инструменты исполняет, но о них не пишет.
bool toolSupport(const QJsonObject &model, bool *known)
{
    const QJsonObject architecture = model.value(QStringLiteral("architecture")).toObject();
    const QJsonArray lists[] = {
        model.value(QStringLiteral("supported_parameters")).toArray(),
        model.value(QStringLiteral("capabilities")).toArray(),
        model.value(QStringLiteral("features")).toArray(),
    };
    for (const QJsonArray &list : lists) {
        if (list.isEmpty())
            continue;
        *known = true;
        if (listed(list, {"tools", "tool_choice", "tool_calling", "function_calling"}))
            return true;
    }
    const QJsonObject boxes[] = {model, architecture,
                                 model.value(QStringLiteral("capabilities")).toObject()};
    for (const QJsonObject &box : boxes) {
        for (const char *key : {"tools", "supports_tools", "tool_calling", "function_calling"}) {
            const QJsonValue value = box.value(QLatin1String(key));
            if (value.isBool()) {
                *known = true;
                return value.toBool();
            }
            if (value.isObject() && !value.toObject().isEmpty()) {
                *known = true;
                return true;
            }
        }
    }
    return false;
}

// Потолок вывода модели. Имена поля разные: top_provider.max_completion_tokens
// (OpenRouter), max_output_tokens/max_completion_tokens (обёртки), у части —
// вложенный объект limits.
int maxOutputOf(const QJsonObject &model)
{
    const QJsonObject top = model.value(QStringLiteral("top_provider")).toObject();
    const QJsonObject limits = model.value(QStringLiteral("limits")).toObject();
    const QJsonObject boxes[] = {top, model, limits};
    for (const QJsonObject &box : boxes) {
        for (const char *key : {"max_completion_tokens", "max_output_tokens"}) {
            const int value = box.value(QLatin1String(key)).toInt();
            if (value > 0)
                return value;
        }
    }
    return 0;
}

} // namespace

namespace ModelCaps {

QHash<QString, bool> visionModels(const QJsonObject &modelsReply)
{
    return capsByModel(modelsReply, imageSupport);
}

QHash<QString, bool> thinkingModels(const QJsonObject &modelsReply)
{
    return capsByModel(modelsReply, thinkingSupport);
}

QHash<QString, QStringList> effortLevels(const QJsonObject &modelsReply)
{
    QHash<QString, QStringList> result;
    const QJsonArray models = modelsReply.value(QStringLiteral("data")).toArray();
    for (const QJsonValue &value : models) {
        const QJsonObject model = value.toObject();
        const QString id = model.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty())
            continue;
        const QStringList levels = effortLevelsOf(model);
        if (!levels.isEmpty())
            result.insert(id, levels);
    }
    return result;
}

QHash<QString, int> contextWindows(const QJsonObject &modelsReply)
{
    QHash<QString, int> result;
    const QJsonArray models = modelsReply.value(QStringLiteral("data")).toArray();
    for (const QJsonValue &value : models) {
        const QJsonObject model = value.toObject();
        const QString id = model.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty())
            continue;
        // Имена поля у провайдеров разные: context_window (DeepSeek, OpenAI-
        // совместимые), context_length (vLLM и прочие обёртки).
        int window = model.value(QStringLiteral("context_window")).toInt();
        if (window <= 0)
            window = model.value(QStringLiteral("context_length")).toInt();
        if (window > 0)
            result.insert(id, window);
    }
    return result;
}

QHash<QString, bool> toolModels(const QJsonObject &modelsReply)
{
    return capsByModel(modelsReply, toolSupport);
}

QHash<QString, int> maxOutputs(const QJsonObject &modelsReply)
{
    QHash<QString, int> result;
    const QJsonArray models = modelsReply.value(QStringLiteral("data")).toArray();
    for (const QJsonValue &value : models) {
        const QJsonObject model = value.toObject();
        const QString id = model.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty())
            continue;
        const int limit = maxOutputOf(model);
        if (limit > 0)
            result.insert(id, limit);
    }
    return result;
}

} // namespace ModelCaps
