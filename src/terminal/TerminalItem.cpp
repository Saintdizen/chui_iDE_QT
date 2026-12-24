#include "TerminalItem.h"

#include "TerminalSession.h"
#include "VtScreen.h"
#include "app/FontRendering.h"

#include <QtCore/QFileInfo>
#include <QtCore/QMimeData>
#include <QtGui/QClipboard>
#include <QtGui/QCursor>
#include <QtGui/QGuiApplication>
#include <QtGui/QInputMethodEvent>
#include <QtGui/QHoverEvent>
#include <QtGui/QKeyEvent>
#include <QtGui/QMouseEvent>
#include <QtGui/QPainter>
#include <QtGui/QWheelEvent>

#include <algorithm>
#include <cmath>

namespace {

// Палитра xterm-256 в духе тёмной темы редактора (VS Code Dark+).
const QRgb kAnsiColors[16] = {
    0x000000, 0xcd3131, 0x0dbc79, 0xe5e510, 0x2472c8, 0xbc3fbc, 0x11a8cd, 0xe5e5e5,
    0x666666, 0xf14c4c, 0x23d18b, 0xf5f543, 0x3b8eea, 0xd670d6, 0x29b8db, 0xffffff,
};

QColor paletteColor(int index)
{
    index = std::clamp(index, 0, 255);
    if (index < 16)
        return QColor(kAnsiColors[index]);
    if (index < 232) {
        const int cube = index - 16;
        const auto level = [](int value) { return value == 0 ? 0 : 55 + value * 40; };
        return QColor(level(cube / 36), level((cube % 36) / 6), level(cube % 6));
    }
    const int gray = 8 + (index - 232) * 10;
    return QColor(gray, gray, gray);
}

// Кодпоинт ячейки в строку: BMP — одним QChar, остальное — через fromUcs4.
// fromUcs4 на каждую ячейку аллоцировал QString, а в кадре таких ячеек сотни.
inline void appendCodepoint(QString &out, char32_t codepoint)
{
    if (codepoint < 0x10000) {
        out += QChar(ushort(codepoint));
        return;
    }
    const char32_t point = codepoint;
    out += QString::fromUcs4(&point, 1);
}

bool isWordChar(char32_t ch)
{
    return (ch >= U'a' && ch <= U'z') || (ch >= U'A' && ch <= U'Z') || (ch >= U'0' && ch <= U'9') ||
           ch == U'_' || ch == U'-' || ch == U'.' || ch == U'/' || ch == U':' || ch > 0x7F;
}

} // namespace

TerminalItem::TerminalItem(QQuickItem *parent) : QQuickPaintedItem(parent)
{
    setFlag(ItemAcceptsInputMethod, true);
    setFlag(ItemIsFocusScope, false);
    setActiveFocusOnTab(true);
    setAcceptedMouseButtons(Qt::LeftButton | Qt::MiddleButton);
    // Наведение нужно ради курсора над ссылкой: без HoverEvents C++-элемент
    // про мышь знает только по нажатиям.
    setAcceptHoverEvents(true);
    setAntialiasing(true);
    setOpaquePainting(true);

    m_font.setFamilies({QStringLiteral("JetBrains Mono"), QStringLiteral("monospace")});
    m_font.setStyleHint(QFont::Monospace);
    m_font.setFixedPitch(true);
    // Обычный текст — ось wght 450: Regular в наборе есть, но на тёмной теме
    // он тоньше, чем нужно (тот же вес у шрифта приложения, см. main.cpp).
    m_font.setPixelSize(13);
    // Шрифт терминала собирается здесь, а не берётся у приложения, —
    // сглаживание и вес задаются теми же помощниками, что и в main.cpp.
    FontRendering::apply(m_font);
    FontRendering::setWeight(m_font, FontRendering::kTextWeight);
    applyFont();

    m_blinkTimer.setInterval(530);
    connect(&m_blinkTimer, &QTimer::timeout, this, [this] {
        m_cursorOn = !m_cursorOn;
        update();
    });

    // Пересчёт поиска после вывода: вывод идёт пакетами, и считать историю
    // (до 5000 строк) на каждый из них незачем — один раз, когда поток стих.
    m_searchTimer.setSingleShot(true);
    m_searchTimer.setInterval(200);
    connect(&m_searchTimer, &QTimer::timeout, this, [this] {
        if (m_needle.isEmpty())
            return;
        refreshSearch();
        update();
        emit searchChanged();
    });
}

