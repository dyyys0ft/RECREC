#include "app/Localization.h"

namespace recrec
{
    namespace
    {
        Language g_language = Language::English;
    }

    void SetLanguage(std::wstring_view code)
    {
        g_language = (code == L"es" || code == L"es-ES" || code == L"spanish")
            ? Language::Spanish
            : Language::English;
    }

    Language CurrentLanguage()
    {
        return g_language;
    }

    std::wstring Tr(std::wstring_view english, std::wstring_view spanish)
    {
        return std::wstring(g_language == Language::Spanish ? spanish : english);
    }
}
