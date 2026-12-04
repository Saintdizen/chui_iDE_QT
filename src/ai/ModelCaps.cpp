#include "ai/ModelCaps.h"

#include <QJsonArray>

namespace {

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
        for (const QJsonValue &value : list) {
            const QString item = value.toString().trimmed().toLower();
            if (item == QLatin1String("image") || item == QLatin1String("images")
                || item == QLatin1String("vision"))
                return true;
        }
    }
    return false;
}

} // namespace

namespace ModelCaps {

QHash<QString, bool> visionModels(const QJsonObject &modelsReply)
{
    QHash<QString, bool> result;
    const QJsonArray models = modelsReply.value(QStringLiteral("data")).toArray();
    for (const QJsonValue &value : models) {
        const QJsonObject model = value.toObject();
        const QString id = model.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty())
            continue;
        bool known = false;
        const bool images = imageSupport(model, &known);
        if (known)
            result.insert(id, images);
    }
    return result;
}

} // namespace ModelCaps
