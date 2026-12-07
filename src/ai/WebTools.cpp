#include "ai/WebTools.h"

#include "ai/FileTools.h"

#include <QAbstractSocket>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonValue>
#include <QRegularExpression>
#include <QStringConverter>
#include <QStringList>

namespace {

// Именованные сущности, которые реально встречаются в тексте страниц. Полная
// таблица HTML5 — это две тысячи имён в бинарнике ради строк, которых в
// статье не бывает; неизвестное имя decodeEntities оставит как есть.
QString namedEntity(const QString &name)
{
    static const QHash<QString, QString> table{
        {QStringLiteral("amp"), QStringLiteral("&")},
        {QStringLiteral("lt"), QStringLiteral("<")},
        {QStringLiteral("gt"), QStringLiteral(">")},
        {QStringLiteral("quot"), QStringLiteral("\"")},
        {QStringLiteral("apos"), QStringLiteral("'")},
        {QStringLiteral("nbsp"), QStringLiteral(" ")},
        {QStringLiteral("ndash"), QStringLiteral("–")},
        {QStringLiteral("mdash"), QStringLiteral("—")},
        {QStringLiteral("lsquo"), QStringLiteral("‘")},
        {QStringLiteral("rsquo"), QStringLiteral("’")},
        {QStringLiteral("ldquo"), QStringLiteral("“")},
        {QStringLiteral("rdquo"), QStringLiteral("”")},
        {QStringLiteral("laquo"), QStringLiteral("«")},
        {QStringLiteral("raquo"), QStringLiteral("»")},
        {QStringLiteral("hellip"), QStringLiteral("…")},
        {QStringLiteral("copy"), QStringLiteral("©")},
        {QStringLiteral("reg"), QStringLiteral("®")},
        {QStringLiteral("trade"), QStringLiteral("™")},
        {QStringLiteral("deg"), QStringLiteral("°")},
        {QStringLiteral("middot"), QStringLiteral("·")},
        {QStringLiteral("bull"), QStringLiteral("•")},
        {QStringLiteral("times"), QStringLiteral("×")},
        {QStringLiteral("rarr"), QStringLiteral("→")},
        {QStringLiteral("larr"), QStringLiteral("←")},
        {QStringLiteral("thinsp"), QStringLiteral(" ")},
    };
    return table.value(name.toLower());
}

// Одна сущность по её телу (без & и ;): «#39», «#x2F», «amp».
QString decodeOne(const QString &body)
{
    if (body.startsWith(QLatin1Char('#'))) {
        bool ok = false;
        const QString digits = body.mid(1);
        const uint code = digits.startsWith(QLatin1Char('x'), Qt::CaseInsensitive)
                              ? digits.mid(1).toUInt(&ok, 16)
                              : digits.toUInt(&ok, 10);
        // Суррогаты и «пустые» коды не собираем: получатся битые символы UTF-16.
        if (!ok || code == 0 || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF))
            return QString(QLatin1Char('&')) + body + QLatin1Char(';');
        // char32_t-перегрузка: uint* в Qt 6 объявлен deprecated.
        const char32_t point = char32_t(code);
        return QString::fromUcs4(&point, 1);
    }
    const QString decoded = namedEntity(body);
    if (!decoded.isNull())
        return decoded;
    return QString(QLatin1Char('&')) + body + QLatin1Char(';');
}

