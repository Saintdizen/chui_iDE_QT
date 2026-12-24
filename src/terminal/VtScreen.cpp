#include "VtScreen.h"

#include "TerminalLimits.h"

#include <algorithm>

namespace {

// DEC special graphics (ESC ( 0): диапазон 0x60..0x7E превращается в
// псевдографику. Без этой таблицы htop/ncurses рисуют рамочки буквами q/x.
char32_t decGraphics(char32_t ch)
{
    switch (ch) {
    case U'`': return 0x25C6; // ◆
    case U'a': return 0x2592; // ▒
    case U'b': return 0x2409;
    case U'c': return 0x240C;
    case U'd': return 0x240D;
    case U'e': return 0x240A;
    case U'f': return 0x00B0; // °
    case U'g': return 0x00B1; // ±
    case U'h': return 0x2424;
    case U'i': return 0x240B;
    case U'j': return 0x2518; // ┘
    case U'k': return 0x2510; // ┐
    case U'l': return 0x250C; // ┌
    case U'm': return 0x2514; // └
    case U'n': return 0x253C; // ┼
    case U'o': return 0x23BA;
    case U'p': return 0x23BB;
    case U'q': return 0x2500; // ─
    case U'r': return 0x23BC;
    case U's': return 0x23BD;
    case U't': return 0x251C; // ├
    case U'u': return 0x2524; // ┤
    case U'v': return 0x2534; // ┴
    case U'w': return 0x252C; // ┬
    case U'x': return 0x2502; // │
    case U'y': return 0x2264; // ≤
    case U'z': return 0x2265; // ≥
    case U'{': return 0x03C0; // π
    case U'|': return 0x2260; // ≠
    case U'}': return 0x00A3; // £
    case U'~': return 0x00B7; // ·
    default: return ch;
    }
}

VtScreen::Color indexedColor(int index)
{
    VtScreen::Color color;
    color.kind = VtScreen::Color::Indexed;
    color.index = quint8(std::clamp(index, 0, 255));
    return color;
}

} // namespace

VtScreen::VtScreen(int columns, int rows)
{
    m_columns = TerminalLimits::clampColumns(columns);
    m_rows = TerminalLimits::clampRows(rows);
    reset();
}

VtScreen::Line VtScreen::makeLine() const
{
    Line line;
    line.resize(m_columns);
    return line;
}

void VtScreen::reset()
{
    m_mainCells.clear();
    m_altCells.clear();
    m_mainCells.resize(m_rows);
    m_altCells.resize(m_rows);
    for (Line &line : m_mainCells)
        line = makeLine();
    for (Line &line : m_altCells)
        line = makeLine();

    m_scrollback.clear();
    m_scrollOffset = 0;
    m_row = 0;
    m_col = 0;
    m_wrapPending = false;
    m_cursorVisible = true;
    m_fg = Color();
    m_bg = Color();
    m_attrs = 0;
    m_autoWrap = true;
    m_insertMode = false;
    m_originMode = false;
    m_lineFeedNewLine = false;
    m_applicationCursorKeys = false;
    m_applicationKeypad = false;
    m_bracketedPaste = false;
    m_altActive = false;
    m_scrollTop = 0;
    m_scrollBottom = m_rows - 1;
    m_tabs.clear();
    for (int c = 8; c < m_columns; c += 8)
        m_tabs.append(c);
    for (char32_t &set : m_charsets)
        set = U'B';
    m_glIndex = 0;
    m_saved = SavedCursor();
    m_altSaved = SavedCursor();
    m_lastPrinted = 0;
    m_bell = false;
    m_reply.clear();
    m_title.clear();
    resetParser();
}

void VtScreen::clearScrollback()
{
    m_scrollback.clear();
    m_scrollOffset = 0;
}

void VtScreen::resize(int columns, int rows)
{
    columns = TerminalLimits::clampColumns(columns);
    rows = TerminalLimits::clampRows(rows);
    if (columns == m_columns && rows == m_rows)
        return;

    const int oldRows = m_rows;
    m_columns = columns;
    m_rows = rows;

    // Сужение могло разрезать пару широкого символа: лид wide==1 в последнем
    // столбце остаётся без хвоста, и рендер рисует обрезанный глиф.
    const auto fitLine = [columns](Line &line) {
        const bool cut = line.size() > columns;
        line.resize(columns);
        if (cut && line.at(columns - 1).wide == 1)
            line[columns - 1] = Cell();
    };

    for (QVector<Line> *buffer : {&m_mainCells, &m_altCells}) {
        const bool main = buffer == &m_mainCells;
        for (Line &line : *buffer)
            fitLine(line);
        if (rows < oldRows) {
            const int drop = oldRows - rows;
            for (int i = 0; i < drop && !buffer->isEmpty(); ++i) {
                // Строки, ушедшие за верх экрана основного буфера, — история.
                if (main && !m_altActive)
                    pushScrollback(buffer->first());
                buffer->removeFirst();
            }
        } else if (rows > oldRows) {
            for (int i = oldRows; i < rows; ++i)
                buffer->append(makeLine());
        }
        while (buffer->size() > rows)
            buffer->removeLast();
    }

    // История живёт в текущей ширине: иначе cellAt() читал бы чужой stride.
    for (Line &line : m_scrollback)
        fitLine(line);

    m_scrollTop = 0;
    m_scrollBottom = m_rows - 1;
    m_tabs.clear();
    for (int c = 8; c < m_columns; c += 8)
        m_tabs.append(c);
    m_scrollOffset = std::clamp(m_scrollOffset, 0, int(m_scrollback.size()));
    m_wrapPending = false;
    clampCursor();
}