void TerminalItem::setSession(TerminalSession *session)
{
    if (m_session == session)
        return;
    if (m_session)
        m_session->disconnect(this);
    m_session = session;
    if (m_session) {
        connect(m_session, &TerminalSession::screenChanged, this, &TerminalItem::onScreenChanged);
        connect(m_session, &TerminalSession::sizeChanged, this, [this] { update(); });
        // Игла переживает переключение вкладки, но её попадания — нет: у другого
        // экрана свои строки.
        connect(m_session, &TerminalSession::screenChanged, this,
                [this] { m_searchTimer.start(); });
    }
    m_hits.clear();
    m_searchCurrent = -1;
    emit searchChanged();
    m_hasSelection = false;
    updateGridSize();
    emit sessionChanged();
    update();
}

void TerminalItem::setFontFamily(const QString &family)
{
    if (m_font.family() == family)
        return;
    m_font.setFamilies({family, QStringLiteral("monospace")});
    applyFont();
    emit fontChanged();
}

void TerminalItem::setPixelSize(int pixels)
{
    if (pixels <= 0 || m_font.pixelSize() == pixels)
        return;
    m_font.setPixelSize(pixels);
    applyFont();
    emit fontChanged();
}

void TerminalItem::setBackgroundColor(const QColor &color)
{
    if (m_background == color)
        return;
    m_background = color;
    emit colorsChanged();
    update();
}

void TerminalItem::setForegroundColor(const QColor &color)
{
    if (m_foreground == color)
        return;
    m_foreground = color;
    emit colorsChanged();
    update();
}

void TerminalItem::setCursorColor(const QColor &color)
{
    if (m_cursorColor == color)
        return;
    m_cursorColor = color;
    emit colorsChanged();
    update();
}

void TerminalItem::setSelectionColor(const QColor &color)
{
    if (m_selectionColor == color)
        return;
    m_selectionColor = color;
    emit colorsChanged();
    update();
}

void TerminalItem::setWheelStep(int step)
{
    if (step <= 0 || m_wheelStep == step)
        return;
    m_wheelStep = step;
    emit wheelStepChanged();
}

void TerminalItem::setProjectRoot(const QString &root)
{
    if (m_projectRoot == root)
        return;
    m_projectRoot = root;
    emit projectRootChanged();
}

OutputLinks::Link TerminalItem::linkInCell(int row, int column) const
{
    const VtScreen *screen = m_session ? m_session->screen() : nullptr;
    if (!screen || column < 0)
        return {};
    // Разбор строки целиком, а не байта под курсором: ссылка ищется по
    // кликабельной части («путь:12:5»), а она может быть длиннее видимого пути.
    const QVector<OutputLinks::Link> links = OutputLinks::inLine(screen->rowText(row));
    for (const OutputLinks::Link &link : links) {
        if (column >= link.start && column < link.start + link.length)
            return link;
    }
    return {};
}

QVariantMap TerminalItem::linkMap(const OutputLinks::Link &link) const
{
    // Карта — та же, что у панели «Вывод» (см. OutputLinks::toMap).
    return OutputLinks::toMap(link, m_projectRoot);
}

void TerminalItem::applyFont()
{
    m_runFontsValid = false;
    const QFontMetricsF metrics(m_font);
    m_cellHeight = std::max(1.0, std::ceil(metrics.height()));
    m_ascent = metrics.ascent();
    updateGridSize();
    update();
}

void TerminalItem::updateGridSize()
{
    // До раскладки ширина и высота нулевые: ресайзить PTY на 1x1 незачем —
    // оболочка стартует в дефолтных 80x24 и получает настоящий размер сразу
    // после первой раскладки островка.
    if (!m_session || m_cellWidth <= 0 || m_cellHeight <= 0 || width() < m_cellWidth
        || height() < m_cellHeight)
        return;
    const int columns = std::max(1, int(width() / m_cellWidth));
    const int rows = std::max(1, int(height() / m_cellHeight));
    m_session->resize(columns, rows);
}

void TerminalItem::onScreenChanged()
{
    restartBlink();
    update();
}

