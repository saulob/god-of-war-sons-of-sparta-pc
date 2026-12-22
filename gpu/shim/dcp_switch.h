// SPDX-License-Identifier: GPL-2.0-or-later
// dcp: an on/off choice of the platform that a desktop environment variable or an Android system property
// ("0" or "1") overrides for a comparison.
#pragma once

#include <cstdlib>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

namespace DcpSwitch {

constexpr bool Choose(bool platform_default, const char* override_value) {
    if (override_value && (override_value[0] == '0' || override_value[0] == '1') &&
        override_value[1] == '\0') {
        return override_value[0] == '1';
    }
    return platform_default;
}

/// On by default only on Android, whose GPUs render in tiles and whose threads share a small power budget.
inline bool OnAndroid(const char* environment, [[maybe_unused]] const char* property) {
    const char* override_value = std::getenv(environment);
#ifdef __ANDROID__
    char value[PROP_VALUE_MAX] = "";
    if (!override_value && __system_property_get(property, value) > 0) {
        override_value = value;
    }
    return Choose(true, override_value);
#else
    return Choose(false, override_value);
#endif
}

} // namespace DcpSwitch