const VtScreen::Cell &VtScreen::cellAt(int row, int column) const
{
    static const Cell blank;
    if (column < 0 || column >= m_columns)
        return blank;
    if (row >= 0) {
        if (row >= m_rows || row >= screen().size())
            return blank;
        const Line &line = screen().at(row);
        return column < line.size() ? line.at(column) : blank;
    }
    const int back = -row;
    if (back > int(m_scrollback.size()))
        return blank;
    const Line &line = m_scrollback[m_scrollback.size() - back];
    return column < line.size() ? line.at(column) : blank;
}

QString VtScreen::rowText(int row) const
{
    QString text;
    text.reserve(m_columns);
    for (int column = 0; column < m_columns; ++column) {
        const Cell &cell = cellAt(row, column);
        // Вторая половина широкого символа — пробел, чтобы номер символа
        // в строке совпадал с номером колонки.
        if (cell.wide == 2)
            text.append(QLatin1Char(' '));
        else if (cell.ch > 0xFFFF)
            text.append(QChar(QChar::ReplacementCharacter));
        else
            text.append(QChar(char16_t(cell.ch)));
    }
    while (!text.isEmpty() && text.endsWith(QLatin1Char(' ')))
        text.chop(1);
    return text;
}

void VtScreen::scrollBy(int lines)
{
    if (lines == 0)
        return;
    const int maxOffset = m_altActive ? 0 : int(m_scrollback.size());
    m_scrollOffset = std::clamp(m_scrollOffset + lines, 0, maxOffset);
}

void VtScreen::scrollToBottom()
{
    m_scrollOffset = 0;
}

QByteArray VtScreen::takeReply()
{
    QByteArray reply;
    reply.swap(m_reply);
    return reply;
}

bool VtScreen::takeBell()
{
    const bool bell = m_bell;
    m_bell = false;
    return bell;
}

// ---------------------------------------------------------------------------
// Парсер
// ---------------------------------------------------------------------------

void VtScreen::feed(const QByteArray &bytes)
{
    for (const char byte : bytes)
        feedByte(quint8(byte));
}

void VtScreen::feedText(const QString &text)
{
    feed(text.toUtf8());
}

void VtScreen::feedByte(quint8 byte)
{
    switch (m_state) {
    case Ground:
        if (byte < 0x80) {
            m_utf8Need = 0;
            handleGround(byte);
        } else {
            decodeUtf8(byte);
        }
        break;
    case Escape:
    case EscapeIntermediate:
    case Charset:
        handleEscapeByte(byte);
        break;
    case CsiEntry:
    case CsiParam:
    case CsiIntermediate:
    case CsiIgnore:
        handleCsiByte(byte);
        break;
    case OscString:
        handleOscByte(byte);
        break;
    case StringState:
        handleStringByte(byte);
        break;
    }
}

void VtScreen::decodeUtf8(quint8 byte)
{
    if (m_utf8Need > 0) {
        if ((byte & 0xC0) == 0x80) {
            m_utf8Codepoint = (m_utf8Codepoint << 6) | (byte & 0x3F);
            if (--m_utf8Need == 0)
                printCodepoint(m_utf8Codepoint);
            return;
        }
        // Последовательность оборвалась: старший байт обрабатываем заново.
        m_utf8Need = 0;
    }
    if ((byte & 0xE0) == 0xC0) {
        m_utf8Codepoint = byte & 0x1F;
        m_utf8Need = 1;
    } else if ((byte & 0xF0) == 0xE0) {
        m_utf8Codepoint = byte & 0x0F;
        m_utf8Need = 2;
    } else if ((byte & 0xF8) == 0xF0) {
        m_utf8Codepoint = byte & 0x07;
        m_utf8Need = 3;
    } else if (byte < 0x80) {
        handleGround(byte);
    }
}

void VtScreen::handleGround(quint8 byte)
{
    if (byte < 0x20 || byte == 0x7F) {
        handleControl(byte);
        return;
    }
    printCodepoint(char32_t(byte));
}

void VtScreen::handleControl(quint8 byte)
{
    switch (byte) {
    case 0x07: // BEL
        m_bell = true;
        break;
    case 0x08: // BS
        backspace();
        break;
    case 0x09: // HT
        tabForward();
        break;
    case 0x0A: // LF
    case 0x0B: // VT
    case 0x0C: // FF
        lineFeed();
        if (m_lineFeedNewLine)
            carriageReturn();
        break;
    case 0x0D: // CR
        carriageReturn();
        break;
    case 0x0E: // SO: активным становится G1
        m_glIndex = 1;
        break;
    case 0x0F: // SI: обратно G0
        m_glIndex = 0;
        break;
    case 0x1B: // ESC
        resetParser();
        m_state = Escape;
        break;
    default:
        break;
    }
}

