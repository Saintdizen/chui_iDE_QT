#include "ai/ChatFeedHtml.h"

#include <QBuffer>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QUrl>
#include <QVariantMap>
#include <utility>

namespace {

// Роли приходят из модели как «номер → имя», а искать их удобнее по имени:
// строк ленты много, и на каждой роль спрашивается по три-четыре раза.
QHash<QByteArray, int> invertedRoles(const QAbstractItemModel *model)
{
    QHash<QByteArray, int> out;
    if (!model)
        return out;
    const QHash<int, QByteArray> names = model->roleNames();
    for (auto it = names.cbegin(); it != names.cend(); ++it)
        out.insert(it.value(), it.key());
    return out;
}

// Экранирование одно на всю разметку: html блоков уже собран Markdown.cpp и
// приходит готовым, а текст, имена инструментов, пути и подписи кнопок —
// данные, и тегом стать не должны.
QString esc(const QString &text)
{
    return text.toHtmlEscaped();
}

// Тот же вид, что у ChatPanel::formatMs: до секунды — миллисекунды, дальше —
// секунды с одним знаком и запятой.
QString msText(int ms)
{
    if (ms <= 0)
        return QString();
    if (ms < 1000)
        return QString::number(ms) + QStringLiteral(" мс");
    return QString::number(ms / 1000.0, 'f', 1).replace(QLatin1Char('.'), QLatin1Char(',')) +
           QStringLiteral(" с");
}

QString attr(const QString &name, const QString &value)
{
    return QStringLiteral(" ") + name + QStringLiteral("=\"") + esc(value) + QStringLiteral("\"");
}

// Кнопка-действие: мост (ChatWebFeed.qml) ловит клик по data-act и зовёт
// метод контроллера. row — номер строки контроллера (sourceRow), не модели:
// лента перевёрнута и группируется, а контроллер адресует записи по своим.
QString actButton(const QString &act, int row, const QString &inner,
                  const QString &extraClass = QString(), const QString &data = QString(),
                  const QString &title = QString())
{
    QString out = QStringLiteral("<button class=\"act");
    if (!extraClass.isEmpty())
        out += QLatin1Char(' ') + extraClass;
    out += QStringLiteral("\" data-act=\"") + act + QStringLiteral("\" data-row=\"") +
           QString::number(row) + QLatin1Char('"');
    if (!data.isEmpty())
        out += data;
    // Подписи у кнопок нет — что она делает, говорит всплывающая подсказка.
    if (!title.isEmpty())
        out += attr(QStringLiteral("title"), title);
    out += QLatin1Char('>') + inner + QStringLiteral("</button>");
    return out;
}

} // namespace

// Значок инструмента: имя → файл в :/icons. Правило было в qml/ui/ToolIcon.qml
// (значок рисовала QML-лента), переехало сюда — разметку теперь собирает этот
// файл. Незнакомый инструмент получает общий знак: карточка без значка ломала
// бы шапку сильнее, чем неточный значок.
QString ChatFeedHtml::iconFileForTool(const QString &tool)
{
    static const QHash<QString, QString> files = {
        {QStringLiteral("list_dir"), QStringLiteral("tool-list-dir.svg")},
        {QStringLiteral("read_file"), QStringLiteral("tool-read-file.svg")},
        {QStringLiteral("read_files"), QStringLiteral("tool-read-files.svg")},
        {QStringLiteral("file_skeleton"), QStringLiteral("tool-file-skeleton.svg")},
        {QStringLiteral("search_text"), QStringLiteral("tool-search-text.svg")},
        {QStringLiteral("find_symbol"), QStringLiteral("tool-find-symbol.svg")},
        {QStringLiteral("find_references"), QStringLiteral("tool-find-references.svg")},
        {QStringLiteral("call_hierarchy"), QStringLiteral("tool-call-hierarchy.svg")},
        {QStringLiteral("diagnostics"), QStringLiteral("tool-diagnostics.svg")},
        {QStringLiteral("edit_file"), QStringLiteral("tool-edit-file.svg")},
        {QStringLiteral("write_file"), QStringLiteral("tool-write-file.svg")},
        {QStringLiteral("delete_file"), QStringLiteral("tool-delete-file.svg")},
        {QStringLiteral("move_file"), QStringLiteral("tool-move-file.svg")},
        {QStringLiteral("rename_symbol"), QStringLiteral("tool-rename-symbol.svg")},
        {QStringLiteral("code_action"), QStringLiteral("tool-code-action.svg")},
        {QStringLiteral("run_command"), QStringLiteral("tool-run-command.svg")},
        {QStringLiteral("test_command"), QStringLiteral("tool-test-command.svg")},
        {QStringLiteral("git_diff"), QStringLiteral("tool-git-diff.svg")},
        {QStringLiteral("web_fetch"), QStringLiteral("tool-web-fetch.svg")},
        {QStringLiteral("web_answer"), QStringLiteral("tool-web-answer.svg")},
        {QStringLiteral("browser"), QStringLiteral("tool-browser.svg")},
        {QStringLiteral("ask_user"), QStringLiteral("tool-ask-user.svg")},
    };
    const auto it = files.constFind(tool);
    return it == files.constEnd() ? QStringLiteral("tool-generic.svg") : it.value();
}

// Значок в разметке: пустой span, форму ему даёт CSS-маска из файла значка,
// цвет — currentColor, то есть тот же, что у подписи рядом (у QML-значков это
// делал MultiEffect).
QString ChatFeedHtml::iconHtml(const QString &file, bool accent)
{
    const QString name = file.endsWith(QLatin1String(".svg")) ? file.left(file.size() - 4) : file;
    return QStringLiteral("<span class=\"ico ico-") + name +
           (accent ? QStringLiteral(" accent") : QString()) + QStringLiteral("\"></span>");
}

// Файлы значков — белый контур на сетке 24×24: цвет им отдаёт не файл, а
// маска. Содержимое SVG кладётся в страницу data-URL'ом (base64 — чтобы не
// возиться с экранированием): странице не нужны ни ресурсы, ни лишние запросы.
QString ChatFeedHtml::iconCss()
{
    static const QString css = [] {
        const QStringList files = {
            QStringLiteral("tool-ask-user.svg"),
            QStringLiteral("tool-browser.svg"),
            QStringLiteral("tool-call-hierarchy.svg"),
            QStringLiteral("tool-code-action.svg"),
            QStringLiteral("tool-delete-file.svg"),
            QStringLiteral("tool-diagnostics.svg"),
            QStringLiteral("tool-edit-file.svg"),
            QStringLiteral("tool-file-skeleton.svg"),
            QStringLiteral("tool-find-references.svg"),
            QStringLiteral("tool-find-symbol.svg"),
            QStringLiteral("tool-generic.svg"),
            QStringLiteral("tool-git-diff.svg"),
            QStringLiteral("tool-list-dir.svg"),
            QStringLiteral("tool-move-file.svg"),
            QStringLiteral("tool-read-file.svg"),
            QStringLiteral("tool-read-files.svg"),
            QStringLiteral("tool-rename-symbol.svg"),
            QStringLiteral("tool-run-command.svg"),
            QStringLiteral("tool-search-text.svg"),
            QStringLiteral("tool-test-command.svg"),
            QStringLiteral("tool-write-file.svg"),
            QStringLiteral("tool-web-answer.svg"),
            QStringLiteral("tool-web-fetch.svg"),
            QStringLiteral("pill-bulb.svg"),
            QStringLiteral("pill-check.svg"),
            QStringLiteral("pill-copy.svg"),
            QStringLiteral("pill-edit.svg"),
            QStringLiteral("pill-goto.svg"),
            QStringLiteral("pill-retry.svg"),
            QStringLiteral("pill-undo.svg"),
        };
        QString out = QStringLiteral(
            ".ico { display: inline-block; flex: none; width: 12px; height: 12px;\n"
            "    background-color: currentColor; -webkit-mask-repeat: no-repeat;\n"
            "    mask-repeat: no-repeat; -webkit-mask-position: center; mask-position: center;\n"
            "    -webkit-mask-size: contain; mask-size: contain; }\n"
            "/* Идущий вызов и живые размышления — акцентом, как у QML-значков: */\n"
            ".ico.accent { color: var(--accent); }\n");
        for (const QString &file : files) {
            QFile svg(QStringLiteral(":/icons/") + file);
            if (!svg.open(QIODevice::ReadOnly))
                continue;
            const QString url = QStringLiteral("url(data:image/svg+xml;base64,") +
                                QString::fromLatin1(svg.readAll().toBase64()) + QLatin1Char(')');
            const QString name = file.left(file.size() - 4);
            out += QStringLiteral(".ico-") + name + QStringLiteral(" { -webkit-mask-image: ") +
                   url + QStringLiteral("; mask-image: ") + url + QStringLiteral("; }\n");
        }
        return out;
    }();
    return css;
}

