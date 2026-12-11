#include "lsp/DefinitionPeekModel.h"

#include <QDir>
#include <QFile>
#include <QHash>

#include <algorithm>

namespace {
// Потолок целей: «переименовать» на общем символе сервер отвечает десятками
// мест, а панель открывают, чтобы прочитать одно объявление.
constexpr int kMaxTargets = 50;
// Окно отрывка, когда сервер не сказал, где кончается объявление: пара строк
// выше цели (видно, к чему она относится) и полтора десятка ниже.
constexpr int kPreviewBefore = 2;
constexpr int kPreviewAfter = 14;
// Потолок отрывка: объявление на двести строк закрыло бы собой файл, ради
// которого панель и открыли.
constexpr int kPreviewMaxLines = 60;

// Путь от корня проекта, как в панели поиска и в «Ссылках». Файл вне корня
// («../чужое/a.cpp») остаётся абсолютным: сокращать его до «..» нечего.
QString shorten(const QString &path, const QString &root)
{
    if (root.isEmpty())
        return path;
    const QString relative = QDir(root).relativeFilePath(path);
    if (relative.isEmpty() || relative.startsWith(QLatin1String("..")))
        return path;
    return relative;
}
} // namespace

DefinitionPeekModel::DefinitionPeekModel(QObject *parent) : QObject(parent) {}

void DefinitionPeekModel::setResults(const QString &root, const QString &symbol,
                                     const QVariantList &locations)
{
    m_root = root;
    m_symbol = symbol;
    m_places.clear();
    m_targets.clear();
    m_preview.clear();
    m_previewNote.clear();
    m_note.clear();
    m_current = -1;

    // Один и тот же путь читается один раз на цель: сервер на общий символ
    // отвечает десятками мест в одном файле.
    QHash<QString, QStringList> fileLines;
    const auto linesOf = [&fileLines, this](const QString &path) {
        auto it = fileLines.constFind(path);
        if (it != fileLines.constEnd())
            return it.value();
        QStringList lines;
        const QString text = readFile(path);
        if (!text.isEmpty()) {
            lines = text.split(QLatin1Char('\n'));
            // Хвостовой перевод строки — не строка файла.
            if (!lines.isEmpty() && lines.last().isEmpty())
                lines.removeLast();
        }
        fileLines.insert(path, lines);
        return lines;
    };

    for (const QVariant &value : locations) {
        const QVariantMap entry = value.toMap();
        const QString path = entry.value(QStringLiteral("path")).toString();
        if (path.isEmpty())
            continue;

        Place place;
        place.path = path;
        place.line = entry.value(QStringLiteral("line")).toInt();
        place.character = entry.value(QStringLiteral("character")).toInt();
        place.endLine = entry.contains(QStringLiteral("endLine"))
                            ? entry.value(QStringLiteral("endLine")).toInt()
                            : -1;

        // Объявление и определение сервер нередко присылает одним и тем же
        // местом дважды: в списке оно должно быть одно.
        bool known = false;
        for (const Place &seen : m_places) {
            if (seen.path == place.path && seen.line == place.line
                && seen.character == place.character) {
                known = true;
                break;
            }
        }
        if (!known)
            m_places.append(place);
        if (m_places.size() >= kMaxTargets)
            break;
    }

    // Порядок сервера — порядок обхода им своего индекса: по файлу и строке
    // читать удобнее, и один и тот же ответ всегда выглядит одинаково.
    std::sort(m_places.begin(), m_places.end(), [](const Place &left, const Place &right) {
        if (left.path != right.path)
            return left.path < right.path;
        if (left.line != right.line)
            return left.line < right.line;
        return left.character < right.character;
    });

    for (const Place &place : m_places) {
        const QStringList lines = linesOf(place.path);
        m_targets.append(QVariantMap{
            {QStringLiteral("file"), shorten(place.path, m_root)},
            {QStringLiteral("path"), place.path},
            {QStringLiteral("line"), place.line + 1},
            {QStringLiteral("character"), place.character},
            {QStringLiteral("text"), lines.value(place.line).trimmed()},
        });
    }

    if (m_places.isEmpty()) {
        m_note = QStringLiteral("объявление не найдено");
    } else if (m_places.size() > 1) {
        // Целей несколько: панель говорит, что их столько, — иначе стрелка по
        // списку выглядела бы как переход по одному месту.
        m_note = QStringLiteral("мест — %1 (стрелки — между ними)").arg(m_places.size());
    }

    emit resultsChanged();
    setCurrent(0);
    // Пустой ответ: выбор всё равно сброшен, и панель должна это увидеть.
    if (m_places.isEmpty())
        emit currentChanged();
}