void VtScreen::resetParser()
{
    m_state = Ground;
    m_params.clear();
    m_param = -1;
    m_privateMarker = 0;
    m_csiIntermediate = 0;
    m_csiHasIntermediate = false;
    m_escIntermediate = 0;
    m_escHasIntermediate = false;
    m_oscBuffer.clear();
    m_stringEscSeen = false;
    m_utf8Need = 0;
}

void VtScreen::handleEscapeByte(quint8 byte)
{
    if (byte == 0x1B) {
        // Повторный ESC перезапускает последовательность.
        resetParser();
        m_state = Escape;
        return;
    }
    if (byte < 0x20) {
        handleControl(byte);
        if (byte == 0x1B)
            m_state = Escape;
        return;
    }

    if (m_state == Charset) {
        // ESC ( <set>: m_escIntermediate хранит номер набора G0..G3.
        const int slot = std::clamp(int(m_escIntermediate), 0, 3);
        m_charsets[slot] = char32_t(byte);
        resetParser();
        return;
    }

    if (m_state == EscapeIntermediate) {
        if (m_escIntermediate == U'#' && byte == U'8') {
            // DECALN: экран целиком заполняется «E» (проверка выравнивания).
            const Cell cellFill = [] {
                Cell cell;
                cell.ch = U'E';
                return cell;
            }();
            for (int r = 0; r < m_rows; ++r)
                for (int c = 0; c < m_columns; ++c)
                    screen()[r][c] = cellFill;
        }
        resetParser();
        return;
    }

    switch (byte) {
    case U'[':
        m_state = CsiEntry;
        m_params.clear();
        m_param = -1;
        m_privateMarker = 0;
        m_csiIntermediate = 0;
        m_csiHasIntermediate = false;
        return;
    case U']':
        m_state = OscString;
        m_oscBuffer.clear();
        return;
    case U'P': // DCS
    case U'X': // SOS
    case U'^': // PM
    case U'_': // APC
        m_state = StringState;
        m_stringEscSeen = false;
        return;
    case U'(': // G0
        m_escIntermediate = 0;
        m_escHasIntermediate = true;
        m_state = Charset;
        return;
    case U')': // G1
        m_escIntermediate = 1;
        m_escHasIntermediate = true;
        m_state = Charset;
        return;
    case U'*': // G2
        m_escIntermediate = 2;
        m_escHasIntermediate = true;
        m_state = Charset;
        return;
    case U'+': // G3
        m_escIntermediate = 3;
        m_escHasIntermediate = true;
        m_state = Charset;
        return;
    case U'#':
        m_escIntermediate = U'#';
        m_escHasIntermediate = true;
        m_state = EscapeIntermediate;
        return;
    case U'%': // выбор кодировки (UTF-8) — нечего делать
        m_escIntermediate = U'%';
        m_escHasIntermediate = true;
        m_state = EscapeIntermediate;
        return;
    default:
        break;
    }

    dispatchEscape(byte);
    m_state = Ground;
}

void VtScreen::dispatchEscape(quint8 finalByte)
{
    switch (finalByte) {
    case U'7':
        saveCursor();
        break;
    case U'8':
        restoreCursor();
        break;
    case U'D': // IND
        lineFeed();
        break;
    case U'E': // NEL
        carriageReturn();
        lineFeed();
        break;
    case U'H': // HTS
        setTabStop();
        break;
    case U'M': // RI
        reverseIndex();
        break;
    case U'c': // RIS
        reset();
        break;
    case U'=': // DECKPAM
        m_applicationKeypad = true;
        break;
    case U'>': // DECKPNM
        m_applicationKeypad = false;
        break;
    case U'Z': // DECID
        reply(QByteArrayLiteral("\x1b[?6c"));
        break;
    default:
        break;
    }
}

