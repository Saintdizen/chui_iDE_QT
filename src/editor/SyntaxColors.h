#pragma once

// Палитра подсветки — одна на правила C++, дерево разбора (LSP) и разбор
// markdown в ленте чата: до этого одинаковые hex-строки лежали в трёх местах
// (CppHighlighter.cpp, Markdown.cpp, ChatFeedHtml), и они уже начали
// расходиться. Значения совпадают с цветами темы редактора (qml/ui/Theme.qml):
// QML-часть берёт их оттуда, здесь — для C++ и HTML, собранного до QML.
namespace SyntaxColors {

constexpr auto keyword = "#569cd6";
constexpr auto type = "#4ec9b0";
constexpr auto function = "#dcdcaa";
constexpr auto variable = "#9cdcfe";
constexpr auto number = "#b5cea8";
constexpr auto string = "#ce9178";
constexpr auto comment = "#6a9955";
constexpr auto preprocessor = "#c586c0";
constexpr auto plain = "#d4d4d4";

constexpr auto diagnosticError = "#f14c4c";
constexpr auto diagnosticWarning = "#cca700";
constexpr auto diagnosticInfo = "#3794ff";

} // namespace SyntaxColors
