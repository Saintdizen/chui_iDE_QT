#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QString>
#include <QtCore/QVector>

#include <deque>

// VtScreen — состояние экрана терминала и парсер байтового потока от PTY.
//
// Здесь нет ни процесса, ни Qt GUI: класс принимает байты и держит сетку
// ячеек, курсор, перо, режимы. Разделение нужно, чтобы парсер проверялся
// тестами без псевдотерминала, а рендер (TerminalItem) читал готовое
// состояние и ничего не разбирал.
//
// Поддержано из VT100/xterm: печать UTF-8 и DEC special graphics (псевдографика
// ncurses/htop), автоперенос, режим вставки, регион прокрутки, scrollback,
// альтернативный экран, SGR (16/256 цветов и truecolor), сохранение и
// восстановление курсора, ED/EL/ICH/DCH/ECH/IL/DL/SU/SD, ответы DSR и DA,
// заголовок окна через OSC 0/2, bracketed paste и application cursor keys как
// флаги для ввода.
class VtScreen
{
public:
    enum Attr : quint16 {
        AttrBold = 1 << 0,
        AttrDim = 1 << 1,
        AttrItalic = 1 << 2,
        AttrUnderline = 1 << 3,
        AttrBlink = 1 << 4,
        AttrReverse = 1 << 5,
        AttrHidden = 1 << 6,
        AttrStrike = 1 << 7,
    };

    struct Color {
        enum Kind : quint8 { Default = 0, Indexed = 1, Rgb = 2 };

        quint8 kind = Default;
        quint8 index = 0;
        quint8 red = 0;
        quint8 green = 0;
        quint8 blue = 0;

        bool operator==(const Color &other) const = default;
    };

    struct Cell {
        char32_t ch = U' ';
        Color fg;
        Color bg;
        // Битовая маска Attr.
        quint16 attrs = 0;
        // 0 — обычная ячейка, 1 — первая половина широкого символа,
        // 2 — вторая (в ней текста нет: она занята соседкой слева).
        quint8 wide = 0;

        bool operator==(const Cell &other) const = default;
    };

    explicit VtScreen(int columns = 80, int rows = 24);

    int columns() const { return m_columns; }
    int rows() const { return m_rows; }
    void resize(int columns, int rows);

    // Байты от псевдотерминала. Инкрементальный UTF-8: последовательность
    // может разрезаться между двумя порциями чтения.
    void feed(const QByteArray &bytes);
    // То же самое для готовой строки — удобно тестам и вставке в буфер.
    void feedText(const QString &text);

    // Полный сброс (ESC c, RIS).
    void reset();
    void clearScrollback();

    // Строка row: 0 — верх видимой сетки, отрицательные — история (scrollback),
    // -scrollbackCount() — самая старая сохранённая строка.
    const Cell &cellAt(int row, int column) const;

    int scrollbackCount() const { return int(m_scrollback.size()); }
    // На сколько строк вид сдвинут вверх от «живого» низа (0 — низ).
    int scrollOffset() const { return m_scrollOffset; }
    // Положительное значение — вверх, к старым строкам.
    void scrollBy(int lines);
    void scrollToBottom();

    bool cursorVisible() const { return m_cursorVisible && m_scrollOffset == 0; }
    int cursorRow() const { return m_row; }
    int cursorColumn() const { return m_col; }
    bool alternateScreen() const { return m_altActive; }

    // Режимы, которые нужны слою ввода: стрелки в «прикладном» виде и
    // вставка в обёртке bracketed paste.
    bool applicationCursorKeys() const { return m_applicationCursorKeys; }
    bool bracketedPaste() const { return m_bracketedPaste; }
    bool applicationKeypad() const { return m_applicationKeypad; }

    // Ответы терминала (DSR/DA), которые сессия обязана отправить в PTY.
    QByteArray takeReply();
    // BEL с момента прошлого вызова: звонок в UI, а не в ядре.
    bool takeBell();

    QString title() const { return m_title; }

    // Текст строки row одной ячейкой на символ: ровно колонка ячейки =
    // колонка символа. Нужен разбору ссылок «файл:строка» в терминале: без
    // такой точности клик по ссылке уезжал бы на символ при широких
    // символах в строке. Хвостовые пробелы срезаны; вторая половина широкого
    // символа и символ вне BMP заменяются пробелом и U+FFFD — это текст для
    // разбора, а не для показа, и вид на экране от этого не меняется.
    QString rowText(int row) const;

    static bool isWideCodepoint(char32_t ch);

    // Предел истории: длинный вывод не должен съедать память.
    static constexpr int kMaxScrollback = 5000;

private:
    using Line = QVector<Cell>;

