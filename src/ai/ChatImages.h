#pragma once

#include <QJsonArray>
#include <QString>
#include <QVariantList>

// Картинки-вложения уходят модели не текстом, а частями content:
//   {"type":"image_url","image_url":{"url":"data:image/png;base64,…"}}
// Так их понимает любой OpenAI-совместимый сервер с vision.
//
// Юнит отдельный от ChatController намеренно: правила (сколько картинок,
// сколько байтов и токенов на ход) проверяются тестами без сети и без модели.
namespace ChatImages {

// Четыре картинки на ход — предел по деньгам и вниманию: больше модель всё
// равно не сравнит, а запрос станет дорогим.
constexpr int kMaxCount = 4;
// Суммарный потолок файлов на ход: base64 в JSON добавляет к нему треть.
constexpr qsizetype kMaxBytes = 10 * 1024 * 1024;
// Бюджет в токенах: оценка из вложения (её даёт ClipboardHelper) или по
// площади кадра. Четыре ужатых до 1568px картинки — около 6.5k токенов,
// так что порог отсекает именно «тяжёлые» кадры.
constexpr int kMaxTokens = 8000;

// data URL картинки; пустая строка — файла нет или он больше kMaxBytes.
QString dataUrl(const QString &path);

// Части content по вложениям композера: [{ name, path, type }] -> parts.
// Не-картинки, пропавшие файлы и лишние по потолкам вложения пропускаются.
QJsonArray parts(const QVariantList &attachments);

// Оценка токенов тех же картинок, что уедут в запросе (тот же отбор и потолки).
// Нужна индикатору хода: точное число знает только сервер, оно приезжает
// в usage ответа, а до ответа показываем эту оценку.
int estimateTokens(const QVariantList &attachments);

} // namespace ChatImages