void TerminalItem::restartBlink()
{
    m_cursorOn = true;
    if (hasActiveFocus())
        m_blinkTimer.start();
    else
        m_blinkTimer.stop();
}

void TerminalItem::focusInEvent(QFocusEvent *event)
{
    QQuickItem::focusInEvent(event);
    restartBlink();
    update();
}

void TerminalItem::focusOutEvent(QFocusEvent *event)
{
    QQuickItem::focusOutEvent(event);
    m_blinkTimer.stop();
    update();
}

void TerminalItem::focusTerminal()
{
    forceActiveFocus(Qt::MouseFocusReason);
}

// ---------------------------------------------------------------------------
// Поиск по экрану и истории
// ---------------------------------------------------------------------------

void TerminalItem::search(const QString &needle)
{
    m_needle = needle;
    m_searchCurrent = -1;
    refreshSearch();
    // Сразу к первому совпадению: набранная игла — это уже запрос, а не только
    // подсветка (в редакторе так же).
    if (!m_hits.isEmpty()) {
        m_searchCurrent = 0;
        jumpToHit();
    }
    update();
    emit searchChanged();
}

void TerminalItem::findNext()
{
    if (m_hits.isEmpty())
        return;
    m_searchCurrent = (m_searchCurrent + 1) % int(m_hits.size());
    jumpToHit();
    update();
    emit searchChanged();
}

void TerminalItem::findPrev()
{
    if (m_hits.isEmpty())
        return;
    // Из «ничего не выбрано» предыдущее — последнее.
    m_searchCurrent = m_searchCurrent <= 0 ? int(m_hits.size()) - 1 : m_searchCurrent - 1;
    jumpToHit();
    update();
    emit searchChanged();
}

void TerminalItem::clearSearch()
{
    if (m_needle.isEmpty() && m_hits.isEmpty())
        return;
    m_needle.clear();
    m_hits.clear();
    m_searchCurrent = -1;
    m_searchTimer.stop();
    update();
    emit searchChanged();
}

void TerminalItem::refreshSearch()
{
    // Текущее попадание держится по номеру, а не по строке: после вывода строки
    // съезжают, а «четвёртое совпадение» должно остаться четвёртым. Вид при
    // пересчёте не дёргается — иначе живой вывод перебивал бы чтение истории.
    const VtScreen *screen = m_session ? m_session->screen() : nullptr;
    m_hits.clear();
    if (screen && !m_needle.isEmpty())
        m_hits = TerminalSearch::findAll(*screen, m_needle);
    if (m_hits.isEmpty()) {
        m_searchCurrent = -1;
    } else if (m_searchCurrent < 0) {
        m_searchCurrent = 0;
    } else if (m_searchCurrent >= int(m_hits.size())) {
        m_searchCurrent = int(m_hits.size()) - 1;
    }
}

void TerminalItem::jumpToHit()
{
    if (!m_session || m_searchCurrent < 0 || m_searchCurrent >= int(m_hits.size()))
        return;
    VtScreen *screen = m_session->screen();
    // Координаты у cellAt и у прокрутки одни: чтобы строка row встала верхом
    // экрана, виду нужен сдвиг -row. Для строки на самом экране это 0, то есть
    // живой низ — scrollBy сам обрезает сдвиг по истории.
    screen->scrollBy(-m_hits.at(m_searchCurrent).row - screen->scrollOffset());
}

void TerminalItem::geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry)
{
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() != oldGeometry.size())
        updateGridSize();
}

// ---------------------------------------------------------------------------
// Рисование
// ---------------------------------------------------------------------------

QFont TerminalItem::runFont(quint16 attrs) const
{
    const int index = (attrs & VtScreen::AttrBold ? 1 : 0) | (attrs & VtScreen::AttrItalic ? 2 : 0);
    if (!m_runFontsValid) {
        for (int i = 0; i < 4; ++i) {
            m_runFonts[i] = m_font;
            if (i & 1)
                FontRendering::setWeight(m_runFonts[i], FontRendering::kBoldWeight);
            if (i & 2)
                m_runFonts[i].setItalic(true);
        }
        m_runFontsValid = true;
    }
    return m_runFonts[index];
}

QColor TerminalItem::colorFor(const VtScreen::Color &color, bool background) const
{
    switch (color.kind) {
    case VtScreen::Color::Indexed:
        return paletteColor(color.index);
    case VtScreen::Color::Rgb:
        return QColor(color.red, color.green, color.blue);
    default:
        return background ? m_background : m_foreground;
    }
}