void VtScreen::handleCsiByte(quint8 byte)
{
    if (byte == 0x1B) {
        resetParser();
        m_state = Escape;
        return;
    }
    if (byte < 0x20) {
        // C0 внутри CSI выполняются на месте (спецификация VT).
        handleControl(byte);
        return;
    }
    if (byte >= 0x40 && byte <= 0x7E) {
        dispatchCsi(byte);
        if (m_state != Escape)
            m_state = Ground;
        return;
    }

    switch (m_state) {
    case CsiEntry:
        if (byte >= U'0' && byte <= U'9') {
            m_param = byte - U'0';
            m_state = CsiParam;
        } else if (byte == U';') {
            m_params.append(-1);
            m_state = CsiParam;
        } else if (byte == U'?' || byte == U'>' || byte == U'<' || byte == U'=') {
            m_privateMarker = byte;
            m_state = CsiParam;
        } else if (byte >= 0x20 && byte <= 0x2F) {
            m_csiIntermediate = byte;
            m_csiHasIntermediate = true;
            m_state = CsiIntermediate;
        } else {
            m_state = CsiIgnore;
        }
        break;
    case CsiParam:
        if (byte >= U'0' && byte <= U'9') {
            if (m_param < 0)
                m_param = 0;
            if (m_param < 100000)
                m_param = m_param * 10 + (byte - U'0');
        } else if (byte == U';' || byte == U':') {
            m_params.append(m_param);
            m_param = -1;
            if (m_params.size() >= kMaxParams)
                m_state = CsiIgnore;
        } else if (byte >= 0x20 && byte <= 0x2F) {
            m_params.append(m_param);
            m_param = -1;
            m_csiIntermediate = byte;
            m_csiHasIntermediate = true;
            m_state = CsiIntermediate;
        } else {
            m_state = CsiIgnore;
        }
        break;
    case CsiIntermediate:
        if (byte >= 0x20 && byte <= 0x2F)
            m_csiIntermediate = byte;
        else
            m_state = CsiIgnore;
        break;
    default:
        break;
    }
}

void VtScreen::handleOscByte(quint8 byte)
{
    if (byte == 0x07) {
        finishOsc();
        m_state = Ground;
        return;
    }
    if (byte == 0x1B) {
        // ST = ESC \ ; содержимое OSC уже собрано — обработаем, а «\»
        // в состоянии Escape просто проигнорируется.
        finishOsc();
        resetParser();
        m_state = Escape;
        return;
    }
    if (m_oscBuffer.size() < 4096)
        m_oscBuffer.append(char(byte));
}

void VtScreen::handleStringByte(quint8 byte)
{
    if (byte == 0x07) {
        m_state = Ground;
        return;
    }
    if (m_stringEscSeen) {
        m_stringEscSeen = false;
        if (byte == U'\\') {
            m_state = Ground;
            return;
        }
    }
    if (byte == 0x1B) {
        m_stringEscSeen = true;
        return;
    }
}

void VtScreen::finishOsc()
{
    if (m_oscBuffer.isEmpty()) {
        m_oscBuffer.clear();
        return;
    }
    const int sep = m_oscBuffer.indexOf(';');
    bool ok = false;
    const int code = sep > 0 ? m_oscBuffer.left(sep).toInt(&ok) : -1;
    if (ok && (code == 0 || code == 2)) {
        QString title = QString::fromUtf8(m_oscBuffer.mid(sep + 1));
        title.remove(QChar(0x07));
        m_title = title.trimmed();
    }
    m_oscBuffer.clear();
}

// ---------------------------------------------------------------------------
// CSI
// ---------------------------------------------------------------------------

int VtScreen::param(int index, int fallback) const
{
    if (index < 0 || index >= m_params.size())
        return fallback;
    const int value = m_params.at(index);
    if (value <= 0)
        return fallback;
    return value;
}

void VtScreen::dispatchCsi(quint8 finalByte)
{
    if (m_param >= 0) {
        m_params.append(m_param);
        m_param = -1;
    }
    if (m_params.size() > kMaxParams)
        m_params.resize(kMaxParams);

    const int n = param(0, 1);
    const bool movesCursor = finalByte == U'A' || finalByte == U'B' || finalByte == U'C'
        || finalByte == U'D' || finalByte == U'E' || finalByte == U'F' || finalByte == U'G'
        || finalByte == U'H' || finalByte == U'f' || finalByte == U'd' || finalByte == U'a'
        || finalByte == U'e' || finalByte == U'`';

    switch (finalByte) {
    case U'A': // CUU
        m_row -= n;
        break;
    case U'B': // CUD
    case U'e': // VPR
        m_row += n;
        break;
    case U'C': // CUF
    case U'a': // HPR
        m_col += n;
        break;
    case U'D': // CUB
        m_col -= n;
        break;
    case U'E': // CNL
        m_row += n;
        m_col = 0;
        break;
    case U'F': // CPL
        m_row -= n;
        m_col = 0;
        break;
    case U'G': // CHA
    case U'`': // HPA
        m_col = n - 1;
        break;
    case U'd': // VPA
        m_row = n - 1;
        break;
    case U'H': // CUP
    case U'f': // HVP
        m_row = param(0, 1) - 1;
        m_col = param(1, 1) - 1;
        break;
    case U'J':
        eraseInDisplay(param(0, 0));
        return;
    case U'K':
        eraseInLine(param(0, 0));
        return;
    case U'L':
        insertLines(n);
        return;
    case U'M':
        deleteLines(n);
        return;
    case U'P':
        deleteChars(n);
        return;
    case U'@':
        insertChars(n);
        return;
    case U'X':
        eraseChars(n);
        return;
    case U'S':
        scrollUp(n);
        return;
    case U'T':
        scrollDown(n);
        return;
    case U'm':
        applySgr();
        return;
    case U'r': { // DECSTBM
        const int top = param(0, 1) - 1;
        const int bottom = param(1, m_rows) - 1;
        if (top < bottom && top >= 0 && bottom < m_rows) {
            m_scrollTop = top;
            m_scrollBottom = bottom;
            m_row = m_originMode ? m_scrollTop : 0;
            m_col = 0;
            m_wrapPending = false;
        }
        return;
    }
    case U'h': // SM / DECSET
    case U'l': // RM / DECRST
        setMode(finalByte == U'h');
        return;
    case U'n': // DSR
        deviceStatusReport();
        return;
    case U'c': // DA
        reply(m_csiHasIntermediate ? QByteArray() : QByteArrayLiteral("\x1b[?1;2c"));
        return;
    case U'g': // TBC
        clearTabStops(param(0, 0) == 3);
        return;
    case U's': // аналог DECSC
        saveCursor();
        return;
    case U'u': // аналог DECRC
        restoreCursor();
        return;
    case U'b': // REP: повторить последний напечатанный символ
        // Потолок — экран, а не параметр: \e[999999b разбирается как 999999, и
        // один cat бинарника печатал бы миллион символов с выталкиванием в
        // scrollback на одну escape-последовательность. Так же клампятся
        // scrollUp и insertChars — по m_rows и m_columns.
        if (m_lastPrinted) {
            const int repeat = qMin(n, m_rows * m_columns);
            for (int i = 0; i < repeat; ++i)
                printCodepoint(m_lastPrinted);
        }
        return;
    case U'I': // CHT
        tabForward(n);
        return;
    case U'Z': // CBT
        tabBackward(n);
        return;
    case U'p':
        if (m_csiHasIntermediate && m_csiIntermediate == U'!')
            softReset();
        return;
    case U'q':
        if (m_csiHasIntermediate && m_csiIntermediate == U' ')
            return; // DECSCUSR: форма курсора нас не интересует
        return;
    case U't': // window ops (иконка/размер окна) — не поддерживаем
        return;
    case U'k': // DEOL, встречается у старых приложений
        eraseInLine(0);
        return;
    default:
        return;
    }

    if (movesCursor) {
        if (m_originMode)
            m_row += m_scrollTop;
        clampCursor();
        m_wrapPending = false;
    }
}

