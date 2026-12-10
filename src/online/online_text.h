#pragma once

#include <string>
#include <string_view>

namespace sos::online {

inline std::string Tr(std::string_view text) { return std::string(text); }
inline std::string Tr(const char* text) { return text ? std::string(text) : std::string(); }

}  // namespace sos::online