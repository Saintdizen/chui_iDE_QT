#pragma once

#include <QFont>

// Сглаживание текста — одна настройка на всё приложение.
//
// Шрифты набора (Inter для интерфейса, JetBrains Mono для кода) рисует
// FreeType, а он по умолчанию вписывает контуры в сетку пикселей: буквы
// контрастнее, но у моноширинного шрифта гуляет шаг, а строчные обрастают
// зубцами. PreferNoHinting — гладкие глифы и ровные горизонтальные интервалы,
// как на macOS. PreferAntialias снимает запрет на сглаживание, если он пришёл
// из платформенной темы (обычно на Linux сглаживание и так включено, но
// полагаться на это нельзя).
//
// Мест три, и все обязаны звать apply(): шрифт приложения в main.cpp (его
// наследует QML через QQuickTheme), TerminalItem::m_font и
// CodeEditorItem::m_editorFont — эти два собирают QFont сами, минуя
// QApplication::font(). Заголовок общий, чтобы настройка не разъехалась.
namespace FontRendering {

inline void apply(QFont &font)
{
    font.setHintingPreference(QFont::PreferNoHinting);

    // Набор флагов пишется целиком, поэтому чужой NoAntialias снимаем явно, а не
    // дописываем PreferAntialias рядом с ним: вместе они противоречат друг
    // другу, и Qt разрешил бы спор как повезёт.
    const int strategy = int(font.styleStrategy());
    font.setStyleStrategy(
        QFont::StyleStrategy((strategy & ~QFont::NoAntialias) | QFont::PreferAntialias));
}

} // namespace FontRendering