void TerminalItem::paint(QPainter *painter)
{
    painter->fillRect(boundingRect(), m_background);
    if (!m_session)
        return;
    const VtScreen *screen = m_session->screen();
    if (!screen)
        return;

    const int rows = screen->rows();
    const int columns = screen->columns();
    const int offset = screen->scrollOffset();

    // Цвета ячейки с учётом атрибутов: reverse меняет местами фон и текст,
    // bold у индексированных цветов 0..7 — это «яркая» половина палитры.
    const auto backgroundOf = [this](const VtScreen::Cell &cell) {
        if (cell.attrs & VtScreen::AttrReverse)
            return colorFor(cell.fg, false);
        return colorFor(cell.bg, true);
    };
    const auto foregroundOf = [this, &backgroundOf](const VtScreen::Cell &cell) {
        if (cell.attrs & VtScreen::AttrHidden)
            return backgroundOf(cell);
        QColor color = colorFor(cell.fg, false);
        if ((cell.attrs & VtScreen::AttrBold) && cell.fg.kind == VtScreen::Color::Indexed
            && cell.fg.index < 8)
            color = paletteColor(cell.fg.index + 8);
        if (cell.attrs & VtScreen::AttrDim)
            color = color.darker(160);
        return color;
    };

    // 1. Фон: run'ы одинакового цвета заливаются одним прямоугольником.
    for (int visualRow = 0; visualRow < rows; ++visualRow) {
        const int row = visualRow - offset;
        const qreal y = visualRow * m_cellHeight;
        int column = 0;
        while (column < columns) {
            const QColor color = backgroundOf(screen->cellAt(row, column));
            int end = column + 1;
            while (end < columns && backgroundOf(screen->cellAt(row, end)) == color)
                ++end;
            if (color != m_background) {
                painter->fillRect(QRectF(column * m_cellWidth, y, (end - column) * m_cellWidth,
                                         m_cellHeight),
                                  color);
            }
            column = end;
        }
    }

    // 2. Выделение — под текстом, но поверх фона.
    if (m_hasSelection) {
        for (int visualRow = 0; visualRow < rows; ++visualRow) {
            const int row = visualRow - offset;
            int column = 0;
            while (column < columns) {
                if (!selectionContains(row, column)) {
                    ++column;
                    continue;
                }
                int end = column + 1;
                while (end < columns && selectionContains(row, end))
                    ++end;
                painter->fillRect(QRectF(column * m_cellWidth, visualRow * m_cellHeight,
                                         (end - column) * m_cellWidth, m_cellHeight),
                                  m_selectionColor);
                column = end;
            }
        }
    }

    // 2b. Совпадения поиска: текущее — ярче, остальные — бледнее. Рисуются
    // после выделения, иначе совпадение внутри выделения было бы не видно.
    if (!m_hits.isEmpty()) {
        for (int i = 0; i < int(m_hits.size()); ++i) {
            const TerminalSearch::Hit &hit = m_hits.at(i);
            const int visualRow = hit.row + offset;
            if (visualRow < 0 || visualRow >= rows)
                continue;
            QColor color = m_cursorColor;
            color.setAlpha(i == m_searchCurrent ? 120 : 60);
            painter->fillRect(QRectF(hit.column * m_cellWidth, visualRow * m_cellHeight,
                                     hit.length * m_cellWidth, m_cellHeight),
                              color);
        }
    }

    // 3. Текст и подчёркивания.
    for (int visualRow = 0; visualRow < rows; ++visualRow) {
        const int row = visualRow - offset;
        const qreal baseline = visualRow * m_cellHeight + m_ascent;
        int column = 0;
        while (column < columns) {
            const VtScreen::Cell first = screen->cellAt(row, column);
            int end = column + 1;
            while (end < columns) {
                const VtScreen::Cell next = screen->cellAt(row, end);
                if (next.fg != first.fg || next.bg != first.bg || next.attrs != first.attrs)
                    break;
                ++end;
            }

            if (!(first.attrs & VtScreen::AttrHidden)) {
                const QColor color = foregroundOf(first);
                painter->setFont(runFont(first.attrs));
                painter->setPen(color);

                bool hasWide = false;
                for (int c = column; c < end; ++c) {
                    if (screen->cellAt(row, c).wide != 0) {
                        hasWide = true;
                        break;
                    }
                }

                if (!hasWide) {
                    QString text;
                    text.reserve(end - column);
                    for (int c = column; c < end; ++c)
                        appendCodepoint(text, screen->cellAt(row, c).ch);
                    painter->drawText(QPointF(column * m_cellWidth, baseline), text);
                } else {
                    // Широкий символ занимает две ячейки: строкой такую пачку
                    // рисовать нельзя, иначе всё после него сползёт влево.
                    // Буфер глифа один на прогон: fromUcs4 на каждую ячейку
                    // давал по аллокации на кадр.
                    QString glyph;
                    glyph.reserve(2);
                    for (int c = column; c < end; ++c) {
                        const VtScreen::Cell cell = screen->cellAt(row, c);
                        if (cell.wide == 2 || cell.ch == U' ')
                            continue;
                        glyph.clear();
                        appendCodepoint(glyph, cell.ch);
                        painter->drawText(QPointF(c * m_cellWidth, baseline), glyph);
                    }
                }

                const qreal runLeft = column * m_cellWidth;
                const qreal runWidth = (end - column) * m_cellWidth;
                if (first.attrs & VtScreen::AttrUnderline) {
                    painter->fillRect(QRectF(runLeft, baseline + 2, runWidth, 1), color);
                }
                if (first.attrs & VtScreen::AttrStrike) {
                    painter->fillRect(
                        QRectF(runLeft, visualRow * m_cellHeight + m_cellHeight / 2, runWidth, 1),
                        color);
                }
            }
            column = end;
        }
    }

    // 4. Курсор: заливка цветом курсора, символ под ним — цветом фона.
    if (screen->cursorVisible() && hasActiveFocus() && m_cursorOn) {
        const int row = screen->cursorRow();
        const int column = screen->cursorColumn();
        const QRectF cursorRect(column * m_cellWidth, row * m_cellHeight, m_cellWidth,
                                m_cellHeight);
        painter->fillRect(cursorRect, m_cursorColor);
        const VtScreen::Cell cell = screen->cellAt(row, column);
        if (cell.ch != U' ' && cell.wide != 2) {
            painter->setFont(runFont(cell.attrs));
            painter->setPen(m_background);
            const char32_t codepoint = cell.ch;
            painter->drawText(QPointF(column * m_cellWidth, row * m_cellHeight + m_ascent),
                              QString::fromUcs4(&codepoint, 1));
        }
    }

    // 5. Экран прокручен в историю — ползунок у правого края. Без него не видно,
    // что показано прошлое, а не живой низ: курсор в этот момент уже скрыт
    // (VtScreen::cursorVisible), и экран выглядит «замершим».
    const int history = screen->scrollbackCount();
    if (offset > 0 && history > 0) {
        const qreal track = height();
        // Ползунок не короче 24 px: на длинной истории иначе получилась бы
        // нитка в один пиксель.
        const qreal thumbHeight = std::max(24.0, track * qreal(rows) / qreal(history + rows));
        const qreal thumbTop = (track - thumbHeight) * (1.0 - qreal(offset) / qreal(history));
        QColor thumb = m_foreground;
        thumb.setAlpha(90);
        painter->fillRect(QRectF(width() - 3, thumbTop, 3, thumbHeight), thumb);
    }
}

