#include "ai/ProjectRules.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

namespace ProjectRules {
namespace {

// Кэш последнего прочитанного файла. Контроллер чата один, зовёт его из
// UI-потока (systemPrompt), поэтому мьютекс не нужен — но и полагаться на это
// не приходится: цена промаха — одно чтение файла.
struct Cache
{
    QString path;
    qint64 modified = -1;
    qint64 size = -1;
    QString body;
};

Cache cache;

} // namespace

QString text(const QString &root)
{
    if (root.isEmpty())
        return {};

    const QString file = QDir(root).absoluteFilePath(QStringLiteral("AGENTS.md"));
    const QFileInfo info(file);
    if (!info.exists() || !info.isFile()) {
        cache = Cache();
        return {};
    }

    const qint64 modified = info.lastModified().toMSecsSinceEpoch();
    if (cache.path == file && cache.modified == modified && cache.size == info.size())
        return cache.body;

    QFile in(file);
    if (!in.open(QIODevice::ReadOnly))
        return {};
    // Читаем на байт больше потолка: так видно, что файл обрезан, и об этом
    // можно сказать модели, а не молча отдать половину правил.
    QByteArray bytes = in.read(kRulesLimit + 1);
    bool truncated = bytes.size() > kRulesLimit;
    if (truncated) {
        bytes.truncate(kRulesLimit);
        // Режем по границе строки: половина строки в правилах хуже, чем
        // меньше строк.
        const int eol = bytes.lastIndexOf('\n');
        if (eol > 0)
            bytes.truncate(eol);
    }

    QString body = QString::fromUtf8(bytes).trimmed();
    if (truncated) {
        body += QStringLiteral("\n\n[правила обрезаны: файл AGENTS.md больше %1 КБ]")
                    .arg(kRulesLimit / 1024);
    }
    cache = Cache{file, modified, info.size(), body};
    return body;
}

} // namespace ProjectRules
