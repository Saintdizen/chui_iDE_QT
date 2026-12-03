#include "ai/ChatImages.h"

#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonObject>
#include <QMimeDatabase>
#include <QSize>
#include <QVariantMap>
#include <QVector>

namespace {
// Оценка стоимости кадра в токенах: тайлы 512×512 по ~170 токенов плюс 85
// базовых (правило OpenAI). Точное число знает только сервер — нам нужно
// решение «сколько картинок влезет в ход».
int tilesTokens(int width, int height)
{
    const int tilesX = (qMax(1, width) + 511) / 512;
    const int tilesY = (qMax(1, height) + 511) / 512;
    return 85 + 170 * tilesX * tilesY;
}

// Картинка, прошедшая потолки. Отбор — единственное место с правилами: parts()
// (что уходит модели) и estimateTokens() (что показываем в UI) обязаны считать
// одно и то же, иначе «сколько стоит картинка» разойдётся с запросом.
struct Chosen
{
    QString path;
    qsizetype bytes = 0;
    int tokens = 0;
};

QVector<Chosen> choose(const QVariantList &attachments)
{
    QVector<Chosen> chosen;
    qsizetype bytes = 0;
    int tokens = 0;

    for (const QVariant &value : attachments) {
        if (chosen.size() >= ChatImages::kMaxCount)
            break;

        const QVariantMap file = value.toMap();
        if (file.value(QStringLiteral("type")).toString() != QLatin1String("image"))
            continue;

        const QString path = file.value(QStringLiteral("path")).toString();
        if (path.isEmpty())
            continue;

        // Считаем именно байты файла: base64 в запросе весит на треть больше,
        // но потолок одного вложения уже проверен при сохранении.
        const qint64 size = QFileInfo(path).size();
        if (size <= 0 || bytes + size > ChatImages::kMaxBytes)
            continue;

        int estimate = file.value(QStringLiteral("tokens")).toInt();
        if (estimate <= 0) {
            const QImageReader reader(path);
            const QSize imageSize = reader.size();
            if (imageSize.isValid())
                estimate = tilesTokens(imageSize.width(), imageSize.height());
        }
        // Первая картинка едет всегда: иначе «нет картинки» вместо «дорого».
        if (!chosen.isEmpty() && estimate > 0 && tokens + estimate > ChatImages::kMaxTokens)
            continue;

        chosen.append(Chosen{path, qsizetype(size), estimate});
        bytes += size;
        tokens += estimate;
    }
    return chosen;
}
} // namespace

QString ChatImages::dataUrl(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QString();
    // Обрезанный PNG — битый data URL: картинка больше потолка не едет вовсе.
    if (file.size() > kMaxBytes)
        return QString();
    const QByteArray bytes = file.readAll();
    if (bytes.isEmpty())
        return QString();
    // MIME по содержимому: у скопированного из браузера файла расширения
    // может не быть, а сервер различает jpeg и png по префиксу data URL.
    const QString mime =
        QMimeDatabase().mimeTypeForFile(path, QMimeDatabase::MatchContent).name();
    const QString type = mime.startsWith(QLatin1String("image/")) ? mime
                                                                : QStringLiteral("image/png");
    return QStringLiteral("data:%1;base64,%2").arg(type, QString::fromLatin1(bytes.toBase64()));
}

QJsonArray ChatImages::parts(const QVariantList &attachments)
{
    QJsonArray result;
    for (const Chosen &image : choose(attachments)) {
        const QString url = dataUrl(image.path);
        if (url.isEmpty())
            continue;
        result.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("image_url")},
                                  {QStringLiteral("image_url"),
                                   QJsonObject{{QStringLiteral("url"), url}}}});
    }
    return result;
}

// Оценка «сколько стоит картинка» в токенах: ровно то, что уедет в запросе.
// Считается по тому же отбору, что и parts(), — расхождения быть не должно.
int ChatImages::estimateTokens(const QVariantList &attachments)
{
    int total = 0;
    for (const Chosen &image : choose(attachments))
        total += image.tokens;
    return total;
}