// ---------------------------------------------------------------------------
// Ввод
// ---------------------------------------------------------------------------

void TerminalItem::sendKeySequence(const QByteArray &sequence)
{
    if (!m_session)
        return;
    m_session->write(sequence);
    restartBlink();
}

QByteArray TerminalItem::keySequenceFor(QKeyEvent *event) const
{
    const VtScreen *screen = m_session ? m_session->screen() : nullptr;
    if (!screen)
        return {};
    const bool application = screen->applicationCursorKeys();
    const Qt::KeyboardModifiers modifiers = event->modifiers();
    const bool control = modifiers.testFlag(Qt::ControlModifier);
    const bool alt = modifiers.testFlag(Qt::AltModifier);
    const bool shift = modifiers.testFlag(Qt::ShiftModifier);

    switch (event->key()) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
        return screen->applicationKeypad() ? QByteArrayLiteral("\x1bOM") : QByteArrayLiteral("\r");
    case Qt::Key_Backspace:
        return shift ? QByteArrayLiteral("\x08") : QByteArrayLiteral("\x7f");
    case Qt::Key_Tab:
        return shift ? QByteArrayLiteral("\x1b[Z") : QByteArrayLiteral("\t");
    case Qt::Key_Backtab:
        return QByteArrayLiteral("\x1b[Z");
    case Qt::Key_Escape:
        return QByteArrayLiteral("\x1b");
    case Qt::Key_Up:
        return application ? QByteArrayLiteral("\x1bOA") : QByteArrayLiteral("\x1b[A");
    case Qt::Key_Down:
        return application ? QByteArrayLiteral("\x1bOB") : QByteArrayLiteral("\x1b[B");
    case Qt::Key_Right:
        return application ? QByteArrayLiteral("\x1bOC") : QByteArrayLiteral("\x1b[C");
    case Qt::Key_Left:
        return application ? QByteArrayLiteral("\x1bOD") : QByteArrayLiteral("\x1b[D");
    case Qt::Key_Home:
        return application ? QByteArrayLiteral("\x1bOH") : QByteArrayLiteral("\x1b[H");
    case Qt::Key_End:
        return application ? QByteArrayLiteral("\x1bOF") : QByteArrayLiteral("\x1b[F");
    case Qt::Key_Insert:
        return QByteArrayLiteral("\x1b[2~");
    case Qt::Key_Delete:
        return QByteArrayLiteral("\x1b[3~");
    case Qt::Key_PageUp:
        return QByteArrayLiteral("\x1b[5~");
    case Qt::Key_PageDown:
        return QByteArrayLiteral("\x1b[6~");
    case Qt::Key_F1: return QByteArrayLiteral("\x1bOP");
    case Qt::Key_F2: return QByteArrayLiteral("\x1bOQ");
    case Qt::Key_F3: return QByteArrayLiteral("\x1bOR");
    case Qt::Key_F4: return QByteArrayLiteral("\x1bOS");
    case Qt::Key_F5: return QByteArrayLiteral("\x1b[15~");
    case Qt::Key_F6: return QByteArrayLiteral("\x1b[17~");
    case Qt::Key_F7: return QByteArrayLiteral("\x1b[18~");
    case Qt::Key_F8: return QByteArrayLiteral("\x1b[19~");
    case Qt::Key_F9: return QByteArrayLiteral("\x1b[20~");
    case Qt::Key_F10: return QByteArrayLiteral("\x1b[21~");
    case Qt::Key_F11: return QByteArrayLiteral("\x1b[23~");
    case Qt::Key_F12: return QByteArrayLiteral("\x1b[24~");
    default:
        break;
    }

    if (control) {
        const int key = event->key();
        if (key >= Qt::Key_A && key <= Qt::Key_Z)
            return QByteArray(1, char(key - Qt::Key_A + 1));
        switch (key) {
        case Qt::Key_Space:
        case Qt::Key_At:
            return QByteArray(1, '\0');
        case Qt::Key_BracketLeft:
            return QByteArray(1, '\x1b');
        case Qt::Key_Backslash:
            return QByteArray(1, '\x1c');
        case Qt::Key_BracketRight:
            return QByteArray(1, '\x1d');
        case Qt::Key_AsciiCircum:
            return QByteArray(1, '\x1e');
        case Qt::Key_Underscore:
            return QByteArray(1, '\x1f');
        case Qt::Key_Question:
            return QByteArray(1, '\x7f');
        default:
            break;
        }
    }

    const QString text = event->text();
    if (alt && !text.isEmpty())
        return QByteArrayLiteral("\x1b") + text.toUtf8();
    return {};
}

