#include "KeyboardLayout.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QString>
#include <QWindow>

namespace {

// Физическая позиция клавиши: кириллическая буква и клавиша QWERTY, которая
// стоит на том же месте. Русская раскладка идёт по трём рядам, а не по
// алфавиту, поэтому алфавитный порядок здесь смысла не имеет.
struct Letter
{
    char32_t cyrillic;
    Qt::Key latin;
};

constexpr Letter kLetters[] = {
    // верхний ряд: й ц у к е н г ш щ з х ъ
    {U'Й', Qt::Key_Q},
    {U'Ц', Qt::Key_W},
    {U'У', Qt::Key_E},
    {U'К', Qt::Key_R},
    {U'Е', Qt::Key_T},
    {U'Н', Qt::Key_Y},
    {U'Г', Qt::Key_U},
    {U'Ш', Qt::Key_I},
    {U'Щ', Qt::Key_O},
    {U'З', Qt::Key_P},
    {U'Х', Qt::Key_BracketLeft},
    {U'Ъ', Qt::Key_BracketRight},
    // домашний ряд: ф ы в а п р о л д ж э
    {U'Ф', Qt::Key_A},
    {U'Ы', Qt::Key_S},
    {U'В', Qt::Key_D},
    {U'А', Qt::Key_F},
    {U'П', Qt::Key_G},
    {U'Р', Qt::Key_H},
    {U'О', Qt::Key_J},
    {U'Л', Qt::Key_K},
    {U'Д', Qt::Key_L},
    {U'Ж', Qt::Key_Semicolon},
    {U'Э', Qt::Key_Apostrophe},
    // нижний ряд: я ч с м и т ь б ю
    {U'Я', Qt::Key_Z},
    {U'Ч', Qt::Key_X},
    {U'С', Qt::Key_C},
    {U'М', Qt::Key_V},
    {U'И', Qt::Key_B},
    {U'Т', Qt::Key_N},
    {U'Ь', Qt::Key_M},
    {U'Б', Qt::Key_Comma},
    {U'Ю', Qt::Key_Period},
};

} // namespace

Qt::Key KeyboardLayout::latinKey(int key)
{
    for (const Letter &letter : kLetters) {
        const int upper = int(letter.cyrillic);
        // Строчная отличается от заглавной ровно на 0x20 во всём блоке А-Я
        // (0x410–0x42f): второй половины таблицы не нужно.
        if (key == upper || key == upper + 0x20)
            return letter.latin;
    }
    // «Ё» стоит в стороне от ряда: заглавная 0x401, строчная 0x451.
    if (key == U'Ё' || key == U'ё')
        return Qt::Key_QuoteLeft;
    return Qt::Key_unknown;
}

bool KeyboardLayout::shouldTranslate(int key, Qt::KeyboardModifiers modifiers)
{
    if (latinKey(key) == Qt::Key_unknown)
        return false;
    const bool control = modifiers.testFlag(Qt::ControlModifier);
    const bool alt = modifiers.testFlag(Qt::AltModifier);
    // Ровно один из двух: AltGr приходит как Ctrl+Alt, и это ввод символа.
    if (control == alt)
        return false;
    // Super оставляем системе: там свои ярлыки.
    if (modifiers.testFlag(Qt::MetaModifier))
        return false;
    return true;
}

KeyboardLayoutFilter::KeyboardLayoutFilter(QObject *parent)
    : QObject(parent)
{
}

bool KeyboardLayoutFilter::eventFilter(QObject *receiver, QEvent *event)
{
    if (m_injecting)
        return QObject::eventFilter(receiver, event);

    const QEvent::Type type = event->type();
    if (type != QEvent::KeyPress && type != QEvent::KeyRelease)
        return QObject::eventFilter(receiver, event);

    auto *key = static_cast<QKeyEvent *>(event);
    if (!KeyboardLayout::shouldTranslate(key->key(), key->modifiers()))
        return QObject::eventFilter(receiver, event);

    // Кому отдать переведённое — тому же окну, что получило оригинал: тогда
    // путь ровно такой, как у настоящей латинской клавиши (сначала Shortcut,
    // потом Keys.onPressed у того, у кого фокус), и подделывать больше нечего.
    QWindow *window = qobject_cast<QWindow *>(receiver);
    if (!window)
        window = QGuiApplication::focusWindow();
    if (!window)
        return QObject::eventFilter(receiver, event);

    // Текст не переносим: у команды его нет, а кириллическая буква, дошедшая до
    // поля ввода, стала бы вторым нажатием. Нажатие и отпускание переводятся
    // одинаково — иначе Qt считал бы клавишу зажатой.
    const QKeyEvent translated(type, KeyboardLayout::latinKey(key->key()), key->modifiers(),
                               QString(), key->isAutoRepeat(), key->count());
    m_injecting = true;
    QCoreApplication::sendEvent(window, const_cast<QKeyEvent *>(&translated));
    m_injecting = false;
    ++m_translated;
    // Оригинал дальше не идёт: кириллическая буква уже переведена.
    return true;
}
