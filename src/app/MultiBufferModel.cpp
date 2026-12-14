#include "app/MultiBufferModel.h"

#include "ai/FileTools.h"

#include <QDir>
#include <QHash>
#include <QRegularExpression>
#include <QVariantList>
#include <QVariantMap>

#include <algorithm>

namespace {

// Сколько строк вокруг совпадения показывать: одна — тесно, десять — это уже
// чтение файла в буфер, а не обзор мест.
constexpr int kContext = 2;
// Потолки буфера: список мест для правки, а не файл. Двести участков по семь
// строк — уже полторы тысячи строк; больше в одном буфере не нужно.
constexpr int kMaxExcerpts = 200;
constexpr int kMaxLines = 4000;

QStringList splitLines(const QString &text)
{
    return text.split(QLatin1Char('\n'));
}

// Строки файла без хвостового пустого элемента: «a\nb\n» — это две строки, а
// не три; иначе окно участка показало бы пустую строку в конце файла, а правка
// добавила бы перевод строки, которого никто не просил.
QStringList effectiveLines(const QString &text)
{
    QStringList lines = splitLines(text);
    if (lines.size() > 1 && lines.last().isEmpty())
        lines.removeLast();
    return lines;
}

QString headerFor(const QString &relative, int line)
{
    return QStringLiteral("── %1:%2 ──").arg(relative).arg(line);
}

// Заголовок участка: «── путь:строка ──». Разбор — тем же правилом, каким
// заголовок собран; всё остальное в буфере — строки кода.
bool parseHeader(const QString &text, QString *relative, int *line)
{
    static const QRegularExpression re(QStringLiteral("^── (.+):(\\d+) ──$"));
    const QRegularExpressionMatch match = re.match(text);
    if (!match.hasMatch())
        return false;
    if (relative)
        *relative = match.captured(1);
    if (line)
        *line = match.captured(2).toInt();
    return true;
}

} // namespace

MultiBufferModel::MultiBufferModel(QObject *parent) : QObject(parent) {}

void MultiBufferModel::clear()
{
    if (m_excerpts.isEmpty() && m_title.isEmpty() && m_note.isEmpty())
        return;
    m_excerpts.clear();
    m_title.clear();
    m_note.clear();
    emit changed();
}

void MultiBufferModel::open(const QString &root, const QString &title, const QVector<Hit> &hits)
{
    m_root = root;
    m_title = title;
    m_note.clear();
    m_excerpts.clear();

    // Файл читается один раз, сколько бы совпадений в нём ни было: у поиска
    // их десяток на файл, и чтение с диска на каждое — та же работа, что
    // «Заменить в найденном» уже делает планом.
    struct Window
    {
        int first = 0;
        int last = 0;
    };
    QHash<QString, QStringList> files;      // абсолютный путь -> строки файла
    QHash<QString, QVector<Window>> windows;
    QStringList paths;

    for (const Hit &hit : hits) {
        if (hit.path.isEmpty() || hit.line <= 0)
            continue;
        if (!files.contains(hit.path)) {
            QString text;
            QString error;
            if (!CodeDocument::readDiskText(hit.path, &text, nullptr, nullptr, &error))
                continue; // нечитаемый файл пропускаем: остальные места всё равно видны
            files.insert(hit.path, effectiveLines(text));
            paths.append(hit.path);
        }
        const int count = int(files.value(hit.path).size());
        if (count == 0)
            continue;
        const int line = qBound(1, hit.line, count);
        windows[hit.path].append(Window{qMax(1, line - kContext), qMin(count, line + kContext)});
    }

    // Файлы — по пути, строки — по возрастанию: одинаковый поиск даёт
    // одинаковый буфер, а участки одного файла стоят подряд.
    std::sort(paths.begin(), paths.end(), [&root](const QString &left, const QString &right) {
        return QDir(root).relativeFilePath(left) < QDir(root).relativeFilePath(right);
    });

    bool truncated = false;
    int totalLines = 0;
    for (const QString &absolute : std::as_const(paths)) {
        QVector<Window> fileWindows = windows.value(absolute);
        std::sort(fileWindows.begin(), fileWindows.end(),
                  [](const Window &left, const Window &right) { return left.first < right.first; });

        // Пересекающиеся и стоящие вплотную окна склеиваются: две колонки на
        // один и тот же кусок файла — это не два места правки.
        QVector<Window> merged;
        for (const Window &window : std::as_const(fileWindows)) {
            if (!merged.isEmpty() && window.first <= merged.last().last + 1)
                merged.last().last = qMax(merged.last().last, window.last);
            else
                merged.append(window);
        }

        const QStringList lines = files.value(absolute);
        for (const Window &window : std::as_const(merged)) {
            const int count = window.last - window.first + 1;
            if (int(m_excerpts.size()) >= kMaxExcerpts || totalLines + count > kMaxLines) {
                truncated = true;
                break;
            }
            Excerpt excerpt;
            excerpt.absolute = absolute;
            excerpt.relative = QDir(root).relativeFilePath(absolute);
            excerpt.firstLine = window.first;
            excerpt.lines = lines.mid(window.first - 1, count);
            m_excerpts.append(excerpt);
            totalLines += count;
        }
        if (truncated)
            break;
    }

    if (m_excerpts.isEmpty()) {
        m_note = QStringLiteral("%1: нечего показать — мест для правки нет").arg(m_title);
        emit changed();
        return;
    }

    QStringList out;
    out.append(QStringLiteral("# Буфер правок: %1 — участков %2. Меняйте строки кода под "
                              "заголовками; заголовок «── путь:строка ──» не трогайте. "
                              "Ctrl+S запишет правки в файлы.")
                   .arg(m_title)
                   .arg(int(m_excerpts.size())));
    for (const Excerpt &excerpt : std::as_const(m_excerpts)) {
        out.append(headerFor(excerpt.relative, excerpt.firstLine));
        out.append(excerpt.lines);
    }

    if (!m_document)
        m_document = new CodeDocument(this);
    m_document->setDisplayName(m_title);
    const QString text = out.join(QLatin1Char('\n')) + QLatin1Char('\n');
    if (m_document->contents() != text)
        m_document->setFileContent(QString(), text);

    m_note = QStringLiteral("%1: участков %2 в файлах %3 · Ctrl+S запишет правки в файлы")
                 .arg(m_title)
                 .arg(int(m_excerpts.size()))
                 .arg(int(paths.size()));
    if (truncated)
        m_note += QStringLiteral(" · показаны не все");
    emit changed();
}

