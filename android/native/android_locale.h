// SPDX-License-Identifier: GPL-2.0-or-later
// The system language, which the desktop reads through SDL_GetPreferredLocales.
#pragma once

#include <cstdlib>
#include <string>
#include <string_view>

#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

// "pt-BR", "pt_BR" or "sr-Latn-RS": the language and the second subtag.
inline void SosSplitLocale(std::string_view tag, std::string& language, std::string& country) {
    const size_t dash = tag.find_first_of("-_");
    language = tag.substr(0, dash);
    std::string_view rest = dash == std::string_view::npos ? std::string_view() : tag.substr(dash + 1);
    country = rest.substr(0, rest.find_first_of("-_"));
}

#ifdef __ANDROID__
// SOS_SYSTEM_LOCALE is the Java side's Locale.getDefault() (NativeBridge), which honours the per-app language the
// system properties do not know: native text and Java screens then resolve "system" alike.
inline void SosSystemLocale(std::string& language, std::string& country) {
    if (const char* java = std::getenv("SOS_SYSTEM_LOCALE"); java && *java) {
        SosSplitLocale(java, language, country);
        return;
    }
    char locale[PROP_VALUE_MAX] = "";
    if (__system_property_get("persist.sys.locale", locale) <= 0) __system_property_get("ro.product.locale", locale);
    SosSplitLocale(locale, language, country);
}
#endif