void TerminalItem::keyPressEvent(QKeyEvent *event)
{
    if (!m_session) {
        QQuickItem::keyPressEvent(event);
        return;
    }

    const Qt::KeyboardModifiers modifiers = event->modifiers();
    const bool control = modifiers.testFlag(Qt::ControlModifier);
    const bool shift = modifiers.testFlag(Qt::ShiftModifier);

    // Ctrl+Shift+C/V — привычные «копировать/вставить» терминала: Ctrl+C без
    // Shift обязан уходить приложению как SIGINT.
    if (control && shift && event->key() == Qt::Key_C) {
        copySelection();
        event->accept();
        return;
    }
    if ((control && shift && event->key() == Qt::Key_V)
        || (shift && event->key() == Qt::Key_Insert)) {
        pasteClipboard();
        event->accept();
        return;
    }
    if (control && event->key() == Qt::Key_Insert) {
        copySelection();
        event->accept();
        return;
    }

    const QByteArray sequence = keySequenceFor(event);
    if (!sequence.isEmpty()) {
        sendKeySequence(sequence);
        event->accept();
        return;
    }

    const QString text = event->text();
    if (!text.isEmpty() && !control) {
        m_session->sendText(text);
        restartBlink();
        event->accept();
        return;
    }

    QQuickItem::keyPressEvent(event);
}

