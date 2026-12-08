#include "CommandLineTracker.h"

#include <QtCore/QtGlobal>

namespace {
// Маркеры bracketed paste: их байты приходят в поток ввода, но строку они не
// меняют — за ними идёт обычный текст.
const QByteArray kPasteStart = QByteArrayLiteral("\x1b[200~");
const QByteArray kPasteEnd = QByteArrayLiteral("\x1b[201~");
} // namespace

QStringList CommandLineTracker::feed(const QByteArray &data)
{
    QStringList completed;
    for (const char raw : data) {
        const auto byte = static_cast<unsigned char>(raw);

        // Управляющие последовательности разбираются до накопителя: их байты
        // в команду не попадают.
        switch (m_skip) {
        case SkipEscape:
            m_sequence = QByteArrayLiteral("\x1b");
            if (byte == '[') {
                m_sequence.append(raw);
                m_skip = SkipCsi;
            } else if (byte == 'O') {
                m_skip = SkipOneByte;
                taint();
            } else if (byte == ']') {
                m_skip = SkipOsc;
                taint();
            } else {
                // Alt+клавиша: ESC и символ. Набранное перед этим неизвестно.
                m_skip = SkipNone;
                taint();
            }
            continue;
        case SkipCsi:
            m_sequence.append(raw);
            if (byte >= 0x40 && byte <= 0x7e) {
                m_skip = SkipNone;
                if (m_sequence != kPasteStart && m_sequence != kPasteEnd)
                    taint();
                m_sequence.clear();
            }
            continue;
        case SkipOneByte:
            m_skip = SkipNone;
            continue;
        case SkipOsc:
            if (byte == 0x07)
                m_skip = SkipNone;
            else if (byte == 0x1b)
                m_skip = SkipOneByte; // ST — ESC и обратный слэш
            continue;
        case SkipNone:
            break;
        }

        if (byte == 0x1b) {
            // Что за последовательность — станет ясно со следующего байта.
            m_skip = SkipEscape;
            continue;
        }
        if (byte == '\r' || byte == '\n') {
            const QString command = QString::fromUtf8(m_buffer).trimmed();
            if (!command.isEmpty() && !m_tainted)
                completed.append(command);
            m_buffer.clear();
            m_tainted = false;
            continue;
        }
        if (byte == 0x7f || byte == 0x08) {
            // Backspace — вместе с хвостом UTF-8: иначе от кириллицы остаются
            // обрывки байтов и команда в истории выглядит мусором.
            int length = m_buffer.size();
            while (length > 0
                   && (static_cast<unsigned char>(m_buffer.at(length - 1)) & 0xc0) == 0x80)
                --length;
            if (length > 0)
                --length;
            m_buffer.truncate(length);
            continue;
        }
        if (byte == 0x03 || byte == 0x15 || byte == 0x04) {
            // Ctrl+C/Ctrl+U/Ctrl+D — строку сняли или она ушла в EOF, приглашение
            // будет новым: испорченность снимается вместе со строкой.
            m_buffer.clear();
            m_tainted = false;
            continue;
        }
        if (byte < 0x20) {
            // Tab — автодополнение: строку меняет оболочка, а не накопитель.
            taint();
            continue;
        }
        if (m_buffer.size() >= kMaxLine) {
            m_buffer.clear();
            taint();
            continue;
        }
        m_buffer.append(raw);
    }
    return completed;
}

void CommandLineTracker::reset()
{
    m_buffer.clear();
    m_sequence.clear();
    m_skip = SkipNone;
    m_tainted = false;
}

void CommandLineTracker::taint()
{
    m_buffer.clear();
    m_tainted = true;
}
