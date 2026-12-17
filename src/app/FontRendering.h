#pragma once

#include <QFont>

// Сглаживание и вес текста — одна настройка на всё приложение.
//
// Шрифты набора (Inter Variable для интерфейса, JetBrains Mono для кода)
// рисует FreeType, а он по умолчанию вписывает контуры в сетку пикселей:
// буквы контрастнее, но у моноширинного шрифта гуляет шаг, а строчные
// обрастают зубцами. PreferNoHinting — гладкие глифы и ровные горизонтальные
// интервалы, как на macOS. PreferAntialias снимает запрет на сглаживание, если
// он пришёл из платформенной темы (обычно на Linux сглаживание и так включено,
// но полагаться на это нельзя).
//
// Оба набора переменные (ось wght), поэтому вес задаётся осью, а не
// QFont::setWeight: на переменном шрифте Qt не переносит weight в ось — 500 и
// 400 рисуются одинаково, — а с 700 поверх оси включает синтетическое
// утолщение (обводку контура). На 13 px обводка добавляет штриху серые каёмки:
// выходит мыло, ровно то, от которого мы уходим. Ось даёт честное начертание,
// как на macOS: тело чуть плотнее Regular (kTextWeight) — на тёмной теме
// тонкие штрихи «сыпятся», — а жирный — настоящие 700 (kBoldWeight).
//
// Мест три, и все обязаны звать apply(): шрифт приложения в main.cpp (его
// наследует QML через QQuickTheme), TerminalItem::m_font и шрифт редактора в
// CodeEditorItem — эти два собирают QFont сами, минуя QApplication::font().
// Заголовок общий, чтобы настройка не разъехалась.
namespace FontRendering {

// Вес тела текста и жирного — в единицах оси wght (Inter Variable 100..900,
// JetBrains Mono 100..800). QML берёт те же два числа из Theme.textAxes и
// Theme.boldAxes: там вес задаётся свойством font.variableAxes.
inline constexpr float kTextWeight = 450.f;
inline constexpr float kBoldWeight = 700.f;

// Сглаживание: без хинтинга, с серым AA.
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

// Вес — осью wght. QFont::Normal здесь не «обычный вес», а требование не
// вмешиваться: с любым weight ≥ 700 Qt доклеил бы к оси синтетическое
// утолщение. Ставить после apply(), на каждый QFont, который идёт в отрисовку.
inline void setWeight(QFont &font, float wght)
{
    font.setWeight(QFont::Normal);
    font.setVariableAxis(QFont::Tag("wght"), wght);
}

} // namespace FontRendering