void TerminalItem::inputMethodEvent(QInputMethodEvent *event)
{
    if (m_session && !event->commitString().isEmpty()) {
        m_session->sendText(event->commitString());
        restartBlink();
    }
    event->accept();
}

QVariant TerminalItem::inputMethodQuery(Qt::InputMethodQuery query) const
{
    switch (query) {
    case Qt::ImEnabled:
        return true;
    case Qt::ImCursorRectangle: {
        const VtScreen *screen = m_session ? m_session->screen() : nullptr;
        if (!screen)
            return QRectF();
        return QRectF(screen->cursorColumn() * m_cellWidth, screen->cursorRow() * m_cellHeight,
                      m_cellWidth, m_cellHeight);
    }
    case Qt::ImHints:
        return int(Qt::ImhNoPredictiveText | Qt::ImhNoAutoUppercase);
    default:
        return QQuickItem::inputMethodQuery(query);
    }
}

// ---------------------------------------------------------------------------
// Мышь, выделение, буфер обмена
// ---------------------------------------------------------------------------

TerminalItem::Point TerminalItem::pointFor(const QPointF &position) const
{
    Point point;
    const VtScreen *screen = m_session ? m_session->screen() : nullptr;
    const int offset = screen ? screen->scrollOffset() : 0;
    const int rows = screen ? screen->rows() : 0;
    const int columns = screen ? screen->columns() : 0;
    point.row = std::clamp(int(position.y() / m_cellHeight) - offset,
                           screen ? -screen->scrollbackCount() : 0, std::max(0, rows - 1));
    point.column = std::clamp(int(position.x() / m_cellWidth), 0, std::max(0, columns - 1));
    return point;
}

bool TerminalItem::selectionContains(int row, int column) const
{
    if (!m_hasSelection)
        return false;
    Point start = m_anchor;
    Point end = m_cursorPoint;
    if (end.row < start.row || (end.row == start.row && end.column < start.column))
        std::swap(start, end);
    const bool afterStart = row > start.row || (row == start.row && column >= start.column);
    const bool beforeEnd = row < end.row || (row == end.row && column <= end.column);
    return afterStart && beforeEnd;
}

QString TerminalItem::selectedText() const
{
    if (!m_hasSelection || !m_session)
        return {};
    const VtScreen *screen = m_session->screen();
    Point start = m_anchor;
    Point end = m_cursorPoint;
    if (end.row < start.row || (end.row == start.row && end.column < start.column))
        std::swap(start, end);

    QString result;
    for (int row = start.row; row <= end.row; ++row) {
        const int first = row == start.row ? start.column : 0;
        const int last = row == end.row ? end.column : screen->columns() - 1;
        QString line;
        for (int column = first; column <= last; ++column) {
            const VtScreen::Cell cell = screen->cellAt(row, column);
            if (cell.wide == 2)
                continue;
            const char32_t codepoint = cell.ch;
            line += QString::fromUcs4(&codepoint, 1);
        }
        while (line.endsWith(QLatin1Char(' ')))
            line.chop(1);
        result += line;
        if (row < end.row)
            result += QLatin1Char('\n');
    }
    return result;
}

void TerminalItem::copySelection()
{
    const QString text = selectedText();
    if (text.isEmpty())
        return;
    QGuiApplication::clipboard()->setText(text);
}