void VtScreen::setMode(bool on)
{
    if (m_privateMarker == U'?') {
        for (int value : m_params) {
            switch (value) {
            case 1:
                m_applicationCursorKeys = on;
                break;
            case 6:
                m_originMode = on;
                m_col = 0;
                m_row = on ? m_scrollTop : 0;
                m_wrapPending = false;
                break;
            case 7:
                m_autoWrap = on;
                if (!on)
                    m_wrapPending = false;
                break;
            case 25:
                m_cursorVisible = on;
                break;
            case 47:
            case 1047:
            case 1049:
                setAlternateScreen(on);
                break;
            case 2004:
                m_bracketedPaste = on;
                break;
            default:
                // 12 (мигание), 1000..1006 (мышь), 2026 — не поддерживаем.
                break;
            }
        }
        return;
    }

    for (int value : m_params) {
        switch (value) {
        case 4:
            m_insertMode = on;
            break;
        case 20:
            m_lineFeedNewLine = on;
            break;
        default:
            break;
        }
    }
}

void VtScreen::deviceStatusReport()
{
    switch (param(0, 0)) {
    case 5:
        reply(QByteArrayLiteral("\x1b[0n"));
        break;
    case 6: {
        const int row = m_originMode ? m_row - m_scrollTop : m_row;
        QByteArray answer = "\x1b[";
        answer += QByteArray::number(row + 1);
        answer += ';';
        answer += QByteArray::number(m_col + 1);
        answer += 'R';
        reply(answer);
        break;
    }
    default:
        break;
    }
}

// ---------------------------------------------------------------------------
// SGR
// ---------------------------------------------------------------------------

int VtScreen::parseExtendedColor(int index, Color &color)
{
    // 38;5;n  — 256 цветов, 38;2;r;g;b — truecolor.
    if (index + 1 >= m_params.size())
        return index;
    const int mode = m_params.at(index + 1);
    if (mode == 5) {
        if (index + 2 < m_params.size()) {
            color = indexedColor(m_params.at(index + 2));
            return index + 2;
        }
        return index + 1;
    }
    if (mode == 2) {
        if (index + 4 < m_params.size()) {
            Color rgb;
            rgb.kind = Color::Rgb;
            rgb.red = quint8(std::clamp(m_params.at(index + 2), 0, 255));
            rgb.green = quint8(std::clamp(m_params.at(index + 3), 0, 255));
            rgb.blue = quint8(std::clamp(m_params.at(index + 4), 0, 255));
            color = rgb;
            return index + 4;
        }
        return index + 1;
    }
    // Неизвестный подформат: параметры пропускаем, цвет не меняем.
    return index + 1;
}

