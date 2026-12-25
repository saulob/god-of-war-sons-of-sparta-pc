// Reads tests/fixtures/session_outcome_cases.txt, the session outcome cases the launcher and the Worker share.
#pragma once

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

struct SessionOutcomeCase {
    std::string name, expect, detail;
    std::string log;
};

inline std::vector<SessionOutcomeCase> ReadSessionOutcomeCases(const std::filesystem::path& file) {
    std::vector<SessionOutcomeCase> cases;
    std::ifstream in(file, std::ios::binary);
    std::string line;
    bool any_log = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.starts_with("=== ")) {
            cases.push_back({line.substr(4), "", "", ""});
            any_log = false;
        } else if (cases.empty()) {
            continue;
        } else if (line.starts_with("expect: ") && cases.back().expect.empty()) {
            cases.back().expect = line.substr(8);
        } else if (line.starts_with("detail: ") && cases.back().detail.empty() && !any_log) {
            cases.back().detail = line.substr(8);
        } else {
            cases.back().log += line + "\n";
            any_log = true;
        }
    }
    return cases;
}
