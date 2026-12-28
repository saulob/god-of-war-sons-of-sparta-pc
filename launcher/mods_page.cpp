#include "mods_page.h"

#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <system_error>

#include <imgui.h>

#include "localization/ui_text.h"
#include "trg/platform.h"
#include "utf8.h"

namespace sos {
namespace {

constexpr double kLookEverySeconds = 2.0;
constexpr int kMostButtons = 4;

} // namespace

ModsPage::ModsPage(const std::filesystem::path& user_dir) : directory_(ModsDirectory()), settings_(user_dir) {}

void ModsPage::Save(trg::Ui& ui) {
    if (!settings_.Save()) ui.SetStatus(Tr("The mod settings could not be saved."));
}

void ModsPage::Draw(trg::Ui& ui, const std::string& build) {
#ifndef _WIN32
    (void)build;
    ui.Help("Mods are available on Windows only.");
    ui.EndRows();
#else
    if (ImGui::GetTime() >= next_look_) {
        next_look_ = ImGui::GetTime() + kLookEverySeconds;
        mods_ = FindMods(directory_);
    }
    ui.Help("Mods are made by other people and run their own code on this PC. Only turn on mods you trust.");
    ui.Help("Any number of mods can be on together. While one that changes how the game plays is on, Online Play is off and your "
            "progress counts as played with cheats.");
    ui.Help("Mods that keep their own saves and trophies do not touch your normal ones. Each combination of such mods has its own.");
    if (ui.ButtonRow("Mods folder", "Put the folder of each mod in here.", "Open folder")) {
        std::error_code ignored;
        std::filesystem::create_directories(directory_, ignored);
        trg::OpenInFileManager(Utf8(directory_));
    }
    ui.EndRows();
    if (mods_.empty()) ui.Help("No mods are installed.");
    for (const Mod& mod : mods_) {
        ImGui::PushID(mod.id.c_str());
        DrawMod(ui, mod, build);
        ImGui::PopID();
    }
#endif
}

void ModsPage::DrawMod(trg::Ui& ui, const Mod& mod, const std::string& build) {
    ui.Heading(mod.name.c_str());
    std::string about = mod.version;
    if (!mod.author.empty()) about += (about.empty() ? "" : " \xC2\xB7 ") + mod.author;
    if (!about.empty()) ui.Help(about.c_str());
    if (!mod.description.empty()) ui.Help(mod.description.c_str());
    const char* problem = !mod.problem.empty() ? mod.problem.c_str()
                          : !build.empty() && !mod.Supports(build) ? "It does not support this game version." : nullptr;
    const bool on = settings_.IsOn(mod.id);
    ui.Row("Use this mod", mod.gameplay ? (mod.own_saves ? "Changes how the game plays. Keeps its own saves." : "Changes how the game plays. Uses your normal saves.")
                                        : (mod.own_saves ? "Keeps its own saves." : "Uses your normal saves."));
    ImGui::BeginDisabled(problem && !on);
    if (const int picked = ui.Segmented("on", {"Off", "On"}, on ? 1 : 0); picked >= 0 && (picked == 1) != on) {
        settings_.SetOn(mod, picked == 1);
        Save(ui);
    }
    ImGui::EndDisabled();
    if (problem) {
        ui.EndRows();
        ui.Help(problem);
        return;
    }
    if (settings_.IsOn(mod.id)) {
        for (const ModOption& option : mod.options) DrawOption(ui, mod, option);
    }
    ui.EndRows();
}

void ModsPage::DrawOption(trg::Ui& ui, const Mod& mod, const ModOption& option) {
    const std::string value = settings_.Get(mod, option);
    std::string chosen = value;
    ui.Row(option.label.c_str(), option.help.empty() ? nullptr : option.help.c_str());
    ImGui::PushID(option.key.c_str());
    switch (option.type) {
    case ModOption::Type::kToggle:
        if (const int picked = ui.Segmented("toggle", {"Off", "On"}, value == "1" ? 1 : 0); picked >= 0) chosen = picked ? "1" : "0";
        break;
    case ModOption::Type::kNumber: {
        int number = std::atoi(value.c_str());
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::SliderInt("##number", &number, option.min, option.max, "%d", ImGuiSliderFlags_AlwaysClamp);
        chosen = std::to_string(number);
        break;
    }
    case ModOption::Type::kChoice: {
        int selected = 0;
        std::vector<std::string> labels;
        for (size_t i = 0; i < option.choices.size(); ++i) {
            labels.push_back(option.choices[i].label);
            if (option.choices[i].value == value) selected = int(i);
        }
        int picked = -1;
        if (labels.size() <= size_t(kMostButtons)) {
            picked = ui.Segmented("choice", labels, selected);
        } else {
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo("##choice", labels[size_t(selected)].c_str())) {
                for (int i = 0; i < int(labels.size()); ++i) {
                    ImGui::PushID(i);
                    if (ImGui::Selectable(labels[size_t(i)].c_str(), i == selected)) picked = i;
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
        }
        if (picked >= 0) chosen = option.choices[size_t(picked)].value;
        break;
    }
    case ModOption::Type::kText:
    case ModOption::Type::kPassword: {
        char text[1025];
        std::snprintf(text, sizeof(text), "%s", value.c_str());
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("##text", text, sizeof(text),
                         option.type == ModOption::Type::kPassword ? ImGuiInputTextFlags_Password : ImGuiInputTextFlags_None);
        chosen = text;
        break;
    }
    }
    ImGui::PopID();
    if (chosen != value) {
        settings_.Set(mod, option, chosen);
        Save(ui);
    }
}

} // namespace sos