// Дифф приходит строками «+ добавлено / - удалено / @@ хунк». Красим построчно:
// в моноширинном блоке цвет читается быстрее, чем значок в начале строки.
QString diffHtml(const QString &diff)
{
    QString out;
    const QStringList lines = diff.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QString cls = line.startsWith(QLatin1Char('+'))      ? QStringLiteral("add")
                            : line.startsWith(QLatin1Char('-'))    ? QStringLiteral("del")
                            : line.startsWith(QLatin1String("@@")) ? QStringLiteral("hunk")
                                                                   : QStringLiteral("ctx");
        out += QStringLiteral("<span class=\"d-") + cls + QStringLiteral("\">") + esc(line) +
               QStringLiteral("</span>\n");
    }
    return out;
}

ChatFeedHtml::ChatFeedHtml(QObject *parent) : QObject(parent)
{
    // Токены ответа приходят чаще, чем нужно перерисовывать страницу: копим их
    // и отдаём одним пакетом. Задержка на глаз не видна, а сборка строк за тик
    // — одна, а не тридцать.
    m_timer.setSingleShot(true);
    // 16 мс — кадр 60 Гц: стрим доезжает без задержки, а сборка строк идёт
    // раз в кадр, а не по токену.
    m_timer.setInterval(16);
    connect(&m_timer, &QTimer::timeout, this, &ChatFeedHtml::flush);
}

void ChatFeedHtml::setSource(QAbstractItemModel *source)
{
    if (m_source == source)
        return;
    if (m_source)
        m_source->disconnect(this);
    m_source = source;
    m_full = true;
    m_dirtyRows.clear();
    if (m_source) {
        connect(m_source, &QAbstractItemModel::rowsInserted, this, &ChatFeedHtml::invalidate);
        connect(m_source, &QAbstractItemModel::rowsRemoved, this, &ChatFeedHtml::invalidate);
        connect(m_source, &QAbstractItemModel::rowsMoved, this, &ChatFeedHtml::invalidate);
        connect(m_source, &QAbstractItemModel::modelReset, this, &ChatFeedHtml::invalidate);
        connect(m_source, &QAbstractItemModel::layoutChanged, this, &ChatFeedHtml::invalidate);
        // dataChanged приходит на каждую правку строки (во время ответа — на
        // каждый токен), поэтому запоминаем только номер строки: пересоберём
        // её одну, а не всю ленту.
        connect(m_source, &QAbstractItemModel::dataChanged, this,
                [this](const QModelIndex &topLeft, const QModelIndex &bottomRight) {
                    if (topLeft.parent().isValid())
                        return;
                    const int last = qMin(bottomRight.row(), m_source->rowCount() - 1);
                    for (int row = qMax(0, topLeft.row()); row <= last; ++row)
                        m_dirtyRows.insert(row);
                    schedule();
                });
    }
    emit sourceChanged();
    schedule();
}

void ChatFeedHtml::setDensity(const QString &density)
{
    if (m_density == density)
        return;
    m_density = density;
    emit densityChanged();
}

void ChatFeedHtml::schedule()
{
    if (!m_source)
        return;
    if (!m_timer.isActive())
        m_timer.start();
}

void ChatFeedHtml::pageReloaded()
{
    // Документ собирался раньше, чем страница догрузилась: строки, приехавшие
    // за время загрузки, в него не попали, а их sync страница не слышала.
    // Поэтому «показано ничего» — и следующий flush пришлёт всё разом.
    m_sent.clear();
    m_order.clear();
    m_full = true;
    flush();
}

QVariant ChatFeedHtml::role(const QModelIndex &index, const QHash<QByteArray, int> &roles,
                            const char *name)
{
    const int id = roles.value(QByteArray(name), -1);
    if (id < 0)
        return QVariant();
    return index.data(id);
}

QString ChatFeedHtml::rowId(const QModelIndex &index, const QHash<QByteArray, int> &roles) const
{
    return QStringLiteral("r") + QString::number(role(index, roles, "sourceRow").toInt());
}

// Подпись содержимого строки: дешёвая (без сборки html) сводка того, что
// видно на странице. Совпала — пересобирать разметку не надо. Блоки ответа
// уже посчитаны моделью (ChatController держит их в записи), поэтому в подписи
// только их число: текст абзаца меняется каждый токен и ловится хешем текста.
QString ChatFeedHtml::rowSignature(const QModelIndex &index,
                                   const QHash<QByteArray, int> &roles) const
{
    const QString kind = role(index, roles, "kind").toString();
    const QString text = role(index, roles, "text").toString();
    QString sig = kind + QLatin1Char('|') + QString::number(text.size()) + QLatin1Char(':') +
                  QString::number(qHash(text, 0));
    sig += QLatin1Char('|') + QString::number(role(index, roles, "pending").toBool());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "truncated").toBool());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "blocks").toList().size());
    const QVariantList chips = role(index, roles, "attachments").toList();
    sig += QLatin1Char('|') + QString::number(chips.size());
    for (const QVariant &value : chips) {
        const QVariantMap chip = value.toMap();
        sig += QLatin1Char(';') + chip.value(QStringLiteral("name")).toString() + QLatin1Char('@') +
               chip.value(QStringLiteral("previewUrl")).toString();
    }

    if (kind == QLatin1String("prompt")) {
        sig += QLatin1Char('|') + role(index, roles, "promptAnswer").toString();
        sig += QLatin1Char('|') + QString::number(role(index, roles, "promptAnswered").toBool());
        sig += QLatin1Char('|') + QString::number(role(index, roles, "promptApproval").toBool());
        sig += QLatin1Char('|') + QString::number(role(index, roles, "promptCountdown").toInt());
        sig +=
            QLatin1Char('|') + QString::number(role(index, roles, "promptOptions").toList().size());
        return sig;
    }

    // Шаг рисуется лестницей ступеней (роль stepModel), поэтому в подписи —
    // подписи всех его строк.
    if (kind == QLatin1String("tool") || kind == QLatin1String("thinking")) {
        if (QAbstractItemModel *step = qobject_cast<QAbstractItemModel *>(
                role(index, roles, "stepModel").value<QObject *>())) {
            const QHash<QByteArray, int> stepRoles = invertedRoles(step);
            sig += QLatin1Char('#') + QString::number(step->rowCount());
            sig += QLatin1Char('|') + QString::number(role(index, roles, "stepQuiet").toBool());
            for (int row = 0; row < step->rowCount(); ++row)
                sig += QLatin1Char(';') + rowSignature(step->index(row, 0), stepRoles);
            return sig;
        }
    }

    // Карточка вызова: шапка, раскрытость, дифф и цели — всё, что рисуется.
    const QString diff = role(index, roles, "toolDiff").toString();
    sig += QLatin1Char('|') + role(index, roles, "toolName").toString();
    sig += QLatin1Char('|') + role(index, roles, "toolSummary").toString();
    sig += QLatin1Char('|') + QString::number(role(index, roles, "toolMs").toInt());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "toolOk").toBool());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "toolExpanded").toBool());
    sig += QLatin1Char('|') + role(index, roles, "toolUndo").toString();
    sig += QLatin1Char('|') + QString::number(diff.size()) + QLatin1Char(':') +
           QString::number(qHash(diff, 0));
    sig += QLatin1Char('|') + QString::number(role(index, roles, "toolTargets").toList().size());
    const QString thinking = role(index, roles, "thinking").toString();
    sig += QLatin1Char('|') + QString::number(thinking.size()) + QLatin1Char(':') +
           QString::number(qHash(thinking, 0));
    sig += QLatin1Char('|') + QString::number(role(index, roles, "thinkingMs").toInt());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "thinkingExpanded").toBool());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "groupSize").toInt());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "groupFirst").toBool());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "groupExpanded").toBool());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "groupOk").toBool());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "groupMs").toInt());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "groupPending").toBool());
    return sig;
}

