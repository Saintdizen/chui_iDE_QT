#include "ast/TsLanguages.h"

namespace TsLanguages {

Lang langForExt(const QString &ext)
{
    if (ext == QLatin1String("cpp") || ext == QLatin1String("cc")
        || ext == QLatin1String("cxx") || ext == QLatin1String("h")
        || ext == QLatin1String("hpp") || ext == QLatin1String("hxx")
        || ext == QLatin1String("hh") || ext == QLatin1String("mm"))
        return Lang::Cpp;
    if (ext == QLatin1String("c"))
        return Lang::C;
    if (ext == QLatin1String("qml"))
        return Lang::Qml;
    if (ext == QLatin1String("js") || ext == QLatin1String("mjs")
        || ext == QLatin1String("cjs") || ext == QLatin1String("jsx"))
        return Lang::Js;
    if (ext == QLatin1String("ts") || ext == QLatin1String("mts")
        || ext == QLatin1String("cts"))
        return Lang::Ts;
    if (ext == QLatin1String("tsx"))
        return Lang::Tsx;
    if (ext == QLatin1String("py"))
        return Lang::Py;
    return Lang::None;
}

bool compiledIn()
{
#if defined(CHUI_HAVE_TREE_SITTER)
    return true;
#else
    return false;
#endif
}

bool supports(const QString &ext)
{
    return langForExt(ext) != Lang::None && compiledIn();
}

#if defined(CHUI_HAVE_TREE_SITTER)

const TSLanguage *languageFor(Lang lang)
{
    switch (lang) {
    case Lang::Cpp:
        return tree_sitter_cpp();
    case Lang::C:
        return tree_sitter_c();
    case Lang::Qml:
        return tree_sitter_qmljs();
    case Lang::Js:
        return tree_sitter_javascript();
    case Lang::Ts:
        return tree_sitter_typescript();
    case Lang::Tsx:
        return tree_sitter_tsx();
    case Lang::Py:
        return tree_sitter_python();
    case Lang::None:
        break;
    }
    return nullptr;
}

#endif // CHUI_HAVE_TREE_SITTER

} // namespace TsLanguages