    enum State {
        Ground,
        Escape,
        EscapeIntermediate,
        Charset,
        CsiEntry,
        CsiParam,
        CsiIntermediate,
        CsiIgnore,
        OscString,
        StringState, // DCS/SOS/PM/APC: пропускаем до ST
    };

    // Сохранённый курсор (DECSC или позиция на момент входа в alt-экран).
    struct SavedCursor {
        int row = 0;
        int col = 0;
        Color fg;
        Color bg;
        quint16 attrs = 0;
        bool originMode = false;
        bool autoWrap = true;
        char32_t charsets[4] = {U'B', U'B', U'B', U'B'};
    };

    // --- буферы строк ---
    QVector<Line> &screen() { return m_altActive ? m_altCells : m_mainCells; }
    const QVector<Line> &screen() const { return m_altActive ? m_altCells : m_mainCells; }
    Line &lineAt(int row) { return screen()[row]; }
    Line makeLine() const;

    // --- парсер ---
    void feedByte(quint8 byte);
    void decodeUtf8(quint8 byte);
    void handleGround(quint8 byte);
    void handleControl(quint8 byte);
    void handleEscapeByte(quint8 byte);
    void handleCsiByte(quint8 byte);
    void handleOscByte(quint8 byte);
    void handleStringByte(quint8 byte);
    void dispatchCsi(quint8 finalByte);
    void dispatchEscape(quint8 finalByte);
    void applySgr();
    void resetParser();
    void setMode(bool on);
    void deviceStatusReport();
    void reply(const QByteArray &bytes) { m_reply += bytes; }
    void finishOsc();
    int parseExtendedColor(int index, Color &color);

    // --- вывод символов и операции экрана ---
    void printCodepoint(char32_t ch);
    void putCell(int row, int column, const Cell &cell);
    void eraseCells(int row, int from, int to);
    void lineFeed();
    void reverseIndex();
    void carriageReturn();
    void backspace();
    void tabForward(int count = 1);
    void tabBackward(int count = 1);
    void setTabStop();
    void clearTabStops(bool all);
    void scrollUp(int lines);
    void scrollDown(int lines);
    void insertLines(int count);
    void deleteLines(int count);
    void insertChars(int count);
    void deleteChars(int count);
    void eraseChars(int count);
    void eraseInDisplay(int mode);
    void eraseInLine(int mode);
    void pushScrollback(const Line &line);
    void clampCursor();
    void saveCursor();
    void restoreCursor();
    void captureCursor(SavedCursor &slot);
    void applyCursor(const SavedCursor &slot);
    void setAlternateScreen(bool on);
    void softReset();
    void alignWideAt(int row, int column);

    int param(int index, int fallback) const;
    int scrollTop() const { return m_scrollTop; }
    int scrollBottom() const { return m_scrollBottom; }

    // --- состояние ---
    int m_columns = 80;
    int m_rows = 24;
    QVector<Line> m_mainCells;
    QVector<Line> m_altCells;
    std::deque<Line> m_scrollback;

    int m_row = 0;
    int m_col = 0;
    bool m_wrapPending = false;
    bool m_cursorVisible = true;
    int m_scrollOffset = 0;

    Color m_fg;
    Color m_bg;
    quint16 m_attrs = 0;

    bool m_autoWrap = true;
    bool m_insertMode = false;
    bool m_originMode = false;
    bool m_lineFeedNewLine = false;
    bool m_applicationCursorKeys = false;
    bool m_applicationKeypad = false;
    bool m_bracketedPaste = false;
    bool m_altActive = false;

    int m_scrollTop = 0;
    int m_scrollBottom = 23;

    QVector<int> m_tabs;

    SavedCursor m_saved;
    SavedCursor m_altSaved;

    // Кодировки G0..G3: U'B' — ASCII, U'0' — DEC special graphics.
    char32_t m_charsets[4] = {U'B', U'B', U'B', U'B'};
    int m_glIndex = 0; // какой набор активен как GL (SO/SI)

    // --- парсер ---
    State m_state = Ground;
    QVector<int> m_params;
    int m_param = -1;          // текущий набираемый параметр, -1 — пусто
    quint8 m_privateMarker = 0;
    quint8 m_csiIntermediate = 0;
    bool m_csiHasIntermediate = false;
    quint8 m_escIntermediate = 0;
    bool m_escHasIntermediate = false;
    QByteArray m_oscBuffer;
    bool m_stringEscSeen = false;

    // Инкрементальный UTF-8.
    char32_t m_utf8Codepoint = 0;
    int m_utf8Need = 0;
    char32_t m_lastPrinted = 0;

    QByteArray m_reply;
    bool m_bell = false;
    QString m_title;

    // Пары wide-символов при частичном перезаписывании не должны оставлять
    // «половинку»: вторая ячейка затирается вместе с первой.
    static constexpr int kMaxParams = 32;
};