void TerminalItem::pasteClipboard()
{
    if (!m_session)
        return;
    QString text = QGuiApplication::clipboard()->text();
    if (text.isEmpty())
        return;
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    if (m_session->screen()->bracketedPaste())
        m_session->sendText(QStringLiteral("\x1b[200~") + text + QStringLiteral("\x1b[201~"));
    else
        m_session->sendText(text);
    restartBlink();
}

void TerminalItem::selectAll()
{
    if (!m_session)
        return;
    const VtScreen *screen = m_session->screen();
    m_anchor = Point{0, 0};
    m_cursorPoint = Point{screen->rows() - 1, screen->columns() - 1};
    m_hasSelection = true;
    update();
}

void TerminalItem::mousePressEvent(QMouseEvent *event)
{
    forceActiveFocus(Qt::MouseFocusReason);
    if (event->button() == Qt::MiddleButton) {
        pasteClipboard();
        event->accept();
        return;
    }
    if (event->button() != Qt::LeftButton) {
        QQuickItem::mousePressEvent(event);
        return;
    }
    // Ctrl+клик по ссылке — открыть файл: как в обычном терминале, без Ctrl
    // клик ставит каретку выделения, а не открывает вкладку.
    if (event->modifiers().testFlag(Qt::ControlModifier)) {
        const Point point = pointFor(event->position());
        const QVariantMap link = linkMap(linkInCell(point.row, point.column));
        if (!link.isEmpty()) {
            emit linkActivated(link.value(QStringLiteral("path")).toString(),
                               link.value(QStringLiteral("line")).toInt(),
                               link.value(QStringLiteral("column")).toInt());
            event->accept();
            return;
        }
    }
    m_anchor = pointFor(event->position());
    m_cursorPoint = m_anchor;
    m_selecting = true;
    m_hasSelection = false;
    update();
    event->accept();
}

void TerminalItem::hoverMoveEvent(QHoverEvent *event)
{
    // Ссылку подсвечиваем только с зажатым Ctrl: без него щелчок по строке —
    // выделение, и «рука» обманывала бы.
    if (m_session && event->modifiers().testFlag(Qt::ControlModifier)) {
        const Point point = pointFor(event->position());
        if (!linkMap(linkInCell(point.row, point.column)).isEmpty()) {
            setCursor(QCursor(Qt::PointingHandCursor));
            QQuickItem::hoverMoveEvent(event);
            return;
        }
    }
    unsetCursor();
    QQuickItem::hoverMoveEvent(event);
}

void TerminalItem::hoverLeaveEvent(QHoverEvent *event)
{
    unsetCursor();
    QQuickItem::hoverLeaveEvent(event);
}

void TerminalItem::mouseMoveEvent(QMouseEvent *event)
{
    if (!m_selecting) {
        QQuickItem::mouseMoveEvent(event);
        return;
    }
    const Point point = pointFor(event->position());
    if (!(point == m_cursorPoint)) {
        m_cursorPoint = point;
        m_hasSelection = !(m_anchor == m_cursorPoint);
        update();
    }
    event->accept();
}

void TerminalItem::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !m_selecting) {
        QQuickItem::mouseReleaseEvent(event);
        return;
    }
    m_selecting = false;
    m_hasSelection = !(m_anchor == m_cursorPoint);
    update();
    event->accept();
}

void TerminalItem::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (!m_session || event->button() != Qt::LeftButton) {
        QQuickItem::mouseDoubleClickEvent(event);
        return;
    }
    const VtScreen *screen = m_session->screen();
    const Point point = pointFor(event->position());
    int first = point.column;
    int last = point.column;
    while (first > 0 && isWordChar(screen->cellAt(point.row, first - 1).ch))
        --first;
    while (last + 1 < screen->columns() && isWordChar(screen->cellAt(point.row, last + 1).ch))
        ++last;
    m_anchor = Point{point.row, first};
    m_cursorPoint = Point{point.row, last};
    m_hasSelection = true;
    m_selecting = false;
    update();
    event->accept();
}

void TerminalItem::wheelEvent(QWheelEvent *event)
{
    if (!m_session) {
        QQuickItem::wheelEvent(event);
        return;
    }
    const int steps = event->angleDelta().y() / 120;
    if (steps == 0) {
        QQuickItem::wheelEvent(event);
        return;
    }
    // Колесо вверх (+steps) листает к истории, вниз — обратно к живому низу.
    m_session->scrollBy(steps * m_wheelStep);
    event->accept();
}
