#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QUrl>

// Сетевые инструменты агента (web_fetch, web_answer): только чтение по http(s),
// без QObject и без QNetworkAccessManager — чистые функции над строкой, URL и
// JSON. Отдельный юнит намеренно: правила «куда можно ходить» (схема, порт,
// локальные и приватные адреса), разбор HTML в текст, кодировка страницы и
// формат ответа Instant Answer проверяются тестами без сети и без модели.
//
// Транспорт живёт в ChatController (startWeb -> requestWeb -> handleWebReply):
// там же редиректы по одному, таймаут, потолок тела и продолжение шага.
namespace WebTools {

// Сколько ждём одну страницу. Страницы бывают медленными (CDN, TLS), но шаг
// агента не должен висеть: по таймауту вызов закрывается ошибкой, а не «стоп».
constexpr int kFetchTimeoutMs = 20000;
// Потолок тела в памяти: модели всё равно уйдёт 12 КБ, а мегабайтная страница
// в UI-потоке — это и OOM, и пауза при разборе HTML.
constexpr int kFetchMaxBytes = 512 * 1024;
// Сколько текста страницы уходит модели и карточке (как у файловых инструментов).
constexpr int kFetchTextLimit = 12000;
// Редиректы: каждый проверяется заново (иначе приватный адрес достаточно было
// бы отдать публичным редиректом), поэтому их число конечно.
constexpr int kFetchRedirects = 5;
// Сколько RelatedTopics/Results Instant Answer показываем: дальше это уже не
// «мгновенный ответ», а свалка ссылок.
constexpr int kAnswerMaxRelated = 5;
// Сколько сетевых вызовов (web_fetch и web_answer вместе) отпущено на один ход.
// Без потолка модель, зациклившись на одной странице, держит шаг N×таймаут, и в
// ленте это видно только по растущему счёту. Бюджет кончается ошибкой вызова, а
// не «стоп»: шаг продолжается, и прочитанное у модели уже есть.
constexpr int kFetchCallsPerTurn = 8;
// Сколько секунд сети отпущено на один ход — всем вызовам вместе. Вызовов можно
// отпустить восемь, но три медленных сайта по 19 с всё равно держали бы шаг
// около минуты. Остаток бюджета режет таймаут текущего вызова, а исчерпанный
// бюджет — это отказ вызова, а не «стоп»: шаг идёт дальше по прочитанному.
// CHUI_AI_WEB_SECONDS перекрывает; 0 — без предела.
constexpr int kWebSecondsPerTurn = 45;

// Пустая строка — по этому адресу ходить можно, иначе причина отказа текстом
// (её увидят и модель, и пользователь). Разрешены только http/https, порт
// 80/443, без логина в URL, без локальных и приватных адресов: агент не должен
// уметь ни трогать localhost/роутер, ни выкачивать облачные метаданные
// (169.254.169.254) через свою же машину.
// normalized — канонический адрес (кодированный, как его отправит менеджер):
// путь и запрос приводятся к процентам, а не к пробелам, и запрос идёт ровно по
// тому, что проверили. Без этого ссылка вида «…/Qt (framework)» получала отказ
// от строгого разбора, хотя пробел в пути — обычное дело в том, что приносит
// модель.
QString checkUrl(const QString &url, QString *normalized = nullptr);

// Локальный или приватный хост: localhost, *.localhost/.local/.internal,
// любой IP-литерал из loopback/link-local/site-local/ULA/multicast.
bool isLocalHost(const QString &host);

// Та же машина, а не сеть: localhost, *.localhost и loopback-литералы
// (127.0.0.0/8, ::1), а также 0.0.0.0/:: (адрес «любой интерфейс» — как цель
// соединения это она же). Приватная сеть (192.168.*, 10.*, *.local) сюда не
// входит: туда запрос идёт по проводу, и для заметки о ключе по открытому http
// это уже чужая машина.
bool isLoopbackHost(const QString &host);

// HTML в простой текст: комментарии и служебные блоки (script/style/noscript/
// template/svg/head/iframe/object) выбрасываются, блочные теги дают перевод
// строки, остальные теги — ничего, сущности декодируются, пустые строки
// схлопываются. Форматирование <pre> при этом теряется: это цена за чистый
// текст статьи, а не за копию вёрстки.
QString htmlToText(const QString &html);

// Декодирование HTML-сущностей (&amp;, &#39;, &#x41;, &nbsp;, &mdash; …).
// Неизвестное имя остаётся как есть: пусть модель увидит странность, чем
// потеряет текст.
QString decodeEntities(const QString &text);

// Кодировка тела: charset из Content-Type, иначе <meta charset> в первых
// килобайтах, иначе UTF-8. Возвращает текст уже в QString.
QString decodeBody(const QByteArray &body, const QString &contentType);

// Тело ответа как текст для модели: HTML — через htmlToText, всё остальное
// (JSON, plain, XML) — как есть. Тип опознаётся по Content-Type, а при его
// отсутствии — по началу тела.
QString pageText(const QByteArray &body, const QString &contentType);

// Итоговый вывод web_fetch: шапка (url, статус, тип, байты, обрезка) плюс
// текст с потолком kFetchTextLimit. Шапка — чтобы модель видела, что страница
// битая/пустая/не тот тип, а не гадала по обрывку.
QString formatPage(const QUrl &url, int status, const QString &contentType, qint64 receivedBytes,
                   bool truncated, const QString &text);

// Ответ Instant Answer (api.duckduckgo.com/?q=…&format=json&no_html=1): Answer,
// AbstractText, Heading/AbstractURL и до kAnswerMaxRelated RelatedTopics.
// Пустой ответ — честный текст «мгновенного ответа нет»: web_answer не поиск,
// и модель не должна решить, что страниц в интернете не существует.
QString formatAnswer(const QString &query, const QJsonObject &root);

// Человеческий размер («45,2 КБ») для шапки: байты в сыром виде модели читать
// незачем, а обрезку надо видеть.
QString humanBytes(qint64 bytes);

} // namespace WebTools
