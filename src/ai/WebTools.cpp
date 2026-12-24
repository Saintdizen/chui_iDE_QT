#include "ai/WebTools.h"

#include "ai/FileTools.h"

#include <QAbstractSocket>
#include <QHash>
#include <QHostAddress>
#include <QHostInfo>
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

// Однобайтовые кодировки, которых QStringConverter не знает (у него только
// UTF, Latin-1 и системная): вторая половина таблицы — данные, а не логика.
// Живой повод: lib.ru отдаёт koi8-r, и до таблицы 61% текста приходило
// символами-заменителями (см. TestWebTools::livePages).
const char16_t kCp1251[128] = {
    0x0402, 0x0403, 0x201A, 0x0453, 0x201E, 0x2026, 0x2020, 0x2021, 0x20AC, 0x2030, 0x0409, 0x2039,
    0x040A, 0x040C, 0x040B, 0x040F, 0x0452, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0xFFFD, 0x2122, 0x0459, 0x203A, 0x045A, 0x045C, 0x045B, 0x045F, 0x00A0, 0x040E, 0x045E, 0x0408,
    0x00A4, 0x0490, 0x00A6, 0x00A7, 0x0401, 0x00A9, 0x0404, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x0407,
    0x00B0, 0x00B1, 0x0406, 0x0456, 0x0491, 0x00B5, 0x00B6, 0x00B7, 0x0451, 0x2116, 0x0454, 0x00BB,
    0x0458, 0x0405, 0x0455, 0x0457, 0x0410, 0x0411, 0x0412, 0x0413, 0x0414, 0x0415, 0x0416, 0x0417,
    0x0418, 0x0419, 0x041A, 0x041B, 0x041C, 0x041D, 0x041E, 0x041F, 0x0420, 0x0421, 0x0422, 0x0423,
    0x0424, 0x0425, 0x0426, 0x0427, 0x0428, 0x0429, 0x042A, 0x042B, 0x042C, 0x042D, 0x042E, 0x042F,
    0x0430, 0x0431, 0x0432, 0x0433, 0x0434, 0x0435, 0x0436, 0x0437, 0x0438, 0x0439, 0x043A, 0x043B,
    0x043C, 0x043D, 0x043E, 0x043F, 0x0440, 0x0441, 0x0442, 0x0443, 0x0444, 0x0445, 0x0446, 0x0447,
    0x0448, 0x0449, 0x044A, 0x044B, 0x044C, 0x044D, 0x044E, 0x044F,
};

const char16_t kKoi8r[128] = {
    0x2500, 0x2502, 0x250C, 0x2510, 0x2514, 0x2518, 0x251C, 0x2524, 0x252C, 0x2534, 0x253C, 0x2580,
    0x2584, 0x2588, 0x258C, 0x2590, 0x2591, 0x2592, 0x2593, 0x2320, 0x25A0, 0x2219, 0x221A, 0x2248,
    0x2264, 0x2265, 0x00A0, 0x2321, 0x00B0, 0x00B2, 0x00B7, 0x00F7, 0x2550, 0x2551, 0x2552, 0x0451,
    0x2553, 0x2554, 0x2555, 0x2556, 0x2557, 0x2558, 0x2559, 0x255A, 0x255B, 0x255C, 0x255D, 0x255E,
    0x255F, 0x2560, 0x2561, 0x0401, 0x2562, 0x2563, 0x2564, 0x2565, 0x2566, 0x2567, 0x2568, 0x2569,
    0x256A, 0x256B, 0x256C, 0x00A9, 0x044E, 0x0430, 0x0431, 0x0446, 0x0434, 0x0435, 0x0444, 0x0433,
    0x0445, 0x0438, 0x0439, 0x043A, 0x043B, 0x043C, 0x043D, 0x043E, 0x043F, 0x044F, 0x0440, 0x0441,
    0x0442, 0x0443, 0x0436, 0x0432, 0x044C, 0x044B, 0x0437, 0x0448, 0x044D, 0x0449, 0x0447, 0x044A,
    0x042E, 0x0410, 0x0411, 0x0426, 0x0414, 0x0415, 0x0424, 0x0413, 0x0425, 0x0418, 0x0419, 0x041A,
    0x041B, 0x041C, 0x041D, 0x041E, 0x041F, 0x042F, 0x0420, 0x0421, 0x0422, 0x0423, 0x0416, 0x0412,
    0x042C, 0x042B, 0x0417, 0x0428, 0x042D, 0x0429, 0x0427, 0x042A,
};

