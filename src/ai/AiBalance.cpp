#include "ai/AiBalance.h"

#include <QJsonArray>
#include <QJsonValue>
#include <QStringList>

namespace {

// Сумма из поля: у DeepSeek деньги приходят строками («110.00»), часть прокси
// отдаёт числа. Число печатаем с двумя знаками — иначе 100 превратилось бы
// в «100» рядом с копейками в соседнем поле.
QString money(const QJsonObject &object, const QString &key)
{
    const QJsonValue value = object.value(key);
    if (value.isString())
        return value.toString().trimmed();
    if (value.isDouble())
        return QString::number(value.toDouble(), 'f', 2);
    return QString();
}

} // namespace

namespace AiBalance {

Info parse(const QJsonObject &root)
{
    Info result;
    if (root.isEmpty())
        return result;

    result.available = root.value(QStringLiteral("is_available")).toBool();

    // balance_infos — массив по валютам. Берём первую запись с суммой: пустой
    // total_balance ничего не значит, а вторая валюта того же счёта — это не
    // добавка к первой, складывать их нельзя.
    const QJsonArray infos = root.value(QStringLiteral("balance_infos")).toArray();
    for (const QJsonValue &value : infos) {
        const QJsonObject entry = value.toObject();
        const QString total = money(entry, QStringLiteral("total_balance"));
        if (total.isEmpty())
            continue;
        result.total = total;
        result.currency = entry.value(QStringLiteral("currency")).toString().trimmed();
        result.granted = money(entry, QStringLiteral("granted_balance"));
        result.toppedUp = money(entry, QStringLiteral("topped_up_balance"));
        break;
    }

    // Плоская форма (прокси, отдающий остаток без массива) — запасной путь:
    // поля те же, что внутри balance_infos.
    if (result.total.isEmpty()) {
        const QString total = money(root, QStringLiteral("total_balance"));
        if (!total.isEmpty()) {
            result.total = total;
            result.currency = root.value(QStringLiteral("currency")).toString().trimmed();
            result.granted = money(root, QStringLiteral("granted_balance"));
            result.toppedUp = money(root, QStringLiteral("topped_up_balance"));
        }
    }
    return result;
}

QString format(const Info &info)
{
    if (info.isEmpty())
        return QString();

    QString text = info.currency.isEmpty()
                       ? QStringLiteral("остаток: %1").arg(info.total)
                       : QStringLiteral("остаток: %1 %2").arg(info.total, info.currency);

    QStringList parts;
    if (!info.toppedUp.isEmpty())
        parts.append(QStringLiteral("пополнено %1").arg(info.toppedUp));
    if (!info.granted.isEmpty())
        parts.append(QStringLiteral("грант %1").arg(info.granted));
    if (!parts.isEmpty())
        text += QStringLiteral(" (%1)").arg(parts.join(QStringLiteral(" · ")));

    // Флаг важнее суммы: с нулём на счёте ключ живой, но запросы уже не пройдут.
    if (!info.available)
        text += QStringLiteral(" · сервер считает, что платить нечем");
    return text;
}

} // namespace AiBalance