// Миниатюра картинки-вложения data-URL-ом: страница живёт на chui:// и file:// не
// откроет, поэтому 40×40 превью едет в самой разметке (в двойном размере —
// чтобы на HiDPI не мылилась). Имя файла у чипа — "name": так его кладёт
// ChatController::attachmentChips. Результат кэшируется по url: миниатюра
// собирается один раз и не пересобирается на каждой правке вёрстки.
QString ChatFeedHtml::thumbUrl(const QString &fileUrl) const
{
    const auto cached = m_thumbs.constFind(fileUrl);
    if (cached != m_thumbs.constEnd())
        return cached.value();
    QString data;
    const QUrl url(fileUrl);
    const QString path = url.isLocalFile() ? url.toLocalFile() : fileUrl;
    QImage image(path);
    if (!image.isNull()) {
        const int side = 80;
        QImage thumb =
            image.scaled(side, side, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
        // PreserveAspectCrop: лишнее срезаем по центру, чип квадратный.
        thumb = thumb.copy((thumb.width() - side) / 2, (thumb.height() - side) / 2, side, side);
        QByteArray bytes;
        QBuffer buffer(&bytes);
        if (buffer.open(QIODevice::WriteOnly) && thumb.save(&buffer, "PNG"))
            data = QStringLiteral("data:image/png;base64,") + QString::fromLatin1(bytes.toBase64());
    }
    m_thumbs.insert(fileUrl, data);
    return data;
}

QString ChatFeedHtml::attachmentsHtml(const QVariantList &chips) const
{
    if (chips.isEmpty())
        return QString();
    QString out = QStringLiteral("<div class=\"chips\">");
    for (const QVariant &value : chips) {
        const QVariantMap chip = value.toMap();
        const QString name = chip.value(QStringLiteral("name")).toString();
        const QString url = chip.value(QStringLiteral("previewUrl")).toString();
        // Картинка — миниатюрой 40×40, как в QML-чипе вложения: файл — пилюлей
        // с именем. Миниатюры нет (файл не читается) — показываем хотя бы имя.
        const QString thumb = url.isEmpty() ? QString() : thumbUrl(url);
        if (thumb.isEmpty()) {
            out += QStringLiteral("<span class=\"chip\">") + esc(name) + QStringLiteral("</span>");
            continue;
        }
        // Клик открывает превью панели по оригиналу: страница файлов не читает,
        // поэтому кнопка несёт готовый url, а сама миниатюра уже внутри.
        out += actButton(QStringLiteral("preview"), 0,
                         QStringLiteral("<img class=\"th\" src=\"") + thumb +
                             QStringLiteral("\" alt=\"\">"),
                         QStringLiteral("chip thumb"), attr(QStringLiteral("data-url"), url), name);
    }
    out += QStringLiteral("</div>");
    return out;
}

QString ChatFeedHtml::blocksHtml(const QVariantList &blocks) const
{
    QString out;
    for (const QVariant &value : blocks) {
        const QVariantMap block = value.toMap();
        const QString kind = block.value(QStringLiteral("kind")).toString();
        const QString html = block.value(QStringLiteral("html")).toString();

        if (kind == QLatin1String("text")) {
            out += QStringLiteral("<p class=\"p\">") + html + QStringLiteral("</p>");
        } else if (kind == QLatin1String("heading")) {
            const int level = qBound(1, block.value(QStringLiteral("level")).toInt(), 6);
            out += QStringLiteral("<h%1 class=\"h\">%2</h%1>").arg(level).arg(html);
        } else if (kind == QLatin1String("quote")) {
            out += QStringLiteral("<blockquote class=\"quote\">") + html +
                   QStringLiteral("</blockquote>");
        } else if (kind == QLatin1String("rule")) {
            out += QStringLiteral("<hr class=\"rule\">");
        } else if (kind == QLatin1String("code")) {
            const QString lang = block.value(QStringLiteral("lang")).toString();
            out += QStringLiteral("<div class=\"code\">");
            if (!lang.isEmpty())
                out +=
                    QStringLiteral("<span class=\"lang\">") + esc(lang) + QStringLiteral("</span>");
            out += QStringLiteral(
                       "<button class=\"act copy\" data-act=\"copy\" title=\"копировать\">") +
                   iconHtml(QStringLiteral("pill-copy.svg")) + QStringLiteral("</button>");
            out += QStringLiteral("<pre>") + html + QStringLiteral("</pre></div>");
        } else if (kind == QLatin1String("item")) {
            const int depth = block.value(QStringLiteral("depth")).toInt();
            out += QStringLiteral("<div class=\"item\" style=\"margin-left:") +
                   QString::number(depth * 12) + QStringLiteral("px\">");
            out += QStringLiteral("<span class=\"marker\">") +
                   esc(block.value(QStringLiteral("marker")).toString()) +
                   QStringLiteral("</span>");
            out += QStringLiteral("<span class=\"it\">") + html + QStringLiteral("</span></div>");
        } else if (kind == QLatin1String("table")) {
            // Ячейки приходят уже готовым html из Markdown::blocks (inlineHtml):
            // это единственный источник блоков table, и таблица здесь не
            // экранируется повторно — иначе <b> внутри ячейки стал бы текстом.
            const QVariantList header = block.value(QStringLiteral("header")).toList();
            const QVariantList rows = block.value(QStringLiteral("rows")).toList();
            out += QStringLiteral("<div class=\"tableWrap\"><table class=\"md\">");
            if (!header.isEmpty()) {
                out += QStringLiteral("<thead><tr>");
                for (const QVariant &cell : header)
                    out += QStringLiteral("<th>") + cell.toString() + QStringLiteral("</th>");
                out += QStringLiteral("</tr></thead>");
            }
            out += QStringLiteral("<tbody>");
            for (const QVariant &rowValue : rows) {
                out += QStringLiteral("<tr>");
                for (const QVariant &cell : rowValue.toList())
                    out += QStringLiteral("<td>") + cell.toString() + QStringLiteral("</td>");
                out += QStringLiteral("</tr>");
            }
            out += QStringLiteral("</tbody></table></div>");
        }
    }
    return out;
}

// Карточка вопроса агента: текст, готовые варианты, ответ или «ждёт ответа».
QString ChatFeedHtml::promptHtml(const QModelIndex &index,
                                 const QHash<QByteArray, int> &roles) const
{
    const QString question = role(index, roles, "text").toString();
    const QStringList options = role(index, roles, "promptOptions").toStringList();
    const bool answered = role(index, roles, "promptAnswered").toBool();
    const QString answer = role(index, roles, "promptAnswer").toString();
    const bool approval = role(index, roles, "promptApproval").toBool();
    const int countdown = role(index, roles, "promptCountdown").toInt();
    const int row = role(index, roles, "sourceRow").toInt();

    QString out = QStringLiteral("<div class=\"card prompt");
    if (answered)
        out += QStringLiteral(" answered");
    out += QStringLiteral("\"><div class=\"cardHead\"><span class=\"title\">Вопрос</span>");
    if (countdown > 0 && !answered)
        out += QStringLiteral("<span class=\"meta\">") + QString::number(countdown) +
               QStringLiteral(" с</span>");
    out += QStringLiteral("</div><div class=\"cardBody\"><p class=\"p\">") + esc(question) +
           QStringLiteral("</p>");
    if (answered) {
        out += QStringLiteral("<p class=\"line\">→ ") +
               esc(answer.isEmpty() ? QStringLiteral("без ответа") : answer) +
               QStringLiteral("</p>");
    } else if (!options.isEmpty()) {
        out += QStringLiteral("<div class=\"options\">");
        for (const QString &option : options)
            out += actButton(QStringLiteral("answer"), row, esc(option), QStringLiteral("option"),
                             attr(QStringLiteral("data-value"), option));
        out += QStringLiteral("</div>");
    } else {
        out += QStringLiteral("<p class=\"line\">Ответьте в поле ввода.</p>");
    }
    if (approval && !answered)
        out += QStringLiteral("<p class=\"line\">Нужно подтверждение.</p>");
    out += QStringLiteral("</div></div>");
    return out;
}

// Одна ступень шага: карточка размышлений, карточка вызова или сводка группы.
QString ChatFeedHtml::stepRowHtml(const QModelIndex &index, const QHash<QByteArray, int> &roles,
                                  bool member) const
{
    const QString kind = role(index, roles, "kind").toString();
    const int row = role(index, roles, "sourceRow").toInt();
    const int groupSize = role(index, roles, "groupSize").toInt();
    const bool groupFirst = role(index, roles, "groupFirst").toBool();
    const bool groupExpanded = role(index, roles, "groupExpanded").toBool();
    const bool groupOk = role(index, roles, "groupOk").toBool();
    const int groupMs = role(index, roles, "groupMs").toInt();
    const bool groupPending = role(index, roles, "groupPending").toBool();

    // Группа вызовов (TASKS.md, P6): подряд идущие вызовы — одна сводка,
    // раскрытая показывает под собой свои карточки.
    if (groupSize > 1 && !member) {
        if (!groupFirst)
            return QString(); // остальных членов группы рисует голова
        // Номера строк всей группы: поиск по переписке находит совпадение
        // в любой из них, а карточка одна — обводка ляжет на неё.
        QString srcRows = QString::number(row);
        const int groupKey = role(index, roles, "groupKey").toInt();
        for (int i = index.row() + 1; i < index.model()->rowCount(); ++i) {
            const QModelIndex sibling = index.model()->index(i, 0);
            if (role(sibling, roles, "groupKey").toInt() != groupKey)
                break;
            srcRows +=
                QLatin1Char(' ') + QString::number(role(sibling, roles, "sourceRow").toInt());
        }
        QString out = QStringLiteral("<div class=\"group\"><div class=\"card groupCard");
        if (groupExpanded)
            out += QStringLiteral(" expanded");
        out += QStringLiteral("\" data-src=\"") + srcRows + QStringLiteral("\">");
        QString head = QStringLiteral("<span class=\"chevron\"></span><span class=\"status");
        if (groupPending)
            head += QStringLiteral(" pending");
        else if (!groupOk)
            head += QStringLiteral(" fail");
        head += QStringLiteral("\"></span><span class=\"name\">") + QString::number(groupSize) +
                QStringLiteral(" вызовов</span><span class=\"meta\">") + esc(msText(groupMs)) +
                QStringLiteral("</span>");
        out += actButton(QStringLiteral("group"), row, head, QStringLiteral("head"));
        out += QStringLiteral("</div>");
        if (groupExpanded) {
            // Члены группы — соседние строки шага с тем же ключом: ключ и есть
            // sourceRow головы (ChatFeedModel::GroupKeyRole).
            const QAbstractItemModel *model = index.model();
            out += QStringLiteral("<div class=\"groupBody\">");
            for (int i = index.row() + 1; i < model->rowCount(); ++i) {
                const QModelIndex sibling = model->index(i, 0);
                if (role(sibling, roles, "groupKey").toInt() != groupKey)
                    break;
                out += stepRowHtml(sibling, roles, true);
            }
            out += QStringLiteral("</div>");
        }
        out += QStringLiteral("</div>");
        return out;
    }

    if (kind == QLatin1String("thinking")) {
        const bool expanded = role(index, roles, "thinkingExpanded").toBool();
        const bool thinkingPending = role(index, roles, "pending").toBool();
        QString out = QStringLiteral("<div class=\"card thinkCard");
        if (expanded)
            out += QStringLiteral(" expanded");
        out += QStringLiteral("\" data-src=\"") + QString::number(row) + QStringLiteral("\">");
        // Шапка та же, что у карточки вызова: [лампа] [Размышления] [время]
        // [шеврон]; лампа горит акцентом, пока модель думает.
        QString head = QStringLiteral("<span class=\"chevron\"></span>") +
                       iconHtml(QStringLiteral("pill-bulb.svg"), thinkingPending) +
                       QStringLiteral("<span class=\"name\">Размышления</span>");
        const QString ms = msText(role(index, roles, "thinkingMs").toInt());
        if (!ms.isEmpty())
            head += QStringLiteral("<span class=\"meta\">") + esc(ms) + QStringLiteral("</span>");
        out += actButton(QStringLiteral("thinking"), row, head, QStringLiteral("head"));
        if (expanded) {
            const QString thinking = role(index, roles, "thinking").toString();
            out += QStringLiteral("<div class=\"cardBody\"><pre class=\"think\">") + esc(thinking) +
                   QStringLiteral("</pre></div>");
        }
        out += QStringLiteral("</div>");
        return out;
    }

    // Карточка вызова инструмента.
    const bool expanded = role(index, roles, "toolExpanded").toBool();
    const bool ok = role(index, roles, "toolOk").toBool();
    const bool pending = role(index, roles, "pending").toBool();
    const QString name = role(index, roles, "toolName").toString();
    const QString summary = role(index, roles, "toolSummary").toString();
    const QString undo = role(index, roles, "toolUndo").toString();
    const QString diff = role(index, roles, "toolDiff").toString();
    const QVariantList targets = role(index, roles, "toolTargets").toList();

    QString out = QStringLiteral("<div class=\"card toolCard");
    if (expanded)
        out += QStringLiteral(" expanded");
    out += QStringLiteral("\" data-src=\"") + QString::number(row) + QStringLiteral("\">");
    // [значок инструмента] [имя] [подпись] [время] [статус] [шеврон]: значок
    // у каждого вызова свой, у идущего — акцентом, у остальных приглушённый.
    QString head = QStringLiteral("<span class=\"chevron\"></span>") +
                   iconHtml(iconFileForTool(name), pending) +
                   QStringLiteral("<span class=\"status");
    if (pending)
        head += QStringLiteral(" pending");
    else if (!ok)
        head += QStringLiteral(" fail");
    head += QStringLiteral("\"></span><span class=\"name\">") +
            esc(name.isEmpty() ? QStringLiteral("инструмент") : name) + QStringLiteral("</span>");
    if (!summary.isEmpty())
        head +=
            QStringLiteral("<span class=\"summary\">") + esc(summary) + QStringLiteral("</span>");
    const QString ms = msText(role(index, roles, "toolMs").toInt());
    if (!ms.isEmpty())
        head += QStringLiteral("<span class=\"meta\">") + esc(ms) + QStringLiteral("</span>");
    out += actButton(QStringLiteral("tool"), row, head, QStringLiteral("head"));

    if (expanded) {
        out += QStringLiteral("<div class=\"cardBody\">");
        const QString text = role(index, roles, "text").toString();
        const QVariantList blocks = role(index, roles, "blocks").toList();
        if (!blocks.isEmpty())
            out += QStringLiteral("<div class=\"mdBody\">") + blocksHtml(blocks) +
                   QStringLiteral("</div>");
        else if (!text.isEmpty())
            out += QStringLiteral("<pre class=\"out\">") + esc(text) + QStringLiteral("</pre>");
        if (!diff.isEmpty())
            out +=
                QStringLiteral("<pre class=\"diff\">") + diffHtml(diff) + QStringLiteral("</pre>");
        if (!targets.isEmpty()) {
            out += QStringLiteral("<div class=\"targets\">");
            for (const QVariant &value : targets) {
                const QVariantMap target = value.toMap();
                const QString path = target.value(QStringLiteral("path")).toString();
                const QString label = target.value(QStringLiteral("label")).toString();
                const int line = target.value(QStringLiteral("line")).toInt();
                out += actButton(QStringLiteral("open"), row,
                                 iconHtml(QStringLiteral("pill-goto.svg")) +
                                     QStringLiteral("<span class=\"lbl\">") + esc(label) +
                                     QStringLiteral("</span>"),
                                 QStringLiteral("target"),
                                 attr(QStringLiteral("data-path"), path) +
                                     attr(QStringLiteral("data-line"), QString::number(line)));
            }
            out += QStringLiteral("</div>");
        }
        if (!undo.isEmpty()) {
            out += QStringLiteral("<div class=\"actions\">");
            out +=
                actButton(QStringLiteral("accept"), row, iconHtml(QStringLiteral("pill-check.svg")),
                          QStringLiteral("pill"), QString(), QStringLiteral("Оставить"));
            out += actButton(
                QStringLiteral("revert"), row, iconHtml(QStringLiteral("pill-undo.svg")),
                QStringLiteral("pill danger"), QString(), QStringLiteral("Вернуть как было"));
            out += QStringLiteral("</div>");
        }
        out += QStringLiteral("</div>");
    }
    out += QStringLiteral("</div>");
    return out;
}

// Строка-шаг: у ChatFeedModel подряд идущие вызовы и размышления свёрнуты в
// одну строку с прокси-моделью ступеней (роль stepModel).
QString ChatFeedHtml::stepHtml(QAbstractItemModel *step) const
{
    const QHash<QByteArray, int> roles = invertedRoles(step);
    QString out = QStringLiteral("<div class=\"step\">");
    for (int row = 0; row < step->rowCount(); ++row)
        out += stepRowHtml(step->index(row, 0), roles);
    out += QStringLiteral("</div>");
    return out;
}

QString ChatFeedHtml::rowHtml(const QModelIndex &index, const QHash<QByteArray, int> &roles) const
{
    // Шаг (лестница вызовов и размышлений) — это строки вида tool/thinking:
    // ступени лежат в отдельной прокси-модели (роль stepModel). У всех прочих
    // строк роль stepModel тоже есть — в ней та же запись одна, — поэтому
    // смотрим сперва на вид.
    const QString kind = role(index, roles, "kind").toString();
    if (kind == QLatin1String("tool") || kind == QLatin1String("thinking")) {
        if (QAbstractItemModel *step = qobject_cast<QAbstractItemModel *>(
                role(index, roles, "stepModel").value<QObject *>()))
            return stepHtml(step);
    }
    if (kind == QLatin1String("prompt"))
        return promptHtml(index, roles);

    const int row = role(index, roles, "sourceRow").toInt();
    const QString text = role(index, roles, "text").toString();
    const QVariantList blocks = role(index, roles, "blocks").toList();
    const QVariantList chips = role(index, roles, "attachments").toList();
    const bool truncated = role(index, roles, "truncated").toBool();

    QString body;
    if (!blocks.isEmpty())
        body = blocksHtml(blocks);
    else if (!text.isEmpty())
        body = QStringLiteral("<p class=\"p\">") +
               esc(text).replace(QLatin1Char('\n'), QStringLiteral("<br>")) +
               QStringLiteral("</p>");

    if (kind == QLatin1String("user")) {
        // Свой вопрос — облачко у правого края (--bubble в pageCss).
        QString out = QStringLiteral("<div class=\"wrap own\"><div class=\"bubble\">") + body +
                      attachmentsHtml(chips) + QStringLiteral("</div>");
        // Строка действий под пузырём: копировать, править, ещё раз — три
        // кнопки-значка в размер пилюль композера. Подписи у них нет: про
        // действие говорит всплывающая подсказка.
        out += QStringLiteral("<div class=\"actions\">");
        out += actButton(QStringLiteral("copyQuestion"), row,
                         iconHtml(QStringLiteral("pill-copy.svg")), QString(), QString(),
                         QStringLiteral("копировать"));
        out += actButton(QStringLiteral("edit"), row, iconHtml(QStringLiteral("pill-edit.svg")),
                         QString(), QString(), QStringLiteral("править"));
        out += actButton(QStringLiteral("retry"), row, iconHtml(QStringLiteral("pill-retry.svg")),
                         QString(), QString(), QStringLiteral("ещё раз"));
        out += QStringLiteral("</div></div>");
        return out;
    }

    QString cls;
    if (kind == QLatin1String("notice"))
        cls = QStringLiteral(" line");
    else if (kind == QLatin1String("error"))
        cls = QStringLiteral(" line error");
    else if (kind == QLatin1String("usage"))
        cls = QStringLiteral(" line usage");

    QString out = QStringLiteral("<div class=\"wrap\"><div class=\"body") + cls +
                  QStringLiteral("\">") + body + attachmentsHtml(chips);
    if (kind == QLatin1String("assistant") && truncated)
        out += actButton(QStringLiteral("continue"), row, QStringLiteral("продолжить"),
                         QStringLiteral("more"));
    // Копирование готового ответа — тем же действием, что было в пилюле
    // действий под ответом: значок «копировать», он же «галочка» на отзыв.
    if (kind == QLatin1String("assistant") && !body.isEmpty())
        out +=
            QStringLiteral("<div class=\"actions\">") +
            actButton(QStringLiteral("copyAnswer"), row, iconHtml(QStringLiteral("pill-copy.svg")),
                      QString(), QString(), QStringLiteral("копировать")) +
            QStringLiteral("</div>");
    out += QStringLiteral("</div></div>");
    return out;
}

QString ChatFeedHtml::document()
{
    // Кэш разметки (m_html/m_signature) и то, что уже показано странице
    // (m_sent), ведёт flush: документ собирается по свежим данным, а после
    // загрузки страница просит всё заново через pageReloaded.
    const QHash<QByteArray, int> roles = invertedRoles(m_source);
    // Страница показывает свежее снизу, хотя модель отдаёт свежее сверху: строки
    // идут с конца модели, чтобы DOM совпадал с чтением глазами и прокрутка
    // оставалась обычной. Накопление в список, а не prepend: prepend копировал бы
    // всю уже собранную разметку на каждой строке.
    QStringList parts;

    if (m_source) {
        const int count = m_source->rowCount();
        parts.reserve(count);
        for (int row = count - 1; row >= 0; --row) {
            const QModelIndex index = m_source->index(row, 0);
            const QString id = rowId(index, roles);
            const QString html = rowHtml(index, roles);
            QString cls = QStringLiteral("row row-") + role(index, roles, "kind").toString();
            if (role(index, roles, "stepQuiet").toBool())
                cls += QStringLiteral(" quiet");
            parts.append(QStringLiteral("<div class=\"") + cls + QStringLiteral("\" data-id=\"") +
                         esc(id) + QStringLiteral("\">") + html + QStringLiteral("</div>"));
        }
    }
    const QString rows = parts.join(QString());

    QString doc;
    doc += QStringLiteral("<!doctype html><html><head><meta charset=\"utf-8\">");
    doc += QStringLiteral("<meta name=\"color-scheme\" content=\"dark\">");
    // Страница исполняет текст модели: без CSP она могла бы уйти в сеть или
    // открыть чужой файл. Ей нужны только свои стили, скрипт ленты и картинки
    // data-URL — всё остальное закрыто.
    doc += QStringLiteral("<meta http-equiv=\"Content-Security-Policy\" "
                          "content=\"default-src 'none'; img-src data:; "
                          "style-src 'unsafe-inline'; script-src 'unsafe-inline'\">");
    doc += QStringLiteral("<style>") + pageCss() + QStringLiteral("</style></head>");
    doc += QStringLiteral("<body class=\"density-") + esc(m_density) + QStringLiteral("\">");
    doc += QStringLiteral("<div id=\"feed\">") + rows + QStringLiteral("</div>");
    doc += QStringLiteral("<script>") + pageJs() + QStringLiteral("</script>");
    doc += QStringLiteral("</body></html>");
    // CHUI_DEBUG_FEED_HTML=/путь — сбросить документ в файл: разметка живёт в
    // WebEngine, и в дереве QML её не посмотреть (как CHUI_DEBUG_* в main.cpp).
    const QString dumpPath = qEnvironmentVariable("CHUI_DEBUG_FEED_HTML");
    if (!dumpPath.isEmpty()) {
        QFile file(dumpPath);
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            file.write(doc.toUtf8());
    }
    return doc;
}

void ChatFeedHtml::invalidate()
{
    m_full = true;
    m_dirtyRows.clear();
    schedule();
}

void ChatFeedHtml::flush()
{
    if (!m_source)
        return;

    const QHash<QByteArray, int> roles = invertedRoles(m_source);
    const int count = m_source->rowCount();

    // Структура ленты не менялась (ни вставок, ни удалений, ни сброса) —
    // порядок строк прежний, пересобирать надо только строки из dataChanged.
    // Во время ответа это одна строка вместо всей ленты каждые 16 мс.
    if (!m_full && m_order.size() == count) {
        const QSet<int> dirty = std::exchange(m_dirtyRows, QSet<int>());
        if (dirty.isEmpty())
            return;

        bool idsStable = true;
        for (int row : dirty) {
            if (row < 0 || row >= count ||
                rowId(m_source->index(row, 0), roles) != m_order.at(row)) {
                idsStable = false;
                break;
            }
        }
        if (idsStable) {
            QVariantList changed;
            for (int row : dirty) {
                const QModelIndex index = m_source->index(row, 0);
                const QString id = m_order.at(row);
                const QString sig = rowSignature(index, roles);
                QString built;
                if (m_signature.value(id) == sig && m_html.contains(id)) {
                    built = m_html.value(id);
                } else {
                    built = rowHtml(index, roles);
                }
                m_html.insert(id, built);
                m_signature.insert(id, sig);
                // На страницу уходит только то, чего она ещё не видела.
                if (m_sent.value(id) != built) {
                    QVariantMap item;
                    item.insert(QStringLiteral("id"), id);
                    item.insert(QStringLiteral("kind"), role(index, roles, "kind").toString());
                    item.insert(QStringLiteral("quiet"), role(index, roles, "stepQuiet").toBool());
                    item.insert(QStringLiteral("html"), built);
                    changed.append(item);
                    m_sent.insert(id, built);
                }
            }
            if (changed.isEmpty())
                return;
            QVariantList ids;
            ids.reserve(m_order.size());
            for (const QString &id : m_order)
                ids.append(id);
            emit sync(ids, changed, QStringList());
            return;
        }
        // id строки сменился (например, сдвинулся sourceRow) — надёжнее
        // пересобрать всё, как при структурной правке.
        m_full = true;
    }

    m_full = false;
    m_dirtyRows.clear();
    QVector<QString> order;
    QHash<QString, QString> html;
    QHash<QString, QString> signature;
    QVariantList changed;
    order.reserve(count);
    for (int row = 0; row < count; ++row) {
        const QModelIndex index = m_source->index(row, 0);
        const QString id = rowId(index, roles);
        const QString sig = rowSignature(index, roles);
        order.append(id);
        QString built;
        if (m_signature.value(id) == sig && m_html.contains(id)) {
            // Строка не менялась — разметку не пересобираем.
            built = m_html.value(id);
        } else {
            built = rowHtml(index, roles);
        }
        html.insert(id, built);
        signature.insert(id, sig);
        // На страницу уходит только то, чего она ещё не видела: сравниваем
        // не с кэшем сборки, а с тем, что реально доехало (m_sent).
        if (m_sent.value(id) != built) {
            QVariantMap item;
            item.insert(QStringLiteral("id"), id);
            item.insert(QStringLiteral("kind"), role(index, roles, "kind").toString());
            item.insert(QStringLiteral("quiet"), role(index, roles, "stepQuiet").toBool());
            item.insert(QStringLiteral("html"), built);
            changed.append(item);
        }
    }

    QStringList removed;
    for (auto it = m_sent.constBegin(); it != m_sent.constEnd(); ++it) {
        if (!html.contains(it.key()))
            removed.append(it.key());
    }
    // Порядок строк тоже меняется (новый шаг сверху, смена треда) — тогда
    // странице нужен весь список id, даже если разметка строк прежняя.
    const bool orderChanged = (order != m_order);
    m_html = html;
    m_signature = signature;
    // Что теперь показывает страница — по этому и считаем отличия дальше.
    m_sent = html;
    m_order = order;
    if (changed.isEmpty() && removed.isEmpty() && !orderChanged)
        return;

    QVariantList ids;
    ids.reserve(order.size());
    for (const QString &id : order)
        ids.append(id);

    emit sync(ids, changed, removed);
}

QString ChatFeedHtml::pageCss()
{
    return QStringLiteral(R"CSS(
:root {
    --bg: #1e1e1e;
    --fg: #d4d4d4;
    --dim: #9d9d9d;
    --faint: #8a8a8a;
    --bubble: #3a3a3f;
    --card: #232326;
    --popup: #2d2d30;
    --border: #383838;
    --code: #1b1b1d;
    --accent: #4a9eff;
    --ok: #7fd18b;
    --warn: #d29922;
    --err: #f48771;
    --errFill: #2a1719;
    --gap: 8px;
}
* { box-sizing: border-box; }
html, body { margin: 0; padding: 0; background: var(--bg); color: var(--fg); }
/* Полоса прокрутки только своя: AppScrollBar в ChatWebFeed.qml (та же, что
   у списков и редактора). Штатную полосу Chromium прячем целиком — нулевой
   шириной, а не прозрачностью: под неё не остаётся ни пикселя, текст идёт
   до самого края (scrollbar-gutter снят по той же причине). Прокруткой
   управляет страница (window.chui.scrollTo/scrollBy), поэтому место полосы
   вёрстке не нужно; нулевая полоса у Chromium остаётся полноценным
   скролл-контейнером: scrollTop, scrollHeight и колесо работают как прежде.
   overflow-anchor: none снимает попутную правку scrollTop самим браузером
   при перекомпоновке. */
html {
    overflow-y: scroll;
    overflow-anchor: none;
}
html::-webkit-scrollbar { display: none; width: 0; height: 0; }
html::-webkit-scrollbar-thumb,
html::-webkit-scrollbar-track { background: transparent; }
body { overflow-anchor: none; }
body {
    font-family: "Inter", "Noto Sans", system-ui, sans-serif;
    font-size: 12px; line-height: 1.45;
    padding: 6px 6px 12px;
    overflow-x: hidden;
    word-wrap: break-word;
}
/* Вид ленты (ai.ini): плотная прячет служебные строки и ужимает шаг,
   подробная — раздвигает строки. */
body.density-compact { --gap: 6px; }
body.density-compact .row.row-usage,
body.density-compact .row.quiet { display: none; }
body.density-detailed { --gap: 12px; }
/* Обводка строки, к которой прыгнул поиск по переписке. */
.hit { outline: 1px solid var(--accent); outline-offset: 2px; border-radius: 8px; }
/* Свежая строка въезжает снизу и проявляется.
   Анимируются только opacity и transform: их ведёт композитор, вёрстка не
   пересчитывается (в софт-рендере это заметнее всего). */
.row.fresh { animation: freshIn 260ms cubic-bezier(.22, .61, .36, 1) both; }
@keyframes freshIn { from { opacity: 0; transform: translate3d(0, 6px, 0); } }
/* Тело только что раскрытой карточки: короткий выезд сверху и проявление.
   Класс ставит reconcile — один раз, в момент раскрытия. */
.reveal { animation: cardIn 180ms cubic-bezier(.22, .61, .36, 1) both; }
@keyframes cardIn { from { opacity: 0; transform: translate3d(0, -4px, 0); } }
@media (prefers-reduced-motion: reduce) {
    .row.fresh, .reveal { animation: none; }
    .chevron, .act.head { transition: none; }
}
/* Внутренние полосы (длинная строка кода, таблица) — свои, тёмные и узкие.
   Ровно по тем местам, что и правда прокручиваются: общее правило
   `::-webkit-scrollbar` доставало и до корневой полосы документа (её
   `html::-webkit-scrollbar` не перебивал), и штатная полоса Chromium
   вставала рядом с AppScrollBar во всю высоту ленты. */
.code pre::-webkit-scrollbar, pre.diff::-webkit-scrollbar,
pre.out::-webkit-scrollbar, pre.think::-webkit-scrollbar,
.tableWrap::-webkit-scrollbar { width: 10px; height: 10px; }
.code pre::-webkit-scrollbar-thumb, pre.diff::-webkit-scrollbar-thumb,
pre.out::-webkit-scrollbar-thumb, pre.think::-webkit-scrollbar-thumb,
.tableWrap::-webkit-scrollbar-thumb { background: #4a4a4f; border-radius: 5px; }
.code pre::-webkit-scrollbar-track, pre.diff::-webkit-scrollbar-track,
pre.out::-webkit-scrollbar-track, pre.think::-webkit-scrollbar-track,
.tableWrap::-webkit-scrollbar-track { background: transparent; }

/* Строка — самостоятельная единица вёрстки: правка в одной не заставляет
   пересчитывать соседние. */
#feed { display: flex; flex-direction: column; gap: var(--gap); }
.row { display: block; contain: layout style; }
/* Длинная переписка: строки вне окна браузер не верстает и не красит, пока
   они не подъедут к видимой области, поэтому прокрутка сотен строк не
   пересчитывает всю ленту. Размер запоминается после первого показа (auto),
   так что полоса прокрутки не скачет. Класс вешается из reconcile только на
   длинной ленте — короткую лишний раз не трогаем. */
#feed.long .row { content-visibility: auto; contain-intrinsic-size: auto 44px; }

.wrap { display: flex; flex-direction: column; align-items: flex-start; }
.wrap.own { align-items: flex-end; }
.bubble {
    background: var(--bubble); border-radius: 6px;
    padding: 6px 10px; max-width: 82%;
}
.body { width: 100%; }
.body.line { color: var(--dim); font-size: 11px; }
.body.usage { color: var(--faint); font-size: 11px; }
.body.error {
    color: var(--err); background: var(--errFill);
    border-radius: 8px; padding: 6px 10px;
}
.p { margin: 0 0 6px; }
.p:last-child { margin-bottom: 0; }
.h { margin: 8px 0 4px; font-size: 13px; font-weight: 600; }
.h:first-child { margin-top: 0; }
.quote { margin: 0 0 6px; padding: 2px 0 2px 10px; border-left: 3px solid var(--border); color: var(--dim); }
.rule { border: none; border-top: 1px solid var(--border); margin: 8px 0; }
.item { display: flex; gap: 6px; margin: 0 0 4px; }
.item .marker { color: var(--faint); flex: none; }
.item .it { flex: 1 1 auto; }

.code { position: relative; background: var(--code); border-radius: 6px; margin: 0 0 6px; }
.code .lang {
    display: block; padding: 4px 10px 0; color: var(--faint);
    font-size: 10px; text-transform: uppercase; letter-spacing: .4px;
}
.code pre, pre.out, pre.think, pre.diff {
    margin: 0; padding: 6px 8px; background: transparent;
    font-family: "JetBrains Mono", ui-monospace, monospace;
    font-size: 11.5px; line-height: 1.5; white-space: normal;
    overflow-x: auto;
}
/* Подложка — только у кода в ответе и у диффа: вывод инструмента и
   размышления лежат прямо на фоне ленты, без карточки. */
pre.diff { background: var(--code); border-radius: 6px; }
pre.think, pre.out { white-space: pre-wrap; color: var(--dim); padding: 2px 0; }
.code .copy { position: absolute; top: 4px; right: 6px; color: var(--faint); font-size: 10px; }

.d-add { color: var(--ok); }
.d-del { color: var(--err); }
.d-hunk { color: var(--accent); }
.d-ctx { color: var(--dim); }

.tableWrap { overflow-x: auto; margin: 0 0 6px; }
table.md { border-collapse: collapse; }
table.md th, table.md td {
    border: 1px solid var(--border); padding: 4px 8px;
    text-align: left; vertical-align: top;
}
table.md th { background: var(--popup); font-weight: 600; }

/* Карточка шага без фона и обводки: содержимое лежит прямо в ленте,
   отделяет его только отступ. */
.card {
    width: 100%; background: none; border: none;
    border-radius: 8px; margin: 0 0 2px; overflow: hidden;
}
.card:last-child { margin-bottom: 0; }
.act {
    display: inline-flex; align-items: center; gap: 4px;
    background: none; border: none; color: inherit; font: inherit; cursor: pointer; padding: 0;
}
.act.head {
    display: flex; align-items: center; gap: 6px;
    width: 100%; padding: 4px 6px; text-align: left;
    border-radius: 6px;
    transition: background-color 120ms linear;
}
.act.head:hover { background: rgba(255, 255, 255, .04); }
/* Значок шапки тише имени: имя остаётся ярким, значок лишь помечает вызов
   (тот же довод, что у шины исхода в QML-карточке). */
.act.head .ico { color: var(--dim); }
.act.head .ico.accent { color: var(--accent); }
.chevron {
    flex: none; width: 0; height: 0;
    border-left: 4px solid var(--faint);
    border-top: 4px solid transparent; border-bottom: 4px solid transparent;
    transition: transform 160ms cubic-bezier(.22, .61, .36, 1);
}
.card.expanded .chevron { transform: rotate(90deg); }
.status { flex: none; width: 7px; height: 7px; border-radius: 50%; background: var(--ok); }
.status.fail { background: var(--err); }
.status.pending { background: var(--warn); }
.name { flex: none; font-weight: 600; }
.summary {
    flex: 1 1 auto; color: var(--dim);
    overflow: hidden; text-overflow: ellipsis; white-space: nowrap;
}
.meta { flex: none; margin-left: auto; color: var(--faint); font-size: 11px; }
.cardHead { display: flex; align-items: center; gap: 6px; padding: 4px 6px 0; }
.cardBody { padding: 0 6px 4px; display: flex; flex-direction: column; gap: 4px; }
.groupBody { padding: 4px 6px 4px; display: flex; flex-direction: column; gap: 4px; }
.chips { display: flex; flex-wrap: wrap; gap: 6px; margin-top: 6px; }
.chip {
    padding: 2px 8px; border-radius: 9px; background: var(--popup);
    border: 1px solid var(--border); color: var(--dim); font-size: 11px;
}
/* Снимок вложения — миниатюра 40×40, как в чипе композера: ни обводки, ни
   полей, только картинка в скруглённой плашке. */
.chip.thumb {
    display: block; width: 40px; height: 40px; padding: 0; overflow: hidden;
    border: none; border-radius: 6px; background: rgba(120, 120, 128, 0.32);
}
.chip.thumb .th { display: block; width: 100%; height: 100%; object-fit: cover; }
.options { display: flex; flex-wrap: wrap; gap: 6px; }
.option, .pill, .target, .act.more {
    padding: 3px 10px; border-radius: 9px; background: var(--popup);
    border: 1px solid var(--border); color: var(--fg);
}
.option:hover, .pill:hover, .target:hover, .act.more:hover { border-color: var(--accent); }
.pill.danger { color: var(--err); }
/* Подписи у этих кнопок нет — пилюля обжимает один значок, и он на шаг
   крупнее обычного (12px — у значков карточек инструментов). */
.pill { padding: 4px 8px; }
.pill .ico, .actions .ico, .act.copy .ico { width: 14px; height: 14px; }
.actions, .targets { display: flex; flex-wrap: wrap; gap: 6px; }
.act.more { align-self: flex-start; margin-top: 6px; }
.title { font-weight: 600; }
.card.answered .options { display: none; }
)CSS") + iconCss();
}

QString ChatFeedHtml::pageJs()
{
    return QStringLiteral(R"JS(
(function () {
    var feed = document.getElementById('feed');
    var nodes = new Map();
    var order = [];
    var stuck = true;
    var slack = 32;
    var bridge = null;
    var reportQueued = false;
    var lastReport = '';
    // До какого времени scroll после смены ширины считается вёрсткой, а не
    // человеком (см. watchResize и обработчик scroll).
    var resizeGuard = 0;

    function scroller() {
        return document.scrollingElement || document.documentElement;
    }
    function distToBottom() {
        var el = scroller();
        return el.scrollHeight - el.scrollTop - el.clientHeight;
    }
    // Отчёт страницы в QML: без requestAnimationFrame — кадров под
    // offscreen может не быть вовсе, и тогда счётчик строк не доехал бы.
    function report() {
        if (!bridge || reportQueued)
            return;
        reportQueued = true;
        setTimeout(function () {
            reportQueued = false;
            if (!bridge)
                return;
            // Одинаковый отчёт (скролл шёл, а числа те же) в QML не шлём:
            // каждое такое сообщение — переход через WebChannel и
            // пересчёт свойств панели.
            var now = (stuck ? '1' : '0') + '|'
                + Math.round(scroller().scrollTop) + '|' + nodes.size + '|'
                + Math.round(scroller().scrollHeight);
            if (now === lastReport)
                return;
            lastReport = now;
            bridge.report(stuck, Math.round(scroller().scrollTop), nodes.size,
                          Math.round(scroller().scrollHeight));
        }, 0);
    }
    function stick() {
        var el = scroller();
        el.scrollTop = el.scrollHeight;
    }
    // Ширина окна меняется, пока тянут ручку панели: страница переливает
    // текст, и низ приклеенной ленты уезжает на каждом шаге. Наблюдатель
    // зовётся после расчёта вёрстки, но до отрисовки кадра — дожать низ здесь
    // значит попасть в тот же кадр, без мигания. Второй узел — сама лента:
    // она растёт на каждой новой строке.
    function watchResize() {
        if (typeof ResizeObserver === 'undefined')
            return;
        var observer = new ResizeObserver(function () {
            // Перекомпоновка сама двигает scrollTop и шлёт scroll: это не
            // человек отлип от низа, и «прилипание» по такому событию
            // перекидывало бы ленту в конец.
            resizeGuard = Date.now() + 250;
            if (stuck)
                stick();
            report();
        });
        observer.observe(document.documentElement);
        observer.observe(feed);
    }
    function rowClassName(item) {
        return 'row row-' + (item.kind || '') + (item.quiet ? ' quiet' : '');
    }
    function makeRow(item) {
        var el = document.createElement('div');
        el.className = rowClassName(item);
        el.dataset.id = item.id;
        el.innerHTML = item.html || '';
        return el;
    }
    // Тела раскрытых карточек строки: по их числу видно, раскрылась ли
    // карточка сейчас или у неё просто обновился вывод.
    function openBodies(root) {
        var list = [];
        if (!root)
            return list;
        var bodies = root.querySelectorAll('.cardBody, .groupBody');
        for (var i = 0; i < bodies.length; ++i) {
            var body = bodies[i];
            var head = body.classList.contains('groupBody')
                ? body.previousElementSibling
                : body.parentElement;
            if (head && head.classList.contains('expanded'))
                list.push(body);
        }
        return list;
    }
    // Точечная правка разметки строки: дерево из шаблона сравнивается с живым
    // по позициям, совпавшие узлы остаются на месте (у них меняются только
    // атрибуты и текст), лишние удаляются, недостающие вставляются. Подмена
    // innerHTML на каждом тике стрима пересоздавала всю строку — с картинками
    // вложений, блоками кода и выделением текста, — и каждый раз перекраивала
    // вёрстку целиком. Теперь тик ответа правит один текстовый узел.
    function morph(el, html) {
        var tpl = document.createElement('template');
        tpl.innerHTML = html;
        patchChildren(el, tpl.content);
    }
    function sameNode(a, b) {
        if (a.nodeType !== b.nodeType)
            return false;
        // У элементов сверяем только тег: class и данные досинхронизирует
        // patchNode, поэтому «expanded» или «pending» не пересоздают узел.
        return a.nodeType !== 1 || a.tagName === b.tagName;
    }
    function patchNode(a, b) {
        if (a.nodeType !== 1) {
            if (a.nodeValue !== b.nodeValue)
                a.nodeValue = b.nodeValue;
            return;
        }
        var attrs = b.attributes;
        for (var i = 0; i < attrs.length; ++i) {
            if (a.getAttribute(attrs[i].name) !== attrs[i].value)
                a.setAttribute(attrs[i].name, attrs[i].value);
        }
        if (a.attributes.length > attrs.length) {
            for (var j = a.attributes.length - 1; j >= 0; --j) {
                if (!b.hasAttribute(a.attributes[j].name))
                    a.removeAttribute(a.attributes[j].name);
            }
        }
        patchChildren(a, b);
    }
    function patchChildren(parent, src) {
        var cur = parent.firstChild;
        var want = src.firstChild;
        while (want) {
            var next = want.nextSibling;
            if (!cur) {
                parent.appendChild(want);
            } else if (sameNode(cur, want)) {
                patchNode(cur, want);
                cur = cur.nextSibling;
            } else {
                parent.replaceChild(want, cur);
                cur = want.nextSibling;
            }
            want = next;
        }
        while (cur) {
            var gone = cur;
            cur = cur.nextSibling;
            parent.removeChild(gone);
        }
    }
    function reconcile(payload) {
        var removed = payload.removed || [];
        var rows = payload.rows || [];
        var next = payload.order || [];
        removed.forEach(function (id) {
            var node = nodes.get(id);
            if (node) { node.remove(); nodes.delete(id); }
        });
        rows.forEach(function (item) {
            var old = nodes.get(item.id);
            if (!old) {
                var created = makeRow(item);
                feed.appendChild(created);
                nodes.set(item.id, created);
                return;
            }
            // Строку обновляем на месте: подмена узла сбрасывала выделение и
            // лишний раз перекраивала вёрстку на каждом тике стрима.
            var wasOpen = openBodies(old).length;
            if (old.className !== rowClassName(item))
                old.className = rowClassName(item);
            morph(old, item.html || '');
            var bodies = openBodies(old);
            for (var i = wasOpen; i < bodies.length; ++i)
                bodies[i].classList.add('reveal');
        });
        // Модель отдаёт свежее сверху, глазами читаем снизу вверх: в DOM
        // порядок обратный, поэтому прокрутка остаётся обычной (низ — конец).
        var want = next.slice().reverse();
        // Порядок сверяем по самому DOM: к ленте чаще всего просто дописывают
        // строку снизу, и она уже стоит на месте (см. appendChild выше).
        // Перекладывать ради неё весь документ нельзя — перенос узлов
        // сбрасывает выделение и дёргает прокрутку.
        var inOrder = feed.children.length === want.length
            && want.every(function (id, i) {
                var child = feed.children[i];
                return child && child.dataset.id === id;
            });
        if (!inOrder) {
            want.forEach(function (id) {
                var node = nodes.get(id);
                if (node)
                    feed.appendChild(node);
            });
        }
        order = want;
        // Длинная лента: строки за окном не верстаются до подъезда к нему
        // (см. #feed.long в стилях). Порог — чтобы короткую переписку и
        // сценарии со скриншотами это не задевало.
        feed.classList.toggle('long', nodes.size > 60);
        if (stuck)
            stick();
        // Контент короче окна — прокрутки нет, и кадр сам не обновляется:
        // под offscreen (и на медленном софт-рендере) вставленная строка
        // оставалась невидимой до первого скролла. Пере-mount #feed будит
        // перерисовку, но годится только когда прокрутки нет: свернуть
        // документ с прокруткой — значит схлопнуть его и обнулить scrollTop,
        // то есть уехать в начало ленты вместо новых сообщений.
        var sc = scroller();
        if (sc.scrollHeight <= sc.clientHeight + 1) {
            feed.style.display = 'none';
            void feed.offsetHeight;
            feed.style.display = '';
            if (stuck)
                stick();
        }
        report();
    }

    window.chui = {
        sync: function (payload) { reconcile(payload); },
        setDensity: function (value) { document.body.className = 'density-' + value; },
        setStick: function (value) { stuck = !!value; if (stuck) stick(); report(); },
        scrollToBottom: function () { stuck = true; stick(); report(); },
        scrollToTop: function () {
            stuck = false;
            scroller().scrollTop = 0;
            report();
        },
        // Поиск по переписке: обводка строки, к которой прыгнули. Совпадение
        // может лежать в любой ступени шага (data-src), поэтому ищем и её.
        setSearchHit: function (sourceRow) {
            var marked = document.querySelectorAll('.hit');
            for (var i = 0; i < marked.length; ++i)
                marked[i].classList.remove('hit');
            var row = Number(sourceRow);
            if (!(row >= 0))
                return;
            var box = null;
            var cards = document.querySelectorAll('[data-src]');
            for (var j = 0; j < cards.length; ++j) {
                if ((' ' + cards[j].dataset.src + ' ').indexOf(' ' + row + ' ') >= 0) {
                    box = cards[j];
                    break;
                }
            }
            if (!box) {
                var node = nodes.get('r' + row);
                if (!node)
                    return;
                box = node.querySelector('.wrap') || node;
            }
            box.classList.add('hit');
            report();
        },
        // «Выделить всё» из контекстного меню ленты: выделение — это DOM
        // страницы, снаружи его не поставить. Берём саму ленту, а не body:
        // служебная разметка обёртки в буфер попадать не должна.
        selectAll: function () {
            var range = document.createRange();
            range.selectNodeContents(feed);
            var selection = window.getSelection();
            selection.removeAllRanges();
            selection.addRange(range);
            return true;
        },
        // Свежая строка (дописанная в конец) въезжает снизу и проявляется.
        // Запуск через Web Animations: без принудительного reflow (offsetWidth),
        // который на длинной ленте перекраивал вёрстку перед каждым кадром.
        setFresh: function (on) {
            var marked = document.querySelectorAll('.row.fresh');
            for (var i = 0; i < marked.length; ++i)
                marked[i].classList.remove('fresh');
            if (!on)
                return;
            var rows = feed.querySelectorAll('.row');
            for (var j = rows.length - 1; j >= 0; --j) {
                if (rows[j].offsetParent === null)
                    continue;
                if (rows[j].animate) {
                    rows[j].animate([
                        { opacity: 0, transform: 'translate3d(0, 6px, 0)' },
                        { opacity: 1, transform: 'none' }
                    ], { duration: 260, easing: 'cubic-bezier(.22, .61, .36, 1)' });
                } else {
                    rows[j].classList.add('fresh');
                }
                break;
            }
        },
        // Нажатие по разметке из драйвера окна: тот же щелчок, что и у мыши.
        act: function (act, row, value) {
            var sel = '[data-act="' + act + '"]';
            if (row >= 0)
                sel += '[data-row="' + row + '"]';
            var el = document.querySelector(sel);
            if (!el)
                return false;
            if (value)
                el.dataset.value = value;
            el.click();
            return true;
        },
        scrollToRow: function (sourceRow) {
            var node = nodes.get('r' + sourceRow);
            if (node) {
                node.scrollIntoView({ block: 'center' });
                stuck = distToBottom() <= slack;
            }
            report();
        },
        // Прокрутка к строке модели (0 — свежая, она же нижняя на странице):
        // в DOM порядок обратный, поэтому индекс разворачивается. Сюда
        // приходит scrollToModelRow панели — переход к найденному сообщению.
        scrollToModelRow: function (row) {
            var node = nodes.get(order[order.length - 1 - Number(row)]);
            if (node)
                node.scrollIntoView({ block: 'center' });
            stuck = distToBottom() <= slack;
            report();
        },
        // Прокрутка на место, которое помнит панель (ChatWebFeed.scrollY).
        scrollTo: function (y) {
            stuck = false;
            scroller().scrollTop = Number(y) || 0;
            report();
        },
        // Колесо над QML-полосой ленты: полоса — элемент поверх
        // WebEngineView, и событие колеса до страницы не доходит, поэтому
        // его доводят сюда. Привязку к низу пересчитает обработчик scroll.
        scrollBy: function (dy) {
            scroller().scrollTop += Number(dy) || 0;
            report();
        }
    };

    window.addEventListener('scroll', function () {
        // Пока страница переливается под новую ширину, scrollTop двигает сама
        // вёрстка: отлипшей ленте это не повод считаться прилипшей, иначе
        // после перетаскивания ручки она прыгала бы в конец переписки.
        if (!stuck && Date.now() < resizeGuard) {
            report();
            return;
        }
        stuck = distToBottom() <= slack;
        report();
    }, { passive: true });

    // Отзыв на копирование: на мгновение «галочка» вместо «копировать».
    // Подписи у кнопки нет, поэтому меняем только класс значка: разметка
    // кнопки (она же ключ строки) остаётся прежней.
    function copied(el) {
        var ico = el.querySelector('.ico');
        if (!ico || !ico.classList.contains('ico-pill-copy'))
            return;
        ico.classList.replace('ico-pill-copy', 'ico-pill-check');
        setTimeout(function () {
            ico.classList.replace('ico-pill-check', 'ico-pill-copy');
        }, 900);
    }

    document.addEventListener('click', function (ev) {
        var el = ev.target.closest ? ev.target.closest('[data-act]') : null;
        if (!el || !bridge)
            return;
        ev.preventDefault();
        var act = el.dataset.act;
        var row = parseInt(el.dataset.row || '0', 10);
        switch (act) {
        case 'copy': {
            var pre = el.parentElement ? el.parentElement.querySelector('pre') : null;
            bridge.copyCode(pre ? pre.textContent : '');
            copied(el);
            break;
        }
        case 'copyAnswer': {
            var body = el.closest('.wrap') ? el.closest('.wrap').querySelector('.body') : null;
            bridge.copyCode(body ? body.innerText.trim() : '');
            copied(el);
            break;
        }
        case 'copyQuestion': {
            var own = el.closest('.wrap') ? el.closest('.wrap').querySelector('.bubble') : null;
            bridge.copyCode(own ? own.innerText.trim() : '');
            copied(el);
            break;
        }
        case 'edit': bridge.editQuestion(row); break;
        case 'retry': bridge.retryQuestion(row); break;
        case 'tool': bridge.toggleTool(row); break;
        case 'thinking': bridge.toggleThinking(row); break;
        case 'group': bridge.toggleGroup(row); break;
        case 'diff': bridge.toggleDiff(row); break;
        case 'accept': bridge.acceptWrite(row); break;
        case 'revert': bridge.revertWrite(row); break;
        case 'continue': bridge.continueAnswer(row); break;
        case 'answer': bridge.answerPrompt(row, el.dataset.value || ''); break;
        case 'open': bridge.openPath(el.dataset.path || '', parseInt(el.dataset.line || '0', 10)); break;
        case 'preview': bridge.previewImage(el.dataset.url || ''); break;
        default: break;
        }
    });

    // Строки, уже нарисованные документом: страница получает их готовым
    // html, и без усыновления карта узлов осталась бы пустой до первого
    // изменения — счётчик строк и прокрутка к строке врали бы.
    function adopt() {
        nodes.clear();
        order = [];
        var list = feed.querySelectorAll('.row[data-id]');
        for (var i = 0; i < list.length; ++i) {
            var el = list[i];
            nodes.set(el.dataset.id, el);
            order.push(el.dataset.id);
        }
    }

    function connect() {
        if (typeof QWebChannel === 'undefined' || !window.qt || !qt.webChannelTransport)
            return;
        new QWebChannel(qt.webChannelTransport, function (channel) {
            bridge = channel.objects.bridge;
            adopt();
            watchResize();
            // Свежая запись — внизу: документ приходит уже со всеми строками,
            // и первым делом лента встаёт на нижнюю кромку.
            stuck = true;
            stick();
            report();
        });
    }
    if (document.readyState === 'loading')
        document.addEventListener('DOMContentLoaded', connect);
    else
        connect();
})();
)JS");
}