void DefinitionPeekModel::setNote(const QString &symbol, const QString &note)
{
    m_places.clear();
    m_targets.clear();
    m_preview.clear();
    m_previewNote.clear();
    m_symbol = symbol;
    m_note = note;
    const bool hadCurrent = m_current != -1;
    m_current = -1;

    emit resultsChanged();
    if (hadCurrent)
        emit currentChanged();
}

void DefinitionPeekModel::clear(const QString &symbol)
{
    setNote(symbol.isEmpty() ? m_symbol : symbol, QString());
}

void DefinitionPeekModel::setCurrent(int row)
{
    if (m_places.isEmpty()) {
        if (m_current == -1)
            return;
        m_current = -1;
        m_preview.clear();
        m_previewNote.clear();
        emit currentChanged();
        return;
    }
    const int clamped = qBound(0, row, int(m_places.size()) - 1);
    if (clamped == m_current)
        return;
    m_current = clamped;
    rebuildPreview();
    emit currentChanged();
}

void DefinitionPeekModel::step(int delta)
{
    if (m_places.isEmpty() || delta == 0)
        return;
    setCurrent((m_current < 0 ? 0 : m_current) + delta);
}

QString DefinitionPeekModel::file() const
{
    if (m_current < 0 || m_current >= m_targets.size())
        return QString();
    return m_targets.at(m_current).toMap().value(QStringLiteral("file")).toString();
}

int DefinitionPeekModel::line() const
{
    if (m_current < 0 || m_current >= m_places.size())
        return 0;
    return m_places.at(m_current).line + 1;
}

QString DefinitionPeekModel::readFile(const QString &path) const
{
    if (m_reader)
        return m_reader(path);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QString();
    return QString::fromUtf8(file.readAll());
}

void DefinitionPeekModel::rebuildPreview()
{
    m_preview.clear();
    m_previewNote.clear();
    if (m_current < 0 || m_current >= m_places.size())
        return;

    const Place &place = m_places.at(m_current);
    QStringList lines;
    const QString text = readFile(place.path);
    if (!text.isEmpty()) {
        lines = text.split(QLatin1Char('\n'));
        if (!lines.isEmpty() && lines.last().isEmpty())
            lines.removeLast();
    }
    // Файл могли удалить или не прочитать вовсе: пустой отрывок без объяснения
    // выглядел бы как «объявления нет».
    if (lines.isEmpty()) {
        m_previewNote = QStringLiteral("файл не читается");
        return;
    }
    if (place.line < 0 || place.line >= lines.size()) {
        m_previewNote = QStringLiteral("строки %1 в файле нет").arg(place.line + 1);
        return;
    }

    // Границы отрывка: чуть выше объявления и до конца объявления, если сервер
    // его дал; иначе — окно вниз от строки объявления.
    const int endLine = place.endLine >= place.line ? place.endLine : place.line + kPreviewAfter;
    const int first = qMax(0, place.line - kPreviewBefore);
    int last = qMin(qMax(place.line, endLine), int(lines.size()) - 1);
    if (last - first + 1 > kPreviewMaxLines)
        last = first + kPreviewMaxLines - 1;

    for (int i = first; i <= last; ++i) {
        m_preview.append(QVariantMap{
            {QStringLiteral("number"), i + 1},
            {QStringLiteral("text"), lines.at(i)},
            {QStringLiteral("target"), i == place.line},
        });
    }
}