void VtScreen::applySgr()
{
    if (m_params.isEmpty()) {
        m_fg = Color();
        m_bg = Color();
        m_attrs = 0;
        return;
    }

    for (int i = 0; i < m_params.size(); ++i) {
        const int value = m_params.at(i);
        switch (value) {
        case 0:
            m_fg = Color();
            m_bg = Color();
            m_attrs = 0;
            break;
        case 1: m_attrs |= AttrBold; break;
        case 2: m_attrs |= AttrDim; break;
        case 3: m_attrs |= AttrItalic; break;
        case 4: m_attrs |= AttrUnderline; break;
        case 5:
        case 6: m_attrs |= AttrBlink; break;
        case 7: m_attrs |= AttrReverse; break;
        case 8: m_attrs |= AttrHidden; break;
        case 9: m_attrs |= AttrStrike; break;
        case 21: m_attrs &= quint16(~AttrBold); break;
        case 22: m_attrs &= quint16(~(AttrBold | AttrDim)); break;
        case 23: m_attrs &= quint16(~AttrItalic); break;
        case 24: m_attrs &= quint16(~AttrUnderline); break;
        case 25: m_attrs &= quint16(~AttrBlink); break;
        case 27: m_attrs &= quint16(~AttrReverse); break;
        case 28: m_attrs &= quint16(~AttrHidden); break;
        case 29: m_attrs &= quint16(~AttrStrike); break;
        case 38:
            i = parseExtendedColor(i, m_fg);
            break;
        case 39:
            m_fg = Color();
            break;
        case 48:
            i = parseExtendedColor(i, m_bg);
            break;
        case 49:
            m_bg = Color();
            break;
        default:
            if (value >= 30 && value <= 37)
                m_fg = indexedColor(value - 30);
            else if (value >= 40 && value <= 47)
                m_bg = indexedColor(value - 40);
            else if (value >= 90 && value <= 97)
                m_fg = indexedColor(value - 90 + 8);
            else if (value >= 100 && value <= 107)
                m_bg = indexedColor(value - 100 + 8);
            break;
        }
    }
}

void VtScreen::softReset()
{
    m_fg = Color();
    m_bg = Color();
    m_attrs = 0;
    m_insertMode = false;
    m_originMode = false;
    m_autoWrap = true;
    m_applicationCursorKeys = false;
    m_applicationKeypad = false;
    m_cursorVisible = true;
    m_scrollTop = 0;
    m_scrollBottom = m_rows - 1;
    m_saved = SavedCursor();
    for (char32_t &set : m_charsets)
        set = U'B';
    m_glIndex = 0;
    m_wrapPending = false;
}

// ---------------------------------------------------------------------------
// Вывод символов
// ---------------------------------------------------------------------------

bool VtScreen::isWideCodepoint(char32_t ch)
{
    // Упрощённая таблица East Asian Wide/Fullwidth: для терминала хватает
    // того, что реально встречается (CJK, эмодзи, полноширинные формы).
    return (ch >= 0x1100 && ch <= 0x115F) || (ch >= 0x2E80 && ch <= 0x303E)
        || (ch >= 0x3041 && ch <= 0x33FF) || (ch >= 0x3400 && ch <= 0x4DBF)
        || (ch >= 0x4E00 && ch <= 0x9FFF) || (ch >= 0xA000 && ch <= 0xA4CF)
        || (ch >= 0xAC00 && ch <= 0xD7A3) || (ch >= 0xF900 && ch <= 0xFAFF)
        || (ch >= 0xFE30 && ch <= 0xFE4F) || (ch >= 0xFF00 && ch <= 0xFF60)
        || (ch >= 0xFFE0 && ch <= 0xFFE6) || (ch >= 0x1F300 && ch <= 0x1F64F)
        || (ch >= 0x1F900 && ch <= 0x1F9FF) || (ch >= 0x20000 && ch <= 0x3FFFD);
}

void VtScreen::printCodepoint(char32_t ch)
{
    if (ch == 0)
        return;
    if (ch < 0x20) {
        handleControl(quint8(ch));
        return;
    }
    if (m_charsets[m_glIndex] == U'0')
        ch = decGraphics(ch);

    m_lastPrinted = ch;
    m_scrollOffset = 0;

    const bool wide = isWideCodepoint(ch);
    if (m_wrapPending) {
        m_wrapPending = false;
        if (m_autoWrap) {
            m_col = 0;
            lineFeed();
        }
    }
    if (wide && m_col + 1 >= m_columns) {
        if (m_autoWrap) {
            m_col = 0;
            lineFeed();
        } else {
            // Места на широкий символ нет — не оставляем половинку.
            return;
        }
    }
    if (m_insertMode)
        insertChars(wide ? 2 : 1);

    Cell cell;
    cell.ch = ch;
    cell.fg = m_fg;
    cell.bg = m_bg;
    cell.attrs = m_attrs;
    cell.wide = wide ? 1 : 0;
    putCell(m_row, m_col, cell);
    if (wide) {
        Cell tail;
        tail.ch = U' ';
        tail.fg = m_fg;
        tail.bg = m_bg;
        tail.attrs = m_attrs;
        tail.wide = 2;
        putCell(m_row, m_col + 1, tail);
    }

    m_col += wide ? 2 : 1;
    if (m_col >= m_columns) {
        if (m_autoWrap) {
            m_col = m_columns - 1;
            m_wrapPending = true;
        } else {
            m_col = m_columns - 1;
        }
    }
}