QString MultiBufferModel::save(QStringList *writtenPaths)
{
    if (writtenPaths)
        writtenPaths->clear();
    if (!m_document || m_excerpts.isEmpty())
        return QString();

    // Разбор буфера обратно на участки: заголовок открывает участок, всё до
    // следующего заголовка — его строки. Строки до первого заголовка —
    // пояснение, их не пишем и не проверяем.
    struct Section
    {
        QString relative;
        int line = 0;
        QStringList lines;
    };
    QVector<Section> sections;
    // Хвостовой пустой элемент — артефакт перевода строки в конце буфера, а не
    // строка последнего участка.
    for (const QString &raw : effectiveLines(m_document->contents())) {
        QString relative;
        int line = 0;
        if (parseHeader(raw, &relative, &line)) {
            Section section;
            section.relative = relative;
            section.line = line;
            sections.append(section);
            continue;
        }
        if (!sections.isEmpty())
            sections.last().lines.append(raw);
    }

    if (sections.size() != m_excerpts.size()) {
        return QStringLiteral("буфер правили: заголовков участков %1 вместо %2 — "
                              "ничего не записал")
            .arg(int(sections.size()))
            .arg(int(m_excerpts.size()));
    }
    for (int i = 0; i < int(sections.size()); ++i) {
        const Excerpt &excerpt = m_excerpts.at(i);
        if (sections.at(i).relative != excerpt.relative
            || sections.at(i).line != excerpt.firstLine) {
            return QStringLiteral("буфер правили: заголовок участка %1 не тот — ожидался «%2»")
                .arg(i + 1)
                .arg(headerFor(excerpt.relative, excerpt.firstLine));
        }
    }

    // План записи: по одной пачке правок на файл. Сначала проверяем всё в
    // памяти — отказ на середине оставил бы половину файлов переписанной.
    struct Plan
    {
        QString relative;
        QString absolute;
        QStringList diskLines;
        QVariantList edits;
    };
    QVector<Plan> plans;
    QHash<QString, int> planByFile;

    for (int i = 0; i < int(sections.size()); ++i) {
        const Excerpt &excerpt = m_excerpts.at(i);
        const Section &section = sections.at(i);
        if (section.lines == excerpt.lines)
            continue; // этот участок не меняли

        int planIndex = -1;
        const auto found = planByFile.constFind(excerpt.absolute);
        if (found != planByFile.constEnd()) {
            planIndex = found.value();
        } else {
            QString text;
            QString error;
            if (!CodeDocument::readDiskText(excerpt.absolute, &text, nullptr, nullptr, &error)) {
                return error.isEmpty()
                           ? QStringLiteral("не прочитался %1").arg(excerpt.relative)
                           : error;
            }
            Plan plan;
            plan.relative = excerpt.relative;
            plan.absolute = excerpt.absolute;
            plan.diskLines = splitLines(text);
            plans.append(plan);
            planIndex = int(plans.size()) - 1;
            planByFile.insert(excerpt.absolute, planIndex);
        }
        Plan &plan = plans[planIndex];

        // Файл на диске уже не тот, что при сборке буфера: правка легла бы на
        // чужие строки, поэтому отказ целиком, а не запись «примерно туда».
        for (int k = 0; k < int(excerpt.lines.size()); ++k) {
            const int diskIndex = excerpt.firstLine - 1 + k;
            if (diskIndex < 0 || diskIndex >= int(plan.diskLines.size())
                || plan.diskLines.at(diskIndex) != excerpt.lines.at(k)) {
                return QStringLiteral("%1 изменился на диске после сборки буфера — "
                                      "ничего не записал, соберите буфер заново")
                    .arg(excerpt.relative);
            }
        }

        const int firstIndex = excerpt.firstLine - 1;
        const int endIndex = firstIndex + int(excerpt.lines.size());
        // Правка доходит до конца файла без перевода строки — новый текст
        // тоже без него, иначе файл получил бы лишний перевод.
        const bool atFileEnd = endIndex >= int(plan.diskLines.size());
        QString newText;
        if (!section.lines.isEmpty()) {
            newText = section.lines.join(QLatin1Char('\n'));
            if (!atFileEnd)
                newText += QLatin1Char('\n');
        }
        // Диапазон — в координатах LSP (строки с нуля, как их ждёт
        // applyServerEdits): от начала первой строки участка до начала строки
        // сразу за ним.
        plan.edits.append(QVariantMap{
            {QStringLiteral("line"), firstIndex},
            {QStringLiteral("character"), 0},
            {QStringLiteral("endLine"), endIndex},
            {QStringLiteral("endCharacter"), 0},
            {QStringLiteral("newText"), newText},
        });
    }

    if (plans.isEmpty()) {
        // Буфер не меняли: писать нечего, а вкладка не должна остаться
        // «изменённой» из-за одной лишь сборки.
        m_document->markClean();
        m_note = QStringLiteral("%1: изменений нет — писать нечего").arg(m_title);
        emit changed();
        return QString();
    }

    QVariantList files;
    files.reserve(plans.size());
    for (const Plan &plan : std::as_const(plans)) {
        files.append(QVariantMap{
            {QStringLiteral("path"), plan.relative},
            {QStringLiteral("edits"), plan.edits},
        });
    }

    // Тот же путь записи, что у правок языкового сервера и быстрых правок
    // «Проблем»: границы проекта, BOM/CRLF и QSaveFile — одни на всех.
    FileTools::Context context{m_root, QStringLiteral("full"), {}};
    const FileTools::Result result = FileTools::applyServerEdits(context, files);
    if (!result.ok) {
        m_note = result.output.isEmpty() ? QStringLiteral("не удалось записать буфер")
                                         : result.output;
        emit changed();
        return m_note;
    }

    // Участки приняли новый текст, а следующие за изменённым уехали на
    // разницу строк — заголовки в буфере остались прежними, и без сдвига
    // следующее сохранение сверялось бы уже с чужими строками.
    const int before = int(m_excerpts.size());
    QString previousFile;
    int shift = 0;
    for (int i = 0; i < before; ++i) {
        Excerpt &excerpt = m_excerpts[i];
        if (excerpt.absolute != previousFile) {
            previousFile = excerpt.absolute;
            shift = 0;
        }
        const int was = int(excerpt.lines.size());
        excerpt.firstLine += shift;
        excerpt.lines = sections.at(i).lines;
        shift += int(excerpt.lines.size()) - was;
    }

    m_document->markClean();
    m_note = QStringLiteral("Буфер: %1").arg(result.output);
    if (writtenPaths)
        *writtenPaths = result.writtenPaths;
    emit changed();
    return QString();
}