// charset из Content-Type: `text/html; charset=windows-1251`.
QString charsetFromContentType(const QString &contentType)
{
    static const QRegularExpression re(
        QStringLiteral("charset\\s*=\\s*[\"']?([A-Za-z0-9._:-]+)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto match = re.match(contentType);
    return match.hasMatch() ? match.captured(1).toLower() : QString();
}

// charset из <meta charset=…> или <meta http-equiv=… content="…charset=…">:
// серверы часто не пишут его в заголовке, а страница без него — крайний случай.
QString charsetFromMeta(const QByteArray &body)
{
    static const QRegularExpression re(
        QStringLiteral("<meta[^>]+charset\\s*=\\s*[\"']?([A-Za-z0-9._:-]+)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto match = re.match(QString::fromLatin1(body.left(2048)));
    return match.hasMatch() ? match.captured(1).toLower() : QString();
}

// Похоже ли тело на HTML. Content-Type — главный признак, но серверы отдают
// страницы как text/plain и application/octet-stream; тогда смотрим начало тела.
bool looksLikeHtml(const QByteArray &body, const QString &contentType)
{
    const QString type = contentType.toLower();
    if (type.contains(QLatin1String("html")))
        return true;
    if (type.contains(QLatin1String("json")) || type.contains(QLatin1String("text/plain"))
        || type.contains(QLatin1String("xml")) || type.contains(QLatin1String("javascript")))
        return false;
    const QByteArray head = body.left(256).trimmed().toLower();
    return head.startsWith("<!doctype html") || head.startsWith("<html");
}

} // namespace

namespace WebTools {

QString checkUrl(const QString &url, QString *normalized)
{
    const QString trimmed = url.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("пустой url");
    // TolerantMode — только ради того, что не влияет на безопасность: пробел и
    // не-ASCII в пути/запросе («…/Qt (framework)»), на которых строгий разбор
    // отправлял ссылку в отказ. Всё, что решает судьбу запроса (схема, логин,
    // хост, порт), проверяется по компонентам этого же разбора, а в сеть уходит
    // канонический адрес (toEncoded): путь кодируется процентами, так что запрос
    // идёт ровно по проверенному адресу, а не по «как получилось».
    const QUrl parsed(trimmed, QUrl::TolerantMode);
    if (!parsed.isValid())
        return QStringLiteral("url не разобрался: %1").arg(parsed.errorString());
    const QString scheme = parsed.scheme().toLower();
    if (scheme != QLatin1String("http") && scheme != QLatin1String("https")) {
        return QStringLiteral("разрешены только http/https, а тут «%1»")
            .arg(scheme.isEmpty() ? QStringLiteral("без схемы") : scheme);
    }
    // Логин в URL — это передача пароля в открытом виде и подмена хоста после «@».
    if (!parsed.userInfo().isEmpty())
        return QStringLiteral("логин/пароль в url агент не отправляет");
    const QString host = parsed.host();
    if (host.isEmpty())
        return QStringLiteral("в url нет хоста");
    if (isLocalHost(host))
        return QStringLiteral("локальные и приватные адреса недоступны: %1").arg(host);
    const int port = parsed.port();
    if (port != -1 && port != 80 && port != 443)
        return QStringLiteral("порт %1 не разрешён: только 80 и 443").arg(port);
    // Канонический адрес для запроса: пробел в пути станет %20, а пустой
    // фрагмент не превратит адрес в «…/#».
    if (normalized)
        *normalized = QString::fromUtf8(parsed.toEncoded(QUrl::RemoveFragment));
    return QString();
}

bool isLocalHost(const QString &host)
{
    QString name = host.toLower();
    // QUrl::host() отдаёт IPv6 без скобок, но вызов может прийти и со скобками.
    if (name.startsWith(QLatin1Char('[')) && name.endsWith(QLatin1Char(']')))
        name = name.mid(1, name.size() - 2);
    // Хвостовая точка — тот же адрес, и «localhost.» тоже loopback.
    while (name.endsWith(QLatin1Char('.')))
        name.chop(1);
    if (name == QLatin1String("localhost") || name.endsWith(QLatin1String(".localhost"))
        || name.endsWith(QLatin1String(".local")) || name.endsWith(QLatin1String(".internal"))
        || name.endsWith(QLatin1String(".home.arpa"))) {
        return true;
    }
    // Не IP-литерал — обычное имя: его резолвит сеть, и подменить DNS ответом
    // «127.0.0.1» здесь нечем (rebinding от этого не защищён — это цена GET из
    // IDE, а не из сервиса).
    QHostAddress address;
    if (!address.setAddress(name))
        return false;
    // 0.0.0.0 и :: (Any) — это «любой интерфейс», тоже наружу нельзя.
    const bool any = address == QHostAddress(QHostAddress::AnyIPv4)
                     || address == QHostAddress(QHostAddress::AnyIPv6);
    if (any)
        return true;
    if (address.protocol() == QAbstractSocket::IPv4Protocol) {
        // Qt 6.12 isSiteLocal() для IPv4 private возвращает false (остался только
        // IPv6 site-local fec0::/10), а именно эти диапазоны — главная цель
        // запрета: домашняя сеть, роутер, облачные метаданные. Поэтому RFC1918
        // проверяем по байтам адреса сами.
        const quint32 v4 = address.toIPv4Address();
        const quint32 first = (v4 >> 24) & 0xFF;
        const quint32 second = (v4 >> 16) & 0xFF;
        if (first == 0 || first == 10 || first == 127)
            return true;
        if (first == 172 && second >= 16 && second <= 31) // 172.16/12
            return true;
        if (first == 192 && second == 168) // 192.168/16
            return true;
        if (first == 169 && second == 254) // link-local, в том числе 169.254.169.254
            return true;
        if (first == 100 && second >= 64 && second <= 127) // CGNAT 100.64/10
            return true;
        if (first >= 224) // multicast, reserved, broadcast
            return true;
        return false;
    }
    return address.isLoopback() || address.isLinkLocal() || address.isSiteLocal()
           || address.isUniqueLocalUnicast() || address.isBroadcast()
           || address.isMulticast();
}

QString decodeEntities(const QString &text)
{
    if (!text.contains(QLatin1Char('&')))
        return text;
    // Один проход по совпадениям, а не цепочка replace: «&amp;lt;» должно
    // остаться «&lt;» (так его и увидел автор страницы), а не стать «<».
    static const QRegularExpression entity(
        QStringLiteral("&(#[0-9]{1,7}|#[xX][0-9a-fA-F]{1,6}|[a-zA-Z][a-zA-Z0-9]{1,31});"));
    QString out;
    out.reserve(text.size());
    int pos = 0;
    auto it = entity.globalMatch(text);
    while (it.hasNext()) {
        const auto match = it.next();
        out += text.mid(pos, match.capturedStart() - pos);
        out += decodeOne(match.captured(1));
        pos = match.capturedEnd();
    }
    out += text.mid(pos);
    return out;
}

QString htmlToText(const QString &html)
{
    QString text = html;
    // Комментарии: в них лежат скрипты и «отключённая» разметка, а не текст.
    static const QRegularExpression comments(QStringLiteral("<!--.*?-->"),
                                             QRegularExpression::DotMatchesEverythingOption);
    text.remove(comments);
    // Служебные блоки целиком: их содержимое модели не нужно (и это мегабайты
    // инлайн-скриптов у современных страниц).
    static const QRegularExpression hidden(
        QStringLiteral(
            "<(script|style|noscript|template|svg|head|iframe|object|canvas)\\b[^>]*>"
            ".*?</\\1\\s*>"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    text.remove(hidden);
    // Незакрытый служебный блок (страница обрезана потолком тела) — режем до конца.
    static const QRegularExpression openHidden(
        QStringLiteral("<(script|style|noscript|template|svg|head)\\b[^>]*>.*"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    text.remove(openHidden);

    // Переводы строк из исходника вёрстки — не границы абзацев: иначе каждая
    // строка HTML-кода становилась бы отдельной строкой текста. Настоящие
    // границы дают только блочные теги ниже.
    static const QRegularExpression sourceSpace(QStringLiteral("[ \\t\\r\\n]+"));
    text.replace(sourceSpace, QStringLiteral(" "));

    static const QRegularExpression blockTags(
        QStringLiteral("</?(p|div|br|li|ul|ol|tr|td|th|table|thead|tbody|h[1-6]|section|article|"
                       "header|footer|nav|aside|blockquote|pre|hr|form|figure|figcaption|main|"
                       "dl|dt|dd|address|details|summary)\\b[^>]*>"),
        QRegularExpression::CaseInsensitiveOption);
    text.replace(blockTags, QStringLiteral("\n"));

    // Остальные теги — инлайн: «<b>код</b>и» должны склеиться в «коди», а не
    // разъехаться пробелом.
    static const QRegularExpression anyTag(QStringLiteral("<[^>]*>"));
    text.remove(anyTag);

    text = decodeEntities(text);
    // Хвостовые пробелы и пустые строки: вёрстка даёт их десятками, а модели
    // платят за каждый байт.
    static const QRegularExpression lineSpace(QStringLiteral(" *\n *"));
    text.replace(lineSpace, QStringLiteral("\n"));
    static const QRegularExpression blanks(QStringLiteral("\n{3,}"));
    text.replace(blanks, QStringLiteral("\n\n"));
    return text.trimmed();
}

QString decodeBody(const QByteArray &body, const QString &contentType)
{
    QByteArray bytes = body;
    QString charset = charsetFromContentType(contentType);
    // BOM — факт о байтах, он важнее заголовка: сервер с «charset=iso-8859-1»
    // и UTF-8 с BOM встречается регулярно.
    if (bytes.startsWith("\xEF\xBB\xBF")) {
        bytes.remove(0, 3);
        charset = QStringLiteral("utf-8");
    } else if (bytes.startsWith("\xFF\xFE") || bytes.startsWith("\xFE\xFF")) {
        charset = QStringLiteral("utf-16");
    }
    if (charset.isEmpty())
        charset = charsetFromMeta(bytes);
    if (charset.isEmpty())
        charset = QStringLiteral("utf-8");
    // QStringConverter знает UTF-8/16/32, Latin-1 и системную кодировку;
    // windows-1251 без ICU/Core5Compat он не разберёт — тогда UTF-8 с
    // символами-заменителями, но не пустая строка.
    if (const auto encoding = QStringConverter::encodingForName(charset))
        return QStringDecoder(*encoding)(bytes);
    return QString::fromUtf8(bytes);
}

QString pageText(const QByteArray &body, const QString &contentType)
{
    const QString decoded = decodeBody(body, contentType);
    return looksLikeHtml(body, contentType) ? htmlToText(decoded) : decoded;
}

QString humanBytes(qint64 bytes)
{
    if (bytes < 1024)
        return QStringLiteral("%1 Б").arg(bytes);
    if (bytes < 1024 * 1024)
        return QStringLiteral("%1 КБ").arg(QString::number(bytes / 1024.0, 'f', 1));
    return QStringLiteral("%1 МБ").arg(QString::number(bytes / (1024.0 * 1024.0), 'f', 1));
}

QString formatPage(const QUrl &url, int status, const QString &contentType, qint64 receivedBytes,
                   bool truncated, const QString &text)
{
    QStringList head;
    head << QStringLiteral("url: %1").arg(url.toString());
    head << QStringLiteral("http: %1").arg(status);
    head << QStringLiteral("тип: %1")
                .arg(contentType.isEmpty() ? QStringLiteral("не указан") : contentType);
    QString size = humanBytes(receivedBytes);
    if (truncated)
        size += QStringLiteral(" (тело обрезано по потолку)");
    head << QStringLiteral("размер: %1").arg(size);

    const QString clean = text.trimmed();
    const QString body =
        clean.isEmpty()
            ? QStringLiteral("(пустой текст: страница без содержимого или только скрипты)")
            : clean;
    return head.join(QLatin1Char('\n')) + QStringLiteral("\n---\n")
           + FileTools::clipToBytes(body, kFetchTextLimit);
}

QString formatAnswer(const QString &query, const QJsonObject &root)
{
    QStringList lines;
    lines << QStringLiteral("мгновенный ответ DuckDuckGo: %1").arg(query);

    const auto field = [&root](const char *key) {
        return root.value(QLatin1String(key)).toString().trimmed();
    };
    const QString answer = field("Answer");
    const QString abstractText = field("AbstractText");
    const QString heading = field("Heading");
    const QString source = field("AbstractURL");
    const QString definition = field("Definition");

    bool any = false;
    if (!answer.isEmpty()) {
        lines << QStringLiteral("ответ: %1").arg(answer);
        any = true;
    }
    if (!definition.isEmpty()) {
        lines << QStringLiteral("определение: %1").arg(definition);
        any = true;
    }
    if (!abstractText.isEmpty()) {
        if (!heading.isEmpty())
            lines << QStringLiteral("тема: %1").arg(heading);
        lines << QStringLiteral("кратко: %1").arg(abstractText);
        any = true;
    }
    if (!source.isEmpty())
        lines << QStringLiteral("источник: %1").arg(source);

    // RelatedTopics бывают двумя формами: плоский список (Text/FirstURL) и
    // группы с вложенным Topics. Обе — просто ссылки, разворачиваем в один список.
    QStringList related;
    const auto collect = [&related](const QJsonArray &items) {
        for (const QJsonValue &value : items) {
            if (related.size() >= kAnswerMaxRelated)
                return;
            const QJsonObject item = value.toObject();
            const QString text = item.value(QStringLiteral("Text")).toString().trimmed();
            const QString url = item.value(QStringLiteral("FirstURL")).toString().trimmed();
            if (text.isEmpty())
                continue;
            related << (url.isEmpty() ? text : QStringLiteral("%1 — %2").arg(text, url));
        }
    };
    const QJsonArray topics = root.value(QStringLiteral("RelatedTopics")).toArray();
    for (const QJsonValue &value : topics) {
        if (related.size() >= kAnswerMaxRelated)
            break;
        const QJsonObject topic = value.toObject();
        if (topic.contains(QStringLiteral("Topics")))
            collect(topic.value(QStringLiteral("Topics")).toArray());
        else
            collect(QJsonArray{topic});
    }
    if (!related.isEmpty()) {
        lines << QStringLiteral("связанное:");
        for (const QString &item : related)
            lines << QStringLiteral("- %1").arg(item);
        any = true;
    }

    if (!any) {
        lines << QStringLiteral(
            "мгновенного ответа нет: инструмент отвечает только по Instant Answer, это не "
            "поиск. Если адрес страницы известен — открой её через web_fetch; иначе скажи "
            "пользователю, что нужен точный адрес или другой источник.");
    }

    // Потолок общий с web_fetch: Instant Answer с длинным AbstractText иначе
    // съел бы бюджет шага.
    return FileTools::clipToBytes(lines.join(QLatin1Char('\n')), kFetchTextLimit);
}

} // namespace WebTools
