#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "mods.h"
#include "trg/launcher.h"

namespace sos {

// The launcher's Mods page: what is in the mods folder, a switch for each mod and the options of the ones that are on.
class ModsPage {
public:
    explicit ModsPage(const std::filesystem::path& user_dir);

    // `build` is the installed game build ("CUSA57767-1.01"), empty when none is.
    void Draw(trg::Ui& ui, const std::string& build);

private:
    void DrawMod(trg::Ui& ui, const Mod& mod, const std::string& build);
    void DrawOption(trg::Ui& ui, const Mod& mod, const ModOption& option);
    void Save(trg::Ui& ui);

    std::filesystem::path directory_;
    ModSettings settings_;
    std::vector<Mod> mods_;
    double next_look_ = 0.0;  // the folder is read again now and then while the page is open
};

} // namespace sos
