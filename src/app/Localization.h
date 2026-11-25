#pragma once

#include <string>
#include <string_view>

namespace recrec
{
    enum class Language
    {
        English,
        Spanish
    };

    void SetLanguage(std::wstring_view code);
    Language CurrentLanguage();
    std::wstring Tr(std::wstring_view english, std::wstring_view spanish);
}