void VtScreen::putCell(int row, int column, const Cell &cell)
{
    if (row < 0 || row >= m_rows || column < 0 || column >= m_columns)
        return;
    Line &line = screen()[row];

    // Разрезать пару широкого символа нельзя: половинка останется висеть.
    if (line[column].wide == 1 && column + 1 < m_columns)
        line[column + 1] = Cell();
    else if (line[column].wide == 2 && column > 0)
        line[column - 1] = Cell();
    // Новая ячейка — лид пары: её будущий хвост чистим. Обратный случай
    // (хвост пишется поверх) лид не трогает: его только что поставили.
    if (cell.wide == 1 && column + 1 < m_columns)
        line[column + 1] = Cell();

    line[column] = cell;
}

void VtScreen::alignWideAt(int row, int column)
{
    if (row < 0 || row >= m_rows || column < 0 || column >= m_columns)
        return;
    Line &line = screen()[row];
    const Cell &cell = line[column];
    if (cell.wide == 2 && (column == 0 || line[column - 1].wide != 1))
        line[column] = Cell();
    else if (cell.wide == 1 && (column + 1 >= m_columns || line[column + 1].wide != 2))
        line[column] = Cell();
}

void VtScreen::eraseCells(int row, int from, int to)
{
    if (row < 0 || row >= m_rows)
        return;
    from = std::clamp(from, 0, m_columns);
    to = std::clamp(to, 0, m_columns);
    Line &line = screen()[row];
    Cell blank;
    blank.bg = m_bg;
    for (int column = from; column < to; ++column)
        line[column] = blank;
    // Границы могли разрезать широкий символ — чистим половинки.
    if (from > 0)
        alignWideAt(row, from - 1);
    if (from < m_columns)
        alignWideAt(row, from);
    if (to > 0)
        alignWideAt(row, to - 1);
    if (to < m_columns)
        alignWideAt(row, to);
}

void VtScreen::lineFeed()
{
    m_wrapPending = false;
    m_scrollOffset = 0;
    if (m_row == m_scrollBottom) {
        scrollUp(1);
    } else if (m_row < m_rows - 1) {
        ++m_row;
    }
}

void VtScreen::reverseIndex()
{
    m_wrapPending = false;
    if (m_row == m_scrollTop)
        scrollDown(1);
    else if (m_row > 0)
        --m_row;
}

void VtScreen::carriageReturn()
{
    m_col = 0;
    m_wrapPending = false;
}

void VtScreen::backspace()
{
    if (m_col > 0)
        --m_col;
    m_wrapPending = false;
}

void VtScreen::tabForward(int count)
{
    for (int i = 0; i < count; ++i) {
        int next = m_columns - 1;
        for (int stop : m_tabs) {
            if (stop > m_col) {
                next = stop;
                break;
            }
        }
        m_col = std::min(next, m_columns - 1);
    }
    m_wrapPending = false;
}

void VtScreen::tabBackward(int count)
{
    for (int i = 0; i < count; ++i) {
        int prev = 0;
        for (int stop : m_tabs) {
            if (stop < m_col)
                prev = stop;
            else
                break;
        }
        m_col = prev;
    }
    m_wrapPending = false;
}

void VtScreen::setTabStop()
{
    if (m_col <= 0 || m_col >= m_columns)
        return;
    if (!m_tabs.contains(m_col)) {
        m_tabs.append(m_col);
        std::sort(m_tabs.begin(), m_tabs.end());
    }
}

void VtScreen::clearTabStops(bool all)
{
    if (all)
        m_tabs.clear();
    else
        m_tabs.removeAll(m_col);
}

void VtScreen::pushScrollback(const Line &line)
{
    if (m_altActive)
        return;
    m_scrollback.push_back(line);
    while (int(m_scrollback.size()) > kMaxScrollback)
        m_scrollback.pop_front();
    m_scrollOffset = std::clamp(m_scrollOffset, 0, int(m_scrollback.size()));
}

void VtScreen::scrollUp(int lines)
{
    lines = std::clamp(lines, 1, m_rows);
    for (int n = 0; n < lines; ++n) {
        // В историю уходит только верх экрана основного буфера: прокрутка
        // внутри региона (редактор в vim) не должна засорять scrollback.
        if (m_scrollTop == 0 && !m_altActive)
            pushScrollback(screen().first());
        for (int row = m_scrollTop; row < m_scrollBottom; ++row)
            screen()[row] = screen()[row + 1];
        screen()[m_scrollBottom] = makeLine();
    }
}

void VtScreen::scrollDown(int lines)
{
    lines = std::clamp(lines, 1, m_rows);
    for (int n = 0; n < lines; ++n) {
        for (int row = m_scrollBottom; row > m_scrollTop; --row)
            screen()[row] = screen()[row - 1];
        screen()[m_scrollTop] = makeLine();
    }
}

