// What the headless graphics probe process hands back to the launcher.
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace sos::gpu_probe {

struct Answer {
    bool usable = false;
    std::vector<std::string> names;  // usable cards
    std::string cause, advice;       // why the game cannot run; empty when it can
    int loader_ms = 0, instance_ms = 0, devices_ms = 0;
};

inline constexpr char kAnswerHeader[] = "sos-gpu-probe 1";
inline constexpr size_t kAnswerNames = 16;

// Both processes build the path from the token, so no path crosses the command line and the child writes nowhere else.
inline std::filesystem::path ResultFile(std::string_view token) {
    if (token.empty() || token.size() > 40 || token.find_first_not_of("0123456789-") != std::string_view::npos) return {};
    std::error_code ec;
    const std::filesystem::path temp = std::filesystem::temp_directory_path(ec);
    if (ec || temp.empty()) return {};
    return temp / ("sos-gpu-probe-" + std::string(token) + ".txt");
}

inline std::string AnswerValue(std::string_view text) {
    std::string value(text.substr(0, 512));
    for (char& c : value) {
        if (c == '\n' || c == '\r') c = ' ';
    }
    return value;
}

// One value per line, ended by "end" so a cut file is never read as an answer.
inline std::string FormatAnswer(const Answer& answer) {
    std::string text = std::string(kAnswerHeader) + "\nusable=" + (answer.usable ? "1" : "0") + "\n";
    for (size_t i = 0; i < answer.names.size() && i < kAnswerNames; ++i) text += "name=" + AnswerValue(answer.names[i]) + "\n";
    text += "cause=" + AnswerValue(answer.cause) + "\nadvice=" + AnswerValue(answer.advice) + "\n";
    text += "loader_ms=" + std::to_string(answer.loader_ms) + "\ninstance_ms=" + std::to_string(answer.instance_ms) +
            "\ndevices_ms=" + std::to_string(answer.devices_ms) + "\n";
    return text + "end\n";
}

inline std::optional<int> AnswerNumber(std::string_view text) {
    if (text.empty() || text.size() > 9) return std::nullopt;
    int value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return std::nullopt;
        value = value * 10 + (c - '0');
    }
    return value;
}

inline std::optional<Answer> ParseAnswer(std::string_view text) {
    Answer answer;
    bool header = false, usable = false, ended = false;
    while (!text.empty() && !ended) {
        const size_t eol = text.find('\n');
        if (eol == std::string_view::npos) return std::nullopt;
        std::string_view line = text.substr(0, eol);
        text.remove_prefix(eol + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (!header) {
            if (line != kAnswerHeader) return std::nullopt;
            header = true;
            continue;
        }
        if (line == "end") {
            ended = true;
            continue;
        }
        const size_t equals = line.find('=');
        if (equals == std::string_view::npos) return std::nullopt;
        const std::string_view key = line.substr(0, equals), value = line.substr(equals + 1);
        if (key == "name") {
            if (answer.names.size() < kAnswerNames && !value.empty()) answer.names.emplace_back(value);
        } else if (key == "cause") {
            answer.cause = value;
        } else if (key == "advice") {
            answer.advice = value;
        } else {
            const std::optional<int> number = AnswerNumber(value);
            if (!number) return std::nullopt;
            if (key == "usable") {
                answer.usable = *number == 1;
                usable = true;
            } else if (key == "loader_ms") {
                answer.loader_ms = *number;
            } else if (key == "instance_ms") {
                answer.instance_ms = *number;
            } else if (key == "devices_ms") {
                answer.devices_ms = *number;
            }
        }
    }
    // A usable system lists at least one card; anything else carries its reason.
    if (!ended || !usable || answer.usable == answer.names.empty() || (!answer.usable && answer.cause.empty())) {
        return std::nullopt;
    }
    return answer;
}

} // namespace sos::gpu_probe
