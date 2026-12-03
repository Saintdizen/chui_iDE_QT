#pragma once

// Markdown — мини-рендер ответов модели для панели чата.
// Модель отвечает в CommonMark, а QML Label умеет только plain-текст или
// ограниченный rich text (Text.StyledText). Поэтому строка разбирается на
// блоки (абзац, заголовок, список, цитата, код, разделитель), а внутри блока
// выполняется инлайн-разметка (**жирный**, *курсив*, `код`, ~~зачёркнутый~~,
// [ссылка](url)) в HTML — его StyledText и понимает.
// HTML из ответа никогда не проходит насквозь: всё экранируется, поэтому
// модель не может «нарисовать» в чате произвольный rich text.
#include <QString>
#include <QVariantList>

namespace Markdown {

// Блоки для Repeater (QVariantMap): kind = text | heading | quote | item | code | rule.
// text/heading/quote/item несут готовый html, code — исходник, язык и подсветку
// (html собирается из него: пробелы — &nbsp;, строки — <br/>, токены — <span>),
// item — ещё маркер и глубину вложенности, heading — уровень.
QVariantList blocks(const QString &markdown);

// Инлайн-разметка одной строки в HTML (экранирование + подстановки).
QString inlineHtml(const QString &text);

} // namespace Markdown
