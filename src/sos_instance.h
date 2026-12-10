// The label an online test instance adds to its windows. Normal launches have no SOS_INSTANCE and keep their titles.
#pragma once

#include <cstdlib>
#include <string>

namespace sos {

inline std::string InstanceSuffix() {
    const char* raw = std::getenv("SOS_INSTANCE");
    if (!raw) return {};
    std::string label;
    for (const char* at = raw; *at && label.size() < 24; ++at) {
        const char c = *at;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
            label += c;
        }
    }
    return label.empty() ? std::string() : " [" + label + "]";
}

} // namespace sos