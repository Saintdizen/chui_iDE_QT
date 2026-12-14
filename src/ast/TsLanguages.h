// Грамматики tree-sitter, слинкованные с проектом (CMakeLists.txt), и таблица
// языков к ним.
//
// Объявления и таблица одни на всех, кто пользуется движком: скелет файла
// (src/ai/Skeleton.cpp) и подсветка по AST (src/ast/AstTokens.cpp). Раньше
// список расширений, enum Lang и languageFor() были переписаны в обоих файлах,
// и новый язык приходилось заводить дважды — с риском забыть второе место, где
// тогда «грамматика есть» расходилось с «язык поддержан».
#pragma once

#include <QString>

#if defined(CHUI_HAVE_TREE_SITTER)
#include <tree_sitter/api.h>

extern "C" {
const TSLanguage *tree_sitter_c(void);
const TSLanguage *tree_sitter_cpp(void);
const TSLanguage *tree_sitter_javascript(void);
const TSLanguage *tree_sitter_python(void);
const TSLanguage *tree_sitter_qmljs(void);
// TypeScript и TSX — два парсера одного репозитория: TSX понимает JSX,
// TypeScript-парсер на JSX-узлах выдаёт ошибки.
const TSLanguage *tree_sitter_typescript(void);
const TSLanguage *tree_sitter_tsx(void);
}
#endif

namespace TsLanguages {

// Язык с грамматикой в проекте. None — грамматики нет (Markdown, «Безымянный»).
enum class Lang { None, Cpp, C, Qml, Js, Ts, Tsx, Py };

// Язык по расширению без точки. .h в проекте на C++ (Qt/QML) — разбираем
// грамматикой C++: она понимает и заголовки, и объявления C. TypeScript и TSX
// — разные грамматики (TSX понимает JSX-разметку), поэтому .tsx отдельной
// веткой.
Lang langForExt(const QString &ext);

// Собрана ли сборка с tree-sitter (CHUI_WITH_TREE_SITTER=OFF — нет).
bool compiledIn();

// Есть ли для расширения грамматика в этой сборке: и язык известен, и движок
// собран. Один ответ на вопрос «разбирать ли этот файл деревом», а не два
// одинаковых условия в каждом потребителе.
bool supports(const QString &ext);

#if defined(CHUI_HAVE_TREE_SITTER)
// Грамматика языка; nullptr у Lang::None.
const TSLanguage *languageFor(Lang lang);
#endif

} // namespace TsLanguages