void VtScreen::insertLines(int count)
{
    if (m_row < m_scrollTop || m_row > m_scrollBottom)
        return;
    count = std::clamp(count, 1, m_scrollBottom - m_row + 1);
    for (int n = 0; n < count; ++n) {
        for (int row = m_scrollBottom; row > m_row; --row)
            screen()[row] = screen()[row - 1];
        screen()[m_row] = makeLine();
    }
    m_col = 0;
    m_wrapPending = false;
}

void VtScreen::deleteLines(int count)
{
    if (m_row < m_scrollTop || m_row > m_scrollBottom)
        return;
    count = std::clamp(count, 1, m_scrollBottom - m_row + 1);
    for (int n = 0; n < count; ++n) {
        for (int row = m_row; row < m_scrollBottom; ++row)
            screen()[row] = screen()[row + 1];
        screen()[m_scrollBottom] = makeLine();
    }
    m_col = 0;
    m_wrapPending = false;
}

void VtScreen::insertChars(int count)
{
    if (m_row < 0 || m_row >= m_rows)
        return;
    Line &line = screen()[m_row];
    count = std::clamp(count, 1, m_columns - m_col);
    Cell blank;
    blank.bg = m_bg;
    for (int column = m_columns - 1; column >= m_col + count; --column)
        line[column] = line[column - count];
    for (int column = m_col; column < m_col + count; ++column)
        line[column] = blank;
    for (int column = 0; column < m_columns; ++column)
        alignWideAt(m_row, column);
    m_wrapPending = false;
}

void VtScreen::deleteChars(int count)
{
    if (m_row < 0 || m_row >= m_rows)
        return;
    Line &line = screen()[m_row];
    count = std::clamp(count, 1, m_columns - m_col);
    Cell blank;
    blank.bg = m_bg;
    for (int column = m_col; column < m_columns - count; ++column)
        line[column] = line[column + count];
    for (int column = m_columns - count; column < m_columns; ++column)
        line[column] = blank;
    for (int column = 0; column < m_columns; ++column)
        alignWideAt(m_row, column);
    m_wrapPending = false;
}

void VtScreen::eraseChars(int count)
{
    if (m_row < 0 || m_row >= m_rows)
        return;
    count = std::clamp(count, 1, m_columns - m_col);
    eraseCells(m_row, m_col, m_col + count);
    m_wrapPending = false;
}

void VtScreen::eraseInDisplay(int mode)
{
    switch (mode) {
    case 0:
        eraseCells(m_row, m_col, m_columns);
        for (int row = m_row + 1; row < m_rows; ++row)
            eraseCells(row, 0, m_columns);
        break;
    case 1:
        for (int row = 0; row < m_row; ++row)
            eraseCells(row, 0, m_columns);
        eraseCells(m_row, 0, m_col + 1);
        break;
    case 2:
    case 3:
        for (int row = 0; row < m_rows; ++row)
            eraseCells(row, 0, m_columns);
        if (mode == 3)
            m_scrollback.clear();
        break;
    default:
        break;
    }
    m_wrapPending = false;
}

void VtScreen::eraseInLine(int mode)
{
    switch (mode) {
    case 0:
        eraseCells(m_row, m_col, m_columns);
        break;
    case 1:
        eraseCells(m_row, 0, m_col + 1);
        break;
    case 2:
        eraseCells(m_row, 0, m_columns);
        break;
    default:
        break;
    }
    m_wrapPending = false;
}

void VtScreen::clampCursor()
{
    m_row = std::clamp(m_row, 0, m_rows - 1);
    m_col = std::clamp(m_col, 0, m_columns - 1);
}

void VtScreen::captureCursor(SavedCursor &slot)
{
    slot.row = m_row;
    slot.col = m_col;
    slot.fg = m_fg;
    slot.bg = m_bg;
    slot.attrs = m_attrs;
    slot.originMode = m_originMode;
    slot.autoWrap = m_autoWrap;
    for (int i = 0; i < 4; ++i)
        slot.charsets[i] = m_charsets[i];
}

void VtScreen::applyCursor(const SavedCursor &slot)
{
    m_row = slot.row;
    m_col = slot.col;
    m_fg = slot.fg;
    m_bg = slot.bg;
    m_attrs = slot.attrs;
    m_originMode = slot.originMode;
    m_autoWrap = slot.autoWrap;
    for (int i = 0; i < 4; ++i)
        m_charsets[i] = slot.charsets[i];
    clampCursor();
    m_wrapPending = false;
}

void VtScreen::saveCursor()
{
    captureCursor(m_saved);
}

void VtScreen::restoreCursor()
{
    applyCursor(m_saved);
}

void VtScreen::setAlternateScreen(bool on)
{
    if (on == m_altActive)
        return;
    if (on) {
        // 1049 сохраняет курсор основного экрана и возвращает его при выходе.
        // Именно текущую позицию, а не слот DECSC: приложение могло ни разу
        // не звать ESC 7.
        captureCursor(m_altSaved);
        for (Line &line : m_altCells)
            line = makeLine();
        m_altActive = true;
    } else {
        m_altActive = false;
        applyCursor(m_altSaved);
    }
    m_scrollOffset = 0;
    m_wrapPending = false;
}
