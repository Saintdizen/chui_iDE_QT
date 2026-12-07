// Грамматики tree-sitter, слинкованные с проектом (CMakeLists.txt).
//
// Объявления одни на всех, кто пользуется движком: скелет файла
// (src/ai/Skeleton.cpp) и подсветка по AST (src/ast/AstTokens.cpp). Список
// языков заводится здесь один раз, чтобы «грамматика есть» в одном месте не
// расходилось с другим.
#pragma once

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