// Таблица по имени из заголовка или <meta>: имён у одной кодировки несколько
// («windows-1251», «cp1251», «win-1251»), а неизвестное остаётся nullptr.
const char16_t *singleByteTable(const QString &charset)
{
    const QString name = charset.trimmed().toLower();
    if (name == QLatin1String("windows-1251") || name == QLatin1String("cp1251") ||
        name == QLatin1String("win-1251") || name == QLatin1String("x-cp1251"))
        return kCp1251;
    if (name == QLatin1String("koi8-r") || name == QLatin1String("koi8r") ||
        name == QLatin1String("koi8"))
        return kKoi8r;
    return nullptr;
}

// Декодирование однобайтовой кодировкой: младшие 128 — ASCII, старшие — из
// таблицы. Недопустимый байт (в cp1251 это 0x98) остаётся символом-заменителем:
// видно, что байт был, и видно, что его нет в кодировке.
QString decodeSingleByte(const QByteArray &bytes, const char16_t *table)
{
    QString text;
    text.reserve(bytes.size());
    for (const char raw : bytes) {
        const uchar byte = uchar(raw);
        text.append(QChar(byte < 0x80 ? char16_t(byte) : table[byte - 0x80]));
    }
    return text;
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
    static const QRegularExpression re(QStringLiteral("charset\\s*=\\s*[\"']?([A-Za-z0-9._:-]+)"),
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
    if (type.contains(QLatin1String("json")) || type.contains(QLatin1String("text/plain")) ||
        type.contains(QLatin1String("xml")) || type.contains(QLatin1String("javascript")))
        return false;
    const QByteArray head = body.left(256).trimmed().toLower();
    return head.startsWith("<!doctype html") || head.startsWith("<html");
}

} // namespace

namespace WebTools {

// Правила разбора хоста живут ниже checkUrl (там же, где isLocalHost):
// предварительные объявления, чтобы проверка шла до них.
static QString plainHostName(const QString &host);
static bool plainHostAllowed(const QString &name);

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
    // Хост — либо IP-литерал, который мы умеем проверить, либо обычное имя.
    // Всё прочее (числовая запись IPv4, мусорные символы) резолвер может понять
    // по-своему, и тогда проверка выше относилась бы не к тому адресу.
    const QString plainHost = plainHostName(host);
    QHostAddress literalAddress;
    if (!literalAddress.setAddress(plainHost) && !plainHostAllowed(plainHost))
        return QStringLiteral("хост не похож ни на имя, ни на IP-адрес: %1").arg(host);
    const int port = parsed.port();
    if (port != -1 && port != 80 && port != 443)
        return QStringLiteral("порт %1 не разрешён: только 80 и 443").arg(port);
    // Канонический адрес для запроса: пробел в пути станет %20, а пустой
    // фрагмент не превратит адрес в «…/#».
    if (normalized)
        *normalized = QString::fromUtf8(parsed.toEncoded(QUrl::RemoveFragment));
    return QString();
}

QString checkResolvedHost(const QUrl &url)
{
    const QString host = url.host();
    if (host.isEmpty())
        return QString();
    // IP-литерал и заведомо локальные имена уже отсеяны checkUrl: резолвить
    // нечего, а «localhost» резолвится в себя же.
    QHostAddress literal;
    if (literal.setAddress(plainHostName(host)))
        return QString();
    const QHostInfo info = QHostInfo::fromName(host);
    // Не резолвится — пусть запрос сам скажет свою ошибку: отказ «нет DNS» из
    // агента выглядел бы как запрет, а это просто недоступный сайт.
    if (info.error() != QHostInfo::NoError)
        return QString();
    for (const QHostAddress &address : info.addresses()) {
        // isLocalHost работает и по IP-литералу: loopback, link-local
        // (169.254.169.254), site-local, ULA, multicast, IPv6-маппинг IPv4.
        if (isLocalHost(address.toString()))
            return QStringLiteral("хост %1 ведёт в локальный или приватный адрес (%2)")
                .arg(host, address.toString());
    }
    return QString();
}

