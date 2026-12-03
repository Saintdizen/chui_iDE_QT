#pragma once

#include <QJsonValue>
#include <QString>
#include <QStringList>

// Варианты ответа карточки ask_user. Модель присылает их массивом, но иногда
// строкой («да | нет») — тогда кнопок не было бы вовсе. Разбор строки живёт
// отдельно от контроллера: правило проверяется тестами без сети и QML.
namespace PromptOptions {

// Сколько вариантов показываем кнопками и какой длины может быть вариант:
// модель иногда присылает «целый абзац» — это уже не кнопка.
constexpr int kMaxCount = 6;
constexpr int kMaxLength = 80;

// Массив строк или строка с разделителями (|, /, ;, перевод строки, «,» между
// пунктами). Пустые, дубликаты и лишние сверх kMaxCount отбрасываются,
// длина обрезается до kMaxLength.
QStringList parse(const QJsonValue &value);

} // namespace PromptOptions
