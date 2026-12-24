#pragma once

#include <algorithm>

// Пределы размеров терминала — одни на обоих концах: экран (VtScreen) и
// дочерний процесс (TerminalProcess). Раньше экран резал строки до 400, а
// процесс до 1000: терминал выше 400 строк получал PTY, которого модель
// экрана не знает, и нижние строки тихо пропадали.
namespace TerminalLimits {

constexpr int kMaxColumns = 1000;
constexpr int kMaxRows = 400;

inline int clampColumns(int columns)
{
    return std::clamp(columns, 1, kMaxColumns);
}

inline int clampRows(int rows)
{
    return std::clamp(rows, 1, kMaxRows);
}

} // namespace TerminalLimits
