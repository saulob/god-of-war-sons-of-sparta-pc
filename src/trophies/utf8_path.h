#pragma once

#include <filesystem>
#include <string>

namespace sos::trophies::notice {

inline std::filesystem::path PathOfUtf8(const std::string& utf8) {
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

} // namespace sos::trophies::notice