// Хост без скобок IPv6 и хвостовых точек — тот же адрес, а «localhost.» и
// «[::1]» пишут по-разному.
static QString plainHostName(const QString &host)
{
    QString name = host.toLower();
    if (name.startsWith(QLatin1Char('[')) && name.endsWith(QLatin1Char(']')))
        name = name.mid(1, name.size() - 2);
    while (name.endsWith(QLatin1Char('.')))
        name.chop(1);
    return name;
}

// Хост, который резолвер читает как IPv4 «другой записью»: 2130706433, 127.1,
// 0x7f.0.0.1, 0177.0.0.1, 0x7f000001. QHostAddress такие не разбирает, поэтому
// isLocalHost видит «обычное имя», а getaddrinfo внутри QNetworkAccessManager
// отдаёт 127.0.0.1 — SSRF в обход запрета. Числовая последняя метка — признак
// именно такой записи, а не имени хоста.
static bool numericHostName(const QString &name)
{
    static const QRegularExpression numeric(QStringLiteral("^(0x[0-9a-f]+|[0-9]+)$"));
    const QString last = name.section(QLatin1Char('.'), -1);
    return numeric.match(last).hasMatch();
}

// Хост, который вообще может быть именем: буквы/цифры/дефис/точка (не-ASCII
// пропускаем ради IDN), без пробелов, управляющих, процентов и «@» — то есть
// без того, чем обычно обходят проверку хоста. IPv4 в сокращённой записи не
// проходит сюда же: это не имя, а адрес.
static bool plainHostAllowed(const QString &name)
{
    if (name.isEmpty() || name.size() > 253)
        return false;
    if (numericHostName(name))
        return false;
    for (const QChar ch : name) {
        if (ch.unicode() >= 0x80)
            continue;
        if (!(ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('.')))
            return false;
    }
    return true;
}

bool isLocalHost(const QString &host)
{
    const QString name = plainHostName(host);
    if (name == QLatin1String("localhost") || name.endsWith(QLatin1String(".localhost")) ||
        name.endsWith(QLatin1String(".local")) || name.endsWith(QLatin1String(".internal")) ||
        name.endsWith(QLatin1String(".home.arpa"))) {
        return true;
    }
    // Не IP-литерал — обычное имя: его резолвит сеть, и подменить DNS ответом
    // «127.0.0.1» здесь нечем (rebinding от этого не защищён — это цена GET из
    // IDE, а не из сервиса).
    QHostAddress address;
    if (!address.setAddress(name))
        return false;
    // ::ffff:10.0.0.1 — тот же IPv4 (домашняя сеть, метаданные), только в
    // IPv6-обёртке: Qt держит такой адрес в IPv6-протоколе, и ни проверки по
    // байтам, ни isLocal() до него не доходят. Разворачиваем в IPv4.
    bool mapped = false;
    const quint32 mappedV4 = address.toIPv4Address(&mapped);
    if (mapped)
        address = QHostAddress(mappedV4);
    // 0.0.0.0 и :: (Any) — это «любой интерфейс», тоже наружу нельзя.
    const bool any = address == QHostAddress(QHostAddress::AnyIPv4) ||
                     address == QHostAddress(QHostAddress::AnyIPv6);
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
    return address.isLoopback() || address.isLinkLocal() || address.isSiteLocal() ||
           address.isUniqueLocalUnicast() || address.isBroadcast() || address.isMulticast();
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
        QStringLiteral("<(script|style|noscript|template|svg|head|iframe|object|canvas)\\b[^>]*>"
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
    // windows-1251 и koi8-r разбираются своей таблицей (singleByteTable),
    // а незнакомая кодировка остаётся UTF-8 с символами-заменителями —
    // текст страницы, а не пустая строка.
    if (const auto encoding = QStringConverter::encodingForName(charset))
        return QStringDecoder(*encoding)(bytes);
    if (const char16_t *table = singleByteTable(charset))
        return decodeSingleByte(bytes, table);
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
