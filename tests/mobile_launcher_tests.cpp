// The Android launcher's touch layout, drawn headless: the bottom bar and its sheets, rotation, font size, the GPU Driver
// section, the header sponsor button, the On-screen Controller switch and controller navigation. No window, renderer or
// device is used; trg::Launcher::Frame() runs on a bare Dear ImGui context.
#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>
#include <trg/launcher.h>
#include <trg/layout.h>
#include <trg/settings.h>

#include "android_driver_page.h"
#include "android_storage_page.h"
#include "game_profile.h"
#include "localization/ui_text.h"
#include "mobile_nav.h"
#include "on_screen_controller.h"
#include "options.h"
#include "utf8.h"

namespace fs = std::filesystem;
using namespace sos;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                                                \
    do {                                                                                                                \
        ++g_checks;                                                                                                     \
        if (!(condition)) {                                                                                             \
            ++g_failures;                                                                                               \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                            \
        }                                                                                                               \
    } while (0)

std::string ReadAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

void WriteAll(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

// Only a folder this run made directly under the system temporary folder is ever removed.
void RemoveScratch(const fs::path& path) {
    const fs::path temp = fs::weakly_canonical(fs::temp_directory_path());
    const fs::path target = fs::weakly_canonical(path);
    if (path.empty() || target.parent_path() != temp || target.filename().string().rfind("sos_on_screen_controller_", 0) != 0) {
        std::printf("refusing to remove %s\n", target.string().c_str());
        std::abort();
    }
    fs::remove_all(target);
}

std::string Between(const std::string& text, const std::string& from, const std::string& to) {
    const size_t start = text.find(from);
    if (start == std::string::npos) return {};
    const size_t end = text.find(to, start + from.size());
    return text.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

struct LogicalWindow {
    float width;
    float height;
};

constexpr LogicalWindow kPhonePortrait{411, 914};
constexpr LogicalWindow kPhoneLandscape{914, 411};
constexpr float kDisplayScales[] = {1.0f, 1.5f, 2.25f};

class MemorySettings final : public trg::SettingsStore {
public:
    std::string Get(std::string_view key, std::string_view def) const override {
        const auto found = values_.find(std::string(key));
        return found == values_.end() || found->second.empty() ? std::string(def) : found->second;
    }
    void Set(std::string_view key, std::string value) override { values_[std::string(key)] = std::move(value); }
    bool Save() override { return true; }

private:
    std::map<std::string, std::string> values_;
};

// Launcher::Frame() with every page of the launcher, no window and no renderer. Positions are physical pixels.
class HeadlessLauncher {
public:
    HeadlessLauncher(const LogicalWindow& window, float scale, int start_page = 0,
                     const std::function<void(trg::LauncherConfig&)>& configure = {})
        : scale_(scale) {
        context_ = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.Fonts->AddFontDefault();
        ImGui::GetStyle().FontScaleDpi = scale;
        Resize(window);

        trg::LauncherConfig config;
        config.settings = &settings_;
        config.start_page = start_page;
        config.fonts.size = trg::layout::kTextBody;
        for (size_t i = 0; i < std::size(kPageOrder); ++i) {
            trg::Page page;
            page.name = "Page " + std::to_string(i);
            page.draw = [](trg::Ui&) {
                for (int line = 0; line < 120; ++line) ImGui::TextUnformatted("A page taller than the window");
            };
            config.pages.push_back(std::move(page));
        }
        if (configure) configure(config);
        launcher_ = std::make_unique<trg::Launcher>(std::move(config));
    }
    ~HeadlessLauncher() {
        launcher_.reset();
        ImGui::DestroyContext(context_);
    }
    HeadlessLauncher(const HeadlessLauncher&) = delete;
    HeadlessLauncher& operator=(const HeadlessLauncher&) = delete;

    void Resize(const LogicalWindow& window) { ImGui::GetIO().DisplaySize = ImVec2(window.width * scale_, window.height * scale_); }

    void Frames(int count = 1) {
        for (int i = 0; i < count; ++i) {
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            quit_asked_ |= launcher_->Frame() == trg::Result::kQuit;
            ImGui::Render();
        }
    }

    bool QuitAsked() const { return quit_asked_; }

    void Key(ImGuiKey key, int times = 1) {
        for (int i = 0; i < times; ++i) {
            ImGui::GetIO().AddKeyEvent(key, true);
            Frames();
            ImGui::GetIO().AddKeyEvent(key, false);
            Frames(2);
        }
    }

    void MoveMouse(ImVec2 at) {
        ImGui::GetIO().AddMousePosEvent(at.x, at.y);
        Frames(2);
    }

    void Click(ImVec2 at) {
        MoveMouse(at);
        ImGui::GetIO().AddMouseButtonEvent(0, true);
        Frames();
        ImGui::GetIO().AddMouseButtonEvent(0, false);
        Frames(2);
    }

    void Wheel(ImVec2 at, float steps) {
        MoveMouse(at);
        ImGui::GetIO().AddMouseWheelEvent(0.0f, steps);
        Frames(2);
    }

    ImGuiWindow* Window(std::string_view name) const {
        for (ImGuiWindow* window : GImGui->Windows) {
            if (window->Active && std::string_view(window->Name).find(name) != std::string_view::npos) return window;
        }
        return nullptr;
    }
    ImGuiWindow* Sidebar() const { return Window("/##sidebar_"); }
    ImGuiWindow* PageBody() const { return Window("/##page_body_"); }

    int page() const { return launcher_->page(); }
    void GoToPage(int index) { launcher_->GoToPage(index); }
    bool SidebarBoxFocused() const { return GImGui->NavId == Sidebar()->ChildId && GImGui->NavCursorVisible; }

private:
    float scale_;
    ImGuiContext* context_ = nullptr;
    MemorySettings settings_;
    std::unique_ptr<trg::Launcher> launcher_;
    bool quit_asked_ = false;
};

int g_imgui_errors = 0;
void CountImGuiError(ImGuiContext*, void*, const char* message) {
    ++g_imgui_errors;
    std::printf("Dear ImGui: %s\n", message);
}

// Scope errors are counted instead of asserting, so a broken page fails its checks and the run goes on.
void WatchImGuiErrors() {
    g_imgui_errors = 0;
    ImGui::GetIO().ConfigErrorRecoveryEnableAssert = false;
    ImGui::GetIO().ConfigErrorRecoveryEnableTooltip = false;
    GImGui->ErrorCallback = CountImGuiError;
}

int PageIndex(PageId id) {
    return static_cast<int>(std::find(std::begin(kPageOrder), std::end(kPageOrder), id) - std::begin(kPageOrder));
}

ImGuiWindow* ExactWindow(std::string_view name) {
    for (ImGuiWindow* window : GImGui->Windows) {
        if (window->Active && name == window->Name) return window;
    }
    return nullptr;
}

// The window's last frame has a vertex of exactly this colour.
bool Draws(const ImGuiWindow* window, const ImVec4& color) {
    const ImU32 packed = trg::Col(color);
    return std::any_of(window->DrawList->VtxBuffer.begin(), window->DrawList->VtxBuffer.end(),
                       [packed](const ImDrawVert& vertex) { return vertex.col == packed; });
}

ImVec2 Center(const ImGuiWindow* window, float x, float y) {
    return ImVec2(window->Pos.x + window->Size.x * x, window->Pos.y + window->Size.y * y);
}

std::unique_ptr<HeadlessLauncher> PageLauncher(const LogicalWindow& window, bool mobile,
                                               const std::function<void(trg::Ui&)>& draw) {
    return std::make_unique<HeadlessLauncher>(window, 1.0f, 0, [&](trg::LauncherConfig& config) {
        if (mobile) config.mobile = MobileNavigation();
        config.pages.front().draw = draw;
    });
}

struct HoverSpan {
    ImGuiID id;
    ImRect rect;
};

// The items that answer the pointer down the column at `x`, each with its own width and height. Nothing is pressed.
std::vector<HoverSpan> ItemsDown(HeadlessLauncher& ui, float x, float top, float bottom) {
    const auto hovered = [&ui](float at_x, float at_y) {
        ImGui::GetIO().AddMousePosEvent(at_x, at_y);
        ui.Frames();
        return GImGui->HoveredId;
    };
    std::vector<HoverSpan> spans;
    for (float y = top; y < bottom; y += 4.0f) {
        const ImGuiID id = hovered(x, y);
        if (id == 0) continue;
        if (!spans.empty() && spans.back().id == id) spans.back().rect.Max.y = y;
        else spans.push_back({id, ImRect(x, y, x, y)});
    }
    for (HoverSpan& span : spans) {
        const float y = (span.rect.Min.y + span.rect.Max.y) * 0.5f;
        while (span.rect.Min.x > 2.0f && hovered(span.rect.Min.x - 2.0f, y) == span.id) span.rect.Min.x -= 2.0f;
        while (span.rect.Max.x < ImGui::GetIO().DisplaySize.x - 2.0f && hovered(span.rect.Max.x + 2.0f, y) == span.id)
            span.rect.Max.x += 2.0f;
    }
    ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    ui.Frames();
    return spans;
}

ImGuiID RowsTableId(const ImGuiWindow* body, int index) {
    char id[32];
    std::snprintf(id, sizeof id, "##rows%d", index);
    return ImHashStr(id, 0, body->ID);
}

// Every page is reachable from exactly one tab: Play alone, the others through their sheets.
void TestMobileNavigation() {
    const trg::MobileLayout layout = MobileNavigation();
    CHECK(layout.enabled && layout.tabs.size() == 4);
    std::multiset<int> listed;
    for (const trg::MobileTab& tab : layout.tabs) listed.insert(tab.pages.begin(), tab.pages.end());
    CHECK(listed.size() == std::size(kPageOrder));
    for (int i = 0; i < static_cast<int>(std::size(kPageOrder)); ++i) CHECK(listed.count(i) == 1);
    CHECK(layout.tabs[0].pages == std::vector<int>{PageIndex(PageId::kPlay)} && layout.tabs[3].quit);

    float frame = 0.0f, touch = 0.0f, font = 0.0f;
    HeadlessLauncher ui(kPhonePortrait, 1.0f, 0, [&](trg::LauncherConfig& config) {
        config.mobile = MobileNavigation();
        for (trg::Page& page : config.pages) {
            page.draw = [&](trg::Ui&) {
                frame = ImGui::GetFrameHeight();
                touch = trg::TouchHeight();
                font = ImGui::GetFontSize();
                ImGui::Button("Row");
            };
        }
    });
    WatchImGuiErrors();
    ui.Frames(3);
    ImGuiWindow* nav = ui.Window("/##nav_bar_");
    CHECK(nav && !ui.Sidebar() && ui.PageBody());
    if (!nav || !ui.PageBody()) return;
    CHECK(frame >= 48.0f - 0.5f && touch >= 48.0f - 0.5f && font >= 16.0f - 0.5f);
    CHECK(nav->Pos.x >= 0.0f && nav->Pos.x + nav->Size.x <= kPhonePortrait.width + 0.5f);
    CHECK(nav->Pos.y + nav->Size.y <= kPhonePortrait.height + 0.5f && nav->Size.y >= 48.0f);
    CHECK(ui.PageBody()->Pos.y + ui.PageBody()->Size.y <= nav->Pos.y - trg::layout::mobile::kActionHeight + 0.5f);
    CHECK(ui.PageBody()->ScrollMax.x == 0.0f);

    const auto tab = [&](int index) { ui.Click(Center(ui.Window("/##nav_bar_"), (index + 0.5f) / 4.0f, 0.5f)); };
    tab(0);
    CHECK(ui.page() == PageIndex(PageId::kPlay) && !ui.Window("##nav_sheet"));

    for (int group = 1; group < 4; ++group) {
        for (const int index : layout.tabs[size_t(group)].pages) {
            tab(group);
            ui.Frames(2);
            ImGuiWindow* sheet = ExactWindow("##nav_sheet");
            CHECK(sheet != nullptr);
            if (!sheet) return;
            CHECK(sheet->Pos.x >= 0.0f && sheet->Pos.x + sheet->Size.x <= kPhonePortrait.width + 0.5f);
            CHECK(sheet->ScrollMax.y == 0.0f);
            const int push = index;
            const ImGuiID row = ImHashStr("##item", 0, ImHashData(&push, sizeof(push), sheet->ID));
            ImGui::ActivateItemByID(row);
            ui.Frames(3);
            CHECK(ui.page() == index && !ExactWindow("##nav_sheet"));
        }
    }

    // A sheet closes on a tap outside, Escape or gamepad B, and never quits.
    ui.GoToPage(PageIndex(PageId::kDisplay));
    ui.Frames(2);
    tab(1);
    CHECK(ExactWindow("##nav_sheet") != nullptr);
    ui.Click(ImVec2(200.0f, 10.0f));
    CHECK(!ExactWindow("##nav_sheet") && ui.page() == PageIndex(PageId::kDisplay));
    tab(3);
    ui.Key(ImGuiKey_Escape);
    CHECK(!ExactWindow("##nav_sheet") && ui.page() == PageIndex(PageId::kDisplay));
    tab(3);
    ui.Key(ImGuiKey_GamepadFaceRight);
    CHECK(!ExactWindow("##nav_sheet") && !ui.QuitAsked());

    // Rotation keeps the page; landscape has the sidebar.
    ui.Resize(kPhoneLandscape);
    ui.Frames(3);
    CHECK(ui.Sidebar() && !ui.Window("/##nav_bar_") && ui.page() == PageIndex(PageId::kDisplay));
    CHECK(frame >= 48.0f - 0.5f && ui.PageBody()->ScrollMax.x == 0.0f);
    ui.Resize(kPhonePortrait);
    ui.Frames(3);
    CHECK(!ui.Sidebar() && ui.Window("/##nav_bar_") && ui.page() == PageIndex(PageId::kDisplay));

    // The system font size grows the text and the touch targets with it, still without sideways scrolling.
    ImGui::GetStyle().FontScaleMain = 1.3f;
    ui.Frames(3);
    CHECK(font >= 16.0f * 1.3f - 0.5f && frame >= 48.0f * 1.3f - 0.5f);
    CHECK(ui.PageBody()->ScrollMax.x == 0.0f);
    CHECK(g_imgui_errors == 0);
}

// The counter does see a scope left open, so a count of zero means something.
void TestImGuiErrorCounter() {
    HeadlessLauncher broken(kPhonePortrait, 1.0f, 0, [](trg::LauncherConfig& config) {
        config.pages.front().draw = [](trg::Ui&) { ImGui::PushID("left open"); };
    });
    WatchImGuiErrors();
    broken.Frames(2);
    CHECK(g_imgui_errors > 0);
}

// The sample an Android phone with a Mali GPU would report: a bundled PanVK, three imports and one failure.
constexpr char kSampleCatalog[] =
    "selected\tauto\t\n"
    "gpu\t0x13b5\t0x00009093\tMali-G57 MC2\n"
    "extra\t1\tfaux\tPanVK Faux123 2.0.0\t2.0.0\t29\t\taaaa1111\t\tpanvk-faux123\tpanvk\t1\tMali-G57\tG57\t4096\n"
    "package\tjim\tPanVK JimVulkan r9 - Mesa main (git-abc1234) Vulkan 1.4.0\tVulkan 1.4.0\tMesa\tpanvk\t29\tbbbb2222"
    "\tlib.so\tBuilt from a branch\t\tJimVulkan\n"
    "package\told\tPanVK Faux123 1.1.9\t1.1.9\tMesa\tpanvk\t29\tcccc3333\tlib.so\t\t\tFaux123\n"
    "package\tnew\tPanVK Faux123 1.1.9\t1.1.9\tMesa\tpanvk\t29\tdddd4444\tlib.so\t\t\tFaux123\n"
    "failed\textra:faux\tPanVK stopped the process\n";

void TestDriverNames() {
    const android_driver::Catalog catalog = android_driver::Parse(kSampleCatalog);
    CHECK(catalog.drivers.size() == 4);
    if (catalog.drivers.size() != 4) return;
    CHECK(DriverChoiceLabel(catalog, catalog.drivers[0]) == catalog.drivers[0].Label());
    CHECK(DriverChoiceLabel(catalog, catalog.drivers[1]) == "PanVK JimVulkan r9 (Imported)");
    CHECK(DriverChoiceLabel(catalog, catalog.drivers[2]) == "PanVK Faux123 1.1.9 (Imported) \xC2\xB7 cccc");
    CHECK(DriverChoiceLabel(catalog, catalog.drivers[3]) == "PanVK Faux123 1.1.9 (Imported) \xC2\xB7 dddd");

    android_driver::Entry entry;
    entry.kind = "package";
    entry.name = "Turnip 1a2b3c4d";
    entry.version = "unknown";
    CHECK(ShortDriverName(entry) == "Turnip");
    entry.name = "panvk";
    entry.author = "Someone";
    CHECK(ShortDriverName(entry) == "panvk Someone");
    entry.name = "Mali driver";
    entry.author.clear();
    entry.version = "26.1";
    CHECK(ShortDriverName(entry) == "Mali driver 26.1");
    entry.name = std::string(80, 'x');
    CHECK(ShortDriverName(entry).size() <= 32 + 3);
}

// The GPU Driver section on a phone: every command it sends, its dialogs and their ways out, rotation, Play's shortcut.
void TestAndroidDriverPage() {
    std::vector<std::string> sent;
    AndroidDriverPage driver([&sent](const std::string& command) { sent.push_back(command); });
    driver.catalog = android_driver::Parse(kSampleCatalog);
    driver.device.api_level = 34;
    driver.device.mali = true;
    driver.device.page_size = 4096;
    driver.device.gpu = driver.catalog.gpu;
    driver.next = android_driver::ParseNext("driver_name=PanVK Faux123 2.0.0\ndriver_family=panvk\n");
    driver.record = android_gpu::Parse(
        "device=Mali-G57 MC2\napi=1.3.255\ndriver_key=extra:faux\ndriver_family=panvk\ndriver_name=PanVK Faux123 2.0.0\n");
    driver.gl_renderer = "Mali-G57 MC2";
    driver.android_release = "14";

    const int display = PageIndex(PageId::kDisplay), play = PageIndex(PageId::kPlay);
    HeadlessLauncher* host = nullptr;
    HeadlessLauncher ui(kPhonePortrait, 1.0f, display, [&](trg::LauncherConfig& config) {
        config.mobile = MobileNavigation();
        config.pages[size_t(display)].draw = [&driver](trg::Ui& page) { driver.Rows(page); };
        config.pages[size_t(play)].draw = [&driver, &host, display](trg::Ui& page) {
            driver.Shortcut(page, [&] {
                driver.FocusSelector();
                host->GoToPage(display);
            });
        };
    });
    host = &ui;
    WatchImGuiErrors();
    ui.Frames(3);
    CHECK(ui.PageBody() && ui.PageBody()->ScrollMax.x == 0.0f);

    const auto topics = [] { return ExactWindow("##gpu_driver_topics"); };
    const auto open_details = [&] {
        driver.OpenDetails();
        ui.Frames(3);
    };
    const auto press = [&](ImGuiID id) {
        ImGui::ActivateItemByID(id);
        ui.Frames(3);
        driver.busy = false;
    };
    const auto last = [&sent] { return sent.empty() ? std::string() : sent.back(); };

    open_details();
    ImGuiWindow* popup = topics();
    ImGuiWindow* body = ui.Window("##gpu_driver_topics/##body_");
    CHECK(popup && body);
    if (!popup || !body) return;
    CHECK(popup->Pos.x >= 0.0f && popup->Pos.x + popup->Size.x <= kPhonePortrait.width + 0.5f);
    for (const char* topic : {"Drivers", "Failure recovery", "Last game start"}) {
        body->StateStorage.SetInt(body->GetID(topic), 1);
    }
    const auto seed = [&body](int topic) { return ImHashData(&topic, sizeof(topic), body->ID); };
    const auto driver_node = [&](const char* key) { return ImHashStr("##driver", 0, ImHashStr(key, 0, seed(0))); };
    body->StateStorage.SetInt(driver_node("custom:old"), 1);
    ui.Frames(3);
    CHECK(body->ScrollMax.y > 0.0f && body->ScrollMax.x == 0.0f);

    press(ImHashStr("Retry", 0, ImHashStr("extra:faux", 0, seed(1))));
    CHECK(last() == "retry extra:faux");
    press(ImHashStr("Restore Automatic", 0, seed(1)));
    CHECK(last() == "select auto");
    press(ImHashStr("Restore System Driver", 0, seed(1)));
    CHECK(last() == "select system");
    press(ImHashStr("Correct", 0, seed(2)));
    CHECK(last() == "rate extra:faux good");
    press(ImHashStr("Problem", 0, seed(2)));
    CHECK(last() == "rate extra:faux bad");
    press(ImHashStr("Capture next start", 0, seed(2)));
    CHECK(last() == "diagnose");
    const size_t before_removal = sent.size();
    press(ImHashStr("Remove", 0, driver_node("custom:old")));
    CHECK(sent.size() == before_removal);
    press(ImHashStr("Confirm removal", 0, driver_node("custom:old")));
    CHECK(last() == "remove old");

    // The close button stays in the corner while the content scrolls.
    const auto close_point = [&popup] {
        return ImVec2(popup->Pos.x + popup->Size.x - 3.0f - 24.0f, popup->Pos.y + 3.0f + 24.0f);
    };
    ui.Wheel(Center(body, 0.5f, 0.5f), -10.0f);
    CHECK(body->Scroll.y > 0.0f && topics() != nullptr);
    ui.Click(close_point());
    CHECK(!topics());

    open_details();
    ui.Key(ImGuiKey_Escape);
    CHECK(!topics());
    open_details();
    ui.Key(ImGuiKey_GamepadFaceRight);
    CHECK(!topics());
    open_details();
    ui.Click(ImVec2(kPhonePortrait.width * 0.125f, kPhonePortrait.height - 4.0f));
    CHECK(!topics() && ui.page() == display);

    open_details();
    ui.Resize(kPhoneLandscape);
    ui.Frames(3);
    popup = topics();
    CHECK(popup && popup->Pos.y >= 0.0f && popup->Pos.y + popup->Size.y <= kPhoneLandscape.height + 0.5f);
    ui.Key(ImGuiKey_Escape);
    CHECK(!topics() && driver.catalog.request == "auto" && ui.page() == display);
    ui.Resize(kPhonePortrait);
    ui.Frames(3);

    driver.catalog.imported_id = "jim";
    driver.OfferImported();
    ui.Frames(3);
    ImGuiWindow* imported = ui.Window("##gpu_driver_imported/##body_");
    CHECK(imported != nullptr);
    if (imported) {
        press(imported->GetID("Use this driver"));
        CHECK(last() == "select custom jim" && !ExactWindow("##gpu_driver_imported"));
    }
    const size_t before_close = sent.size();
    driver.OfferImported();
    ui.Frames(3);
    ui.Key(ImGuiKey_Escape);
    CHECK(!ExactWindow("##gpu_driver_imported") && sent.size() == before_close);

    ui.GoToPage(play);
    ui.Frames(3);
    CHECK(ui.PageBody() && ui.PageBody()->ScrollMax.x == 0.0f);
    if (const ImGuiWindow* body_window = ui.PageBody()) {
        const ImVec2 top = body_window->Pos, size = body_window->Size;
        for (float y = 8.0f; y < size.y && ui.page() == play; y += 16.0f) ui.Click(ImVec2(top.x + size.x * 0.75f, top.y + y));
    }
    CHECK(ui.page() == display);
    CHECK(g_imgui_errors == 0);
    CHECK(!ui.QuitAsked());
    ui.Key(ImGuiKey_Escape);
    CHECK(ui.QuitAsked());
}

// Automatic and System first, the rest by name; GPU Memory Mode right below the driver, by touch and controller.
constexpr char kTurnipCatalog[] =
    "selected\textra\tturnip-stable-v2\n"
    "bundled\t1\tturnip\tTurnip (Mesa) 26.3.1\t26.3.1\t34\t67\ta\t\tturnip\tturnip\t0\t\t\t16384\n"
    "legacy\t1\tturnip-legacy\tTurnip Legacy (Mesa) 26.3.1\t26.3.1\t29\t67\tb\t\tturnip-legacy\tturnip\t0\t\t\t16384\n"
    "extra\t1\tfaux\tTurnip Faux123 1.3.1\t1.3.1\t29\t8\tc\t\tturnip-faux123\tturnip\t1\t\t\t16384\n"
    "extra\t1\tstable\tStable Turnip v2 26.2.3\t26.2.3\t34\t678\td\t\tturnip-stable-v2\tturnip\t1\t\t\t16384\n"
    "package\tpkg\tadreno build\t1.0\tSomeone\tturnip\t29\teeee\tlib.so\t\t\t\n"
    "traits\tturnip-stable-v2\tsysmem gmem\t710 720 722 830\t\t830\twhitebelyash\n";

void TestDriverOrderAndMemoryMode() {
    std::vector<std::string> sent;
    AndroidDriverPage driver([&sent](const std::string& command) { sent.push_back(command); });
    driver.catalog = android_driver::Parse(kTurnipCatalog);
    driver.device.api_level = 35;
    driver.device.kgsl = true;
    driver.device.chip_id = 0x44050001;
    driver.device.page_size = 4096;
    CHECK(driver.catalog.drivers.size() == 5);
    if (driver.catalog.drivers.size() != 5) return;

    std::vector<std::string> listed;
    for (const android_driver::Entry* entry : DriversByName(driver.catalog)) listed.push_back(DriverChoiceLabel(driver.catalog, *entry));
    CHECK(listed == std::vector<std::string>({"adreno build 1.0 (Imported)", "Stable Turnip v2 26.2.3", "Turnip (Mesa) 26.3.1",
                                              "Turnip Faux123 1.3.1", "Turnip Legacy (Mesa) 26.3.1"}));
    CHECK(driver.catalog.drivers[0].id == "turnip" && driver.catalog.Selected() && driver.catalog.Selected()->id == "stable");

    const std::string portuguese = ReadAll(fs::path(SOS_SOURCE_DIR) / "launcher" / "localization" / "pt_br_ui_text.inc");
    for (const char* line : {"GPU Memory Mode\tModo de memória da GPU", "GMEM (GPU Internal Memory)\tGMEM (Memória interna da GPU)",
                             "SYSMEM (System Memory)\tSYSMEM (Memória do sistema)", "Automatic: chooses the appropriate",
                             "GMEM: uses the GPU's internal memory", "SYSMEM: uses system memory"}) {
        CHECK(portuguese.find(line) != std::string::npos);
    }

    const int display = PageIndex(PageId::kDisplay);
    ImGuiID driver_combo = 0, memory_combo = 0;
    const auto configure = [&](trg::LauncherConfig& config) {
        config.mobile = MobileNavigation();
        config.pages[size_t(display)].draw = [&](trg::Ui& page) {
            driver.Rows(page);
            driver_combo = ImGui::GetID("##gpu_driver");
            memory_combo = ImGui::GetID("##gpu_memory_mode");
        };
    };
    for (const LogicalWindow& window : {kPhonePortrait, kPhoneLandscape}) {
        driver.catalog = android_driver::Parse(kTurnipCatalog);
        driver.device.chip_id = 0x44050001;
        driver.busy = false;
        sent.clear();
        HeadlessLauncher ui(window, 1.0f, display, configure);
        WatchImGuiErrors();
        ui.Frames(3);

        const auto list = [](ImGuiID combo) -> ImGuiWindow* {
            if (GImGui->OpenPopupStack.Size != 1) return nullptr;
            const ImGuiPopupData& popup = GImGui->OpenPopupStack.back();
            return popup.PopupId == ImHashStr("##ComboPopup", 0, combo) ? popup.Window : nullptr;
        };
        // What answers a finger down the middle of a window, so a hidden or clipped control is not found.
        const auto column = [&ui](const ImGuiWindow* in) {
            return ItemsDown(ui, in->Pos.x + in->Size.x * 0.5f, in->Pos.y, in->Pos.y + in->Size.y);
        };
        const auto find = [](const std::vector<HoverSpan>& spans, ImGuiID id) -> const HoverSpan* {
            for (const HoverSpan& span : spans) {
                if (span.id == id) return &span;
            }
            return nullptr;
        };

        driver.FocusSelector();
        ui.Frames(3);
        CHECK(GImGui->NavId == driver_combo);
        ui.Key(ImGuiKey_GamepadDpadDown);
        CHECK(GImGui->NavId == memory_combo);
        ui.Key(ImGuiKey_GamepadFaceDown);
        ImGuiWindow* options = list(memory_combo);
        CHECK(options != nullptr);
        if (!options) return;
        const ImGuiID sysmem = options->GetID("SYSMEM (System Memory)");
        for (int press = 0; press < 3 && GImGui->NavId != sysmem; ++press) ui.Key(ImGuiKey_GamepadDpadDown);
        CHECK(GImGui->NavId == sysmem);
        ui.Key(ImGuiKey_GamepadFaceDown);
        CHECK(sent == std::vector<std::string>({"memory sysmem"}) && GImGui->OpenPopupStack.Size == 0);
        driver.busy = false;

        const auto tap = [&](const char* option, bool offered) {
            const std::vector<HoverSpan> page = column(ui.PageBody());
            const HoverSpan* combo = find(page, memory_combo);
            CHECK(combo != nullptr);
            if (!combo) return;
            ui.Click(combo->rect.GetCenter());
            ImGuiWindow* opened = list(memory_combo);
            CHECK(opened != nullptr);
            if (!opened) return;
            const std::vector<HoverSpan> rows = column(opened);
            const HoverSpan* row = find(rows, opened->GetID(option));
            CHECK((row != nullptr) == offered);
            if (row) ui.Click(row->rect.GetCenter());
            if (GImGui->OpenPopupStack.Size > 0) ImGui::ClosePopupToLevel(0, false);
            ui.Frames(2);
            driver.busy = false;
        };

        const std::vector<HoverSpan> page = column(ui.PageBody());
        const HoverSpan* above = find(page, driver_combo);
        const HoverSpan* below = find(page, memory_combo);
        CHECK(above != nullptr && below != nullptr && below == above + 1);

        tap("GMEM (GPU Internal Memory)", false);
        driver.device.chip_id = 0x43050a01;
        ui.Frames(2);
        sent.clear();
        tap("GMEM (GPU Internal Memory)", true);
        CHECK(sent == std::vector<std::string>({"memory gmem"}));
        driver.catalog.memory_mode = "gmem";
        sent.clear();
        tap("Automatic (Recommended)", true);
        CHECK(sent == std::vector<std::string>({"memory auto"}));

        driver.catalog.request = "auto";
        ui.Frames(2);
        CHECK(find(column(ui.PageBody()), memory_combo) == nullptr);
        CHECK(g_imgui_errors == 0);
    }

    driver.catalog = android_driver::Parse(kTurnipCatalog);
    driver.busy = false;
    HeadlessLauncher ui(kPhonePortrait, 1.0f, display, configure);
    WatchImGuiErrors();
    ui.Frames(3);
    driver.OpenDetails();
    ui.Frames(3);
    ImGuiWindow* body = ui.Window("##gpu_driver_topics/##body_");
    CHECK(body != nullptr);
    if (!body) return;
    body->StateStorage.SetInt(body->GetID("GPU Memory Mode"), 1);
    ui.Frames(3);
    // The explanation holds no control: the next thing that answers is the following topic.
    const std::vector<HoverSpan> topics =
        ItemsDown(ui, body->Pos.x + body->Size.x * 0.5f, body->Pos.y, body->Pos.y + body->Size.y);
    bool explains_only = false;
    for (size_t i = 0; i + 1 < topics.size(); ++i) {
        if (topics[i].id == body->GetID("GPU Memory Mode")) explains_only = topics[i + 1].id == body->GetID("Automatic");
    }
    CHECK(explains_only);
    CHECK(g_imgui_errors == 0);
}

// Every selection the Drivers page can show draws with balanced ID, style and table scopes, through the details dialog,
// a page change, rotation, the memory list and closing a popup by controller.
void TestDriverPageScopesBalanced() {
    const std::string body = std::string(kTurnipCatalog).substr(std::string(kTurnipCatalog).find('\n') + 1) +
                             "extra\t1\tpanvk\tPanVK Faux123 2.0.0\t2.0.0\t29\t\taaaa1111\t\tpanvk-faux123\tpanvk\t1\tMali-G57\tG57\t4096\n";
    struct Selection {
        const char* name;
        const char* line;
        bool memory_list;
    };
    const Selection selections[] = {
        {"Automatic", "selected\tauto\t\n", false},
        {"System", "selected\tsystem\t\n", false},
        {"Turnip", "selected\tturnip\t\n", false},
        {"Turnip Legacy", "selected\tturnip-legacy\t\n", false},
        {"Stable Turnip v2", "selected\textra\tturnip-stable-v2\n", true},
        {"PanVK", "selected\textra\tpanvk-faux123\n", false},
        {"Imported", "selected\tcustom\tpkg\n", false},
    };
    const int display = PageIndex(PageId::kDisplay), play = PageIndex(PageId::kPlay);
    for (const LogicalWindow& window : {kPhonePortrait, kPhoneLandscape}) {
    const char* orientation = window.width < window.height ? "portrait" : "landscape";
    for (const Selection& selection : selections) {
        for (const char* memory : {"", "memory\tsysmem\n", "memory\tgmem\n"}) {
            std::vector<std::string> sent;
            ImGuiID driver_combo = 0, memory_combo = 0;
            AndroidDriverPage driver([&sent](const std::string& command) { sent.push_back(command); });
            driver.catalog = android_driver::Parse(std::string(selection.line) + memory + body);
            driver.device.api_level = 35;
            driver.device.kgsl = true;
            driver.device.chip_id = 0x44050001;
            driver.device.page_size = 4096;
            CHECK(driver.catalog.known);

            HeadlessLauncher* host = nullptr;
            HeadlessLauncher ui(window, 1.0f, display, [&](trg::LauncherConfig& config) {
                config.mobile = MobileNavigation();
                config.pages[size_t(display)].draw = [&](trg::Ui& page) {
                    driver.Rows(page);
                    driver_combo = ImGui::GetID("##gpu_driver");
                    memory_combo = ImGui::GetID("##gpu_memory_mode");
                };
                config.pages[size_t(play)].draw = [&driver, &host, display](trg::Ui& page) {
                    driver.Shortcut(page, [&] { host->GoToPage(display); });
                };
            });
            host = &ui;
            WatchImGuiErrors();
            ui.Frames(3);
            const std::string where = std::string(selection.name) + (*memory ? ", " : "") + memory;
            const auto expect = [&](bool ok, const char* step) {
                ++g_checks;
                if (ok) return;
                ++g_failures;
                std::printf("FAIL %s [%s] popups=%d nav=0x%x: %s\n", where.c_str(), orientation, GImGui->OpenPopupStack.Size,
                            GImGui->NavId, step);
            };
            expect(ui.PageBody() && ui.PageBody()->ScrollMax.x == 0.0f, "page fits the width");

            driver.FocusSelector();
            ui.Frames(3);
            expect(GImGui->NavId == driver_combo, "FocusSelector focuses the driver combo");
            ui.Key(ImGuiKey_GamepadDpadDown);
            ui.Key(ImGuiKey_GamepadDpadUp);
            expect(GImGui->NavId == driver_combo && GImGui->NavCursorVisible, "the controller cursor is on the driver combo");
            ui.Key(ImGuiKey_GamepadFaceDown);
            expect(GImGui->OpenPopupStack.Size == 1, "A opens the driver list");
            ui.Key(ImGuiKey_GamepadFaceRight);
            expect(GImGui->OpenPopupStack.Size == 0, "B closes the driver list");
            expect(GImGui->NavId == driver_combo, "focus returns to the driver combo");
            if (selection.memory_list) {
                ui.Key(ImGuiKey_GamepadDpadDown);
                expect(GImGui->NavId == memory_combo, "Down reaches the memory combo");
                ui.Key(ImGuiKey_GamepadFaceDown);
                const bool one = GImGui->OpenPopupStack.Size == 1;
                expect(one, "A opens the memory list");
                ImGuiWindow* options = nullptr;
                if (one && GImGui->OpenPopupStack.back().PopupId == ImHashStr("##ComboPopup", 0, memory_combo)) {
                    options = GImGui->OpenPopupStack.back().Window;
                }
                expect(options != nullptr, "the open popup is the memory list");
                if (options) {
                    const ImGuiID sysmem = options->GetID("SYSMEM (System Memory)");
                    for (int press = 0; press < 3 && GImGui->NavId != sysmem; ++press) ui.Key(ImGuiKey_GamepadDpadDown);
                    expect(GImGui->NavId == sysmem, "the list reaches SYSMEM");
                    ui.Key(ImGuiKey_GamepadFaceDown);
                    const bool already = std::string(memory) == "memory\tsysmem\n";
                    expect(already ? sent.empty() : sent == std::vector<std::string>({"memory sysmem"}),
                           "choosing SYSMEM sends it once, and nothing when it is already chosen");
                    expect(GImGui->OpenPopupStack.Size == 0, "choosing closes the memory list");
                }
            }
            driver.busy = false;
            driver.OpenDetails();
            ui.Frames(3);
            expect(ExactWindow("##gpu_driver_topics") != nullptr, "the details dialog opens");
            ui.Key(ImGuiKey_GamepadFaceRight);
            expect(ExactWindow("##gpu_driver_topics") == nullptr, "B closes the details dialog");
            expect(GImGui->OpenPopupStack.Size == 0, "no popup is left after the details dialog");
            driver.FocusSelector();
            ui.Frames(3);
            expect(GImGui->NavId == driver_combo, "focus reaches the driver combo again after the details dialog");

            driver.catalog.request = "system";
            driver.catalog.selected_id.clear();
            ui.Frames(3);
            driver.catalog.request = "auto";
            ui.Frames(3);

            ui.GoToPage(play);
            ui.Frames(3);
            ui.GoToPage(display);
            ui.Frames(3);
            ui.Resize(window.width < window.height ? kPhoneLandscape : kPhonePortrait);
            ui.Frames(3);
            ui.Resize(window);
            ui.Frames(3);

            expect(g_imgui_errors == 0 && !ui.QuitAsked(), "no ImGui scope error and no quit");
        }
    }
    }
}

// Game Storage on the Android launcher in real frames with no window: internal storage alone until the activity lists
// volumes, the Install Game confirmation picking the SD card when internal storage is too small, Back cancelling it, the
// section's rows, the move's progress, and the card shown while the installation's SD card is absent.
void TestAndroidStoragePage() {
    namespace storage = android::storage;
    const fs::path temp = fs::canonical(fs::temp_directory_path());
    const std::string prefix = "sos_storage_page_";
    const fs::path base = temp / (prefix + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const bool created = fs::create_directory(base);
    CHECK(created);
    if (!created) return;
    const fs::path game_dir = base / "files" / "game";
    const fs::path sd_app = base / "sd" / "files";
    fs::create_directories(game_dir);
    fs::create_directories(sd_app);

    std::vector<std::string> logged;
    AndroidStoragePage page(game_dir, [&](const std::string& line) { logged.push_back(line); },
                            [](const fs::path&) { return true; });
    page.Refresh(false);
    CHECK(page.volumes().size() == 1 && page.volumes()[0].id == storage::kInternalId && page.available());

    const std::string listing = "volume\tinternal\tinternal\t0\t1\t" + std::to_string(64ull << 30) + "\t" +
                                std::to_string(1ull << 30) + "\t" + Utf8(game_dir.parent_path()) + "\t\n" +
                                "volume\tabcd-1234\tsd\t1\t1\t" + std::to_string(128ull << 30) + "\t" +
                                std::to_string(100ull << 30) + "\t" + Utf8(sd_app) + "\tSD card\n";
    page.SetVolumes(storage::ParseVolumes(listing));
    CHECK(page.volumes().size() == 2);
    StorageOffer offer;
    offer.title = kGameTitle;
    offer.region = "USA";
    offer.version = "01.00";
    offer.title_id = "CUSA57767";
    offer.need = {8ull << 30, 1ull << 30, 0, storage::SourceKind::kPackage};
    const std::vector<storage::Destination> plan = page.Plan(offer.need, true);
    CHECK(plan.size() == 2 && !plan[0].usable() && plan[1].usable() && plan[1].volume->id == "abcd-1234");
    for (const std::string& line : logged) CHECK(line.find(Utf8(base)) == std::string::npos);

    StorageDecision last = StorageDecision::kNone;
    std::string chosen;
    MoveMeter meter;
    meter.stage = 2;
    meter.total = 4ull << 30;
    bool moving = false;
    for (const LogicalWindow window : {kPhonePortrait, kPhoneLandscape}) {
        page.Offer(offer);
        CHECK(page.offering());
        const std::unique_ptr<HeadlessLauncher> ui = PageLauncher(window, true, [&](trg::Ui& rows) {
            if (moving) {
                meter.done = meter.done + (64ull << 20);
                rows.Row("Game files");
                page.MoveProgress(rows, meter, ImGui::GetTime());
                rows.EndRows();
            }
            page.Rows(rows, moving);
            std::string id;
            const StorageDecision decision = page.InstallDialog(rows, id);
            if (decision != StorageDecision::kNone) {
                last = decision;
                chosen = id;
            }
        });
        WatchImGuiErrors();
        ui->Frames(4);
        CHECK(!GImGui->OpenPopupStack.empty());
        ui->Key(ImGuiKey_Escape);
        CHECK(last == StorageDecision::kCancel && chosen.empty() && !page.offering());
        moving = true;
        ui->Frames(30);
        moving = false;
        CHECK(g_imgui_errors == 0 && ui->PageBody()->ScrollMax.x == 0.0f && !ui->QuitAsked());
        last = StorageDecision::kNone;
    }
    bool offered_sd = false, internal_short = false;
    for (const std::string& line : logged) {
        offered_sd = offered_sd || line.find("offer <sd-card abcd...>") != std::string::npos;
        internal_short = internal_short || (line.find("offer <internal-storage>") != std::string::npos &&
                                            line.find("not usable") != std::string::npos);
    }
    CHECK(offered_sd && internal_short);

    // The SD card that holds the installation is removed: the card with Retry and Change Location, nothing installed
    // anywhere else, and the location's name kept. Change Location only explains and offers a reinstall: cancelling it
    // leaves the record, the card's folder and the old copy's listing exactly as they were.
    std::string error;
    storage::Record on_sd;
    on_sd.volume = "abcd-1234";
    on_sd.kind = storage::VolumeKind::kSdCard;
    on_sd.storage_id = storage::NewStorageId();
    on_sd.root = storage::ExternalRoot(sd_app, on_sd.storage_id);
    WriteAll(on_sd.root / storage::kMarkerFile, "storage_id=" + on_sd.storage_id + "\nvolume=abcd-1234\n");
    CHECK(storage::WriteRecord(game_dir, on_sd, error));
    storage::Record older = on_sd;
    older.storage_id = storage::NewStorageId();
    older.root = storage::ExternalRoot(sd_app, older.storage_id);
    CHECK(storage::AddRetired(game_dir, older, error));
    const std::string record_before = ReadAll(game_dir / storage::kRecordFile);
    page.SetVolumes(storage::ParseVolumes(listing.substr(0, listing.find("volume\tabcd"))));
    page.Refresh(true);
    CHECK(!page.available() && page.location().state == storage::State::kMissing && page.LocationName() == "SD Card");
    CHECK(page.retired().size() == 1 && !page.retired()[0].present);
    for (const LogicalWindow window : {kPhonePortrait, kPhoneLandscape}) {
        ImRect change;
        const std::unique_ptr<HeadlessLauncher> ui = PageLauncher(window, true, [&](trg::Ui& rows) {
            page.UnavailableCard(rows);
            if (!ImGui::IsPopupOpen("##change_location")) change = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
            page.Rows(rows, false);
        });
        WatchImGuiErrors();
        ui->Frames(4);
        CHECK(g_imgui_errors == 0 && ui->PageBody()->ScrollMax.x == 0.0f);
        ui->Click(change.GetCenter());
        CHECK(!GImGui->OpenPopupStack.empty());
        ui->Frames(4);
        ui->Key(window.width < window.height ? ImGuiKey_Escape : ImGuiKey_GamepadFaceRight);
        CHECK(GImGui->OpenPopupStack.empty() && g_imgui_errors == 0 && !ui->QuitAsked());
    }
    CHECK(!page.TakeLocationChange() && !page.TakeRetiredRemoval());
    CHECK(ReadAll(game_dir / storage::kRecordFile) == record_before);
    CHECK(fs::is_regular_file(on_sd.root / storage::kMarkerFile) && storage::ReadRetired(game_dir).size() == 1);
    CHECK(!fs::exists(game_dir / "prepared"));

    // The card is back with two old copies: each has its own row and confirmation, dismissing removes nothing, and
    // confirming only asks for the removal of that copy. The window is tall enough to show every row.
    storage::Record second = on_sd;
    second.storage_id = storage::NewStorageId();
    second.root = storage::ExternalRoot(sd_app, second.storage_id);
    CHECK(storage::AddRetired(game_dir, second, error));
    for (const storage::Record& copy : {older, second}) {
        WriteAll(copy.root / storage::kMarkerFile, "storage_id=" + copy.storage_id + "\nvolume=abcd-1234\n");
    }
    page.SetVolumes(storage::ParseVolumes(listing));
    page.Refresh(true);
    CHECK(page.available() && page.retired().size() == 2 && page.retired()[0].present && page.retired()[1].present);
    {
        const std::unique_ptr<HeadlessLauncher> ui =
            PageLauncher(LogicalWindow{411, 2000}, true, [&](trg::Ui& rows) { page.Rows(rows, false); });
        WatchImGuiErrors();
        ui->Frames(30);
        CHECK(g_imgui_errors == 0 && ui->PageBody()->ScrollMax.x == 0.0f);
        const ImRect body = ui->PageBody()->Rect();
        std::map<ImGuiID, ImVec2> confirmations;
        for (float y = body.Min.y + 5.0f; y < body.Max.y && confirmations.size() < 2; y += 10.0f) {
            const ImVec2 at(body.Min.x + body.GetWidth() * 0.6f, y);
            ui->Click(at);
            if (GImGui->OpenPopupStack.empty()) continue;
            const ImGuiPopupData& popup = GImGui->OpenPopupStack.back();
            if (popup.Window && std::string_view(popup.Window->Name).starts_with("##confirm")) {
                confirmations.emplace(popup.PopupId, at);
            }
            ui->Key(ImGuiKey_Escape);
            CHECK(GImGui->OpenPopupStack.empty());
        }
        CHECK(confirmations.size() == 2 && !page.TakeRetiredRemoval() && !ui->QuitAsked());
        if (confirmations.size() == 2) {
            ui->Click(confirmations.begin()->second);
            ui->Frames(2);
            CHECK(!GImGui->OpenPopupStack.empty() && GImGui->OpenPopupStack.back().Window);
            if (!GImGui->OpenPopupStack.empty() && GImGui->OpenPopupStack.back().Window) {
                const ImGuiWindow* popup = GImGui->OpenPopupStack.back().Window;
                ui->Click(ImVec2(popup->Pos.x + popup->WindowPadding.x + 20.0f,
                                 popup->Pos.y + popup->Size.y - popup->WindowPadding.y - 10.0f));
            }
            const std::optional<std::string> removal = page.TakeRetiredRemoval();
            CHECK(removal && (*removal == older.storage_id || *removal == second.storage_id));
            CHECK(GImGui->OpenPopupStack.empty() && g_imgui_errors == 0);
        }
    }
    CHECK(fs::is_regular_file(older.root / storage::kMarkerFile) && fs::is_regular_file(second.root / storage::kMarkerFile));
    CHECK(ReadAll(game_dir / storage::kRecordFile) == record_before);

    const fs::path real = fs::canonical(base);
    const bool isolated = real == base && real.parent_path() == temp && real.filename().string().starts_with(prefix);
    CHECK(isolated);
    if (isolated) fs::remove_all(real);
}

void TestDriverCatalogLoading() {
    std::vector<std::string> sent, logged;
    const auto make = [&] {
        sent.clear();
        logged.clear();
        return AndroidDriverPage([&sent](const std::string& command) { sent.push_back(command); },
                                 [&logged](const std::string& reason) { logged.push_back(reason); });
    };
    const double limit = AndroidDriverPage::kAnswerSeconds;
    {
        AndroidDriverPage driver = make();
        driver.Poll(10.0);
        driver.Poll(10.1);
        CHECK(sent == std::vector<std::string>{"refresh"} && driver.busy && driver.failure().empty());
        CHECK(driver.Receive(true, kSampleCatalog, "") && driver.catalog.known && !driver.busy && driver.failure().empty());
        driver.Poll(10.0 + limit * 3);
        CHECK(sent.size() == 1 && logged.empty() && driver.catalog.drivers.size() == 4);
        CHECK(!driver.Receive(false, "", "the driver could not be selected"));
        CHECK(driver.catalog.drivers.size() == 4 && driver.failure().empty() && logged.size() == 1);
    }
    {
        AndroidDriverPage driver = make();
        driver.Poll(0.0);
        CHECK(!driver.Receive(true, "", "") && !driver.busy && !driver.failure().empty() && logged.size() == 1);
    }
    {
        AndroidDriverPage driver = make();
        driver.Poll(0.0);
        CHECK(!driver.Receive(true, "not a catalog\n", "") && !driver.catalog.known && !driver.failure().empty());
    }
    {
        AndroidDriverPage driver = make();
        driver.Poll(0.0);
        CHECK(!driver.Receive(false, "", "java.io.IOException: no space left"));
        CHECK(driver.failure() == "java.io.IOException: no space left" && logged.back() == driver.failure());
    }
    {
        AndroidDriverPage driver = make();
        driver.Poll(5.0);
        driver.Poll(6.0);
        driver.Poll(5.0 + limit - 1.0);
        CHECK(driver.busy && driver.failure().empty());
        driver.Poll(6.0 + limit);
        CHECK(!driver.busy && !driver.failure().empty() && logged.size() == 1);
        CHECK(driver.Receive(true, kSampleCatalog, "") && driver.failure().empty() && driver.catalog.known);
    }
    {
        AndroidDriverPage driver = make();
        driver.Command("import");
        driver.Poll(0.0);
        driver.Poll(limit * 10);
        CHECK(driver.busy && logged.empty());
    }

    AndroidDriverPage driver = make();
    const std::unique_ptr<HeadlessLauncher> ui = PageLauncher(kPhonePortrait, true, [&](trg::Ui& page) {
        driver.Poll(ImGui::GetTime());
        driver.Rows(page);
    });
    WatchImGuiErrors();
    ui->Frames(3);
    CHECK(sent == std::vector<std::string>{"refresh"} && driver.busy && !driver.catalog.known);
    ui->Resize(kPhoneLandscape);
    ui->Frames(3);
    CHECK(sent.size() == 1 && driver.busy && ui->PageBody()->ScrollMax.x == 0.0f);
    CHECK(!driver.Receive(false, "", "no catalog"));
    ui->Frames(3);
    for (int rows = 0; rows < 4 && sent.size() == 1; ++rows) {
        const ImGuiID label = ImHashStr("The installed drivers could not be listed", 0, RowsTableId(ui->PageBody(), rows));
        ImGui::ActivateItemByID(ImHashStr("Retry", 0, label));
        ui->Frames(3);
    }
    CHECK(sent == (std::vector<std::string>{"refresh", "refresh"}) && driver.busy && driver.failure().empty());
    CHECK(driver.Receive(true, kSampleCatalog, ""));
    ui->Resize(kPhonePortrait);
    ui->Frames(3);
    CHECK(driver.catalog.known && g_imgui_errors == 0 && !ui->QuitAsked());

    AndroidDriverPage again = make();
    again.Poll(0.0);
    CHECK(sent == std::vector<std::string>{"refresh"});

    const fs::path source(SOS_SOURCE_DIR);
    const std::string launcher = ReadAll(source / "launcher" / "launcher.cpp");
    CHECK(launcher.find("SendDriverCommand(command);") != std::string::npos && launcher.find("driver_catalog_") == std::string::npos);
    CHECK(Between(launcher, "void PageDisplay(trg::Ui& ui) {", "#ifndef __ANDROID__").find("GpuDriverRows(ui);") != std::string::npos);
    CHECK(ReadAll(source / "android/app/src/main/java/io/github/sonsofspartapc/LauncherActivity.java")
              .find("catch (IOException | RuntimeException | LinkageError") != std::string::npos);
    // The device recommendation names the game its evidence came from.
    const std::string page = std::regex_replace(ReadAll(source / "launcher" / "android_driver_page.cpp"), std::regex("\"\r?\n *\""), "");
    CHECK(page.find("(tested with Dragon's Crown Pro)") != std::string::npos);
    CHECK(ReadAll(source / "launcher" / "localization" / "pt_br_ui_text.inc").find("(testado com Dragon's Crown Pro)") != std::string::npos);
}

void TestHeaderSponsorButton() {
    for (const LogicalWindow window : {kPhonePortrait, kPhoneLandscape, LogicalWindow{320, 640}}) {
        float reserved = -1.0f;
        HeadlessLauncher ui(window, 1.0f, 0, [&](trg::LauncherConfig& config) {
            config.mobile = MobileNavigation();
            config.sponsor = {"Sponsor on GitHub", "https://example.invalid/sponsor", ImTextureID{}};
            config.branding.background = [&reserved](const trg::HeaderContext& header) { reserved = header.reserved_right; };
        });
        WatchImGuiErrors();
        ui.Frames(3);
        const ImGuiWindow* root = ExactWindow("##trg_launcher");
        CHECK(root != nullptr);
        if (!root) continue;
        const float corner = trg::layout::mobile::kHeaderButtonGap;
        ImGui::GetIO().AddMousePosEvent(window.width - corner - 24.0f, corner + 24.0f);
        ui.Frames(2);
        const ImGuiID button = ImHashStr("##sponsor_header", 0, root->ID);
        CHECK(GImGui->HoveredId == button);
        CHECK(Draws(root, trg::Theme::Midnight().sponsor_hot));
        CHECK(reserved >= 48.0f + corner);
        CHECK(g_imgui_errors == 0);
    }

    float reserved = -1.0f;
    HeadlessLauncher desktop(LogicalWindow{1280, 720}, 1.0f, 0, [&](trg::LauncherConfig& config) {
        config.sponsor = {"Sponsor on GitHub", "https://example.invalid/sponsor", ImTextureID{}};
        config.branding.background = [&reserved](const trg::HeaderContext& header) { reserved = header.reserved_right; };
    });
    desktop.Frames(3);
    const ImGuiWindow* root = ExactWindow("##trg_launcher");
    ImGui::GetIO().AddMousePosEvent(1280.0f - 32.0f, 32.0f);
    desktop.Frames(2);
    CHECK(root && GImGui->HoveredId != ImHashStr("##sponsor_header", 0, root->ID) && reserved == 0.0f);
}

void TestTouchSponsorCard() {
    for (const LogicalWindow window : {kPhonePortrait, kPhoneLandscape}) {
        HeadlessLauncher ui(window, 1.0f, 0, [&](trg::LauncherConfig& config) {
            config.mobile = MobileNavigation();
            config.sponsor = {"Sponsor on GitHub", "https://example.invalid/sponsor", ImTextureID{}};
            config.pages.front().draw = [](trg::Ui& page) {
                page.Centered("God of War: Sons of Sparta", trg::layout::kTextSection, page.theme().accent);
                page.SponsorCard("Support the project", "This free, open-source project is developed in my spare time.");
            };
        });
        WatchImGuiErrors();
        ui.Frames(3);
        const ImGuiWindow* body = ui.PageBody();
        const float middle = (body->WorkRect.Min.x + body->WorkRect.Max.x) * 0.5f;
        const std::vector<HoverSpan> items = ItemsDown(ui, middle, body->InnerRect.Min.y + 2.0f, body->InnerRect.Max.y - 2.0f);
        CHECK(items.size() == 1);
        if (!items.empty()) CHECK(items[0].rect.GetHeight() >= 40.0f && items[0].rect.GetWidth() < body->WorkRect.GetWidth());
        CHECK(Draws(body, trg::Theme::Midnight().sponsor));
        CHECK(body->ScrollMax.x == 0.0f && g_imgui_errors == 0 && !ui.QuitAsked());
    }
}

// The bottom bar and its sheet mark the selected page as the sidebar does: action fill and action edge.
void TestSelectedPageStyle() {
    const ImVec4 fill(0.20f, 0.40f, 0.60f, 1.0f), edge(0.80f, 0.10f, 0.20f, 1.0f), link(0.90f, 0.80f, 0.30f, 1.0f);
    HeadlessLauncher ui(kPhonePortrait, 1.0f, PageIndex(PageId::kDisplay), [&](trg::LauncherConfig& config) {
        config.mobile = MobileNavigation();
        config.theme = trg::Theme::Midnight().WithAction(fill, edge, link);
    });
    WatchImGuiErrors();
    ui.Frames(3);
    const ImGuiWindow* nav = ui.Window("/##nav_bar_");
    CHECK(nav && Draws(nav, fill) && Draws(nav, edge));
    if (!nav) return;
    ui.Click(Center(nav, 1.5f / 4.0f, 0.5f));
    ui.Frames(2);
    const ImGuiWindow* sheet = ExactWindow("##nav_sheet");
    CHECK(sheet && Draws(sheet, fill) && Draws(sheet, edge));
    CHECK(g_imgui_errors == 0);
}

void TestActionButtonStyleScope() {
    int colors = -1, vars = -1;
    const std::unique_ptr<HeadlessLauncher> ui = PageLauncher(kPhonePortrait, true, [&](trg::Ui& page) {
        const int colors_before = GImGui->ColorStack.Size, vars_before = GImGui->StyleVarStack.Size;
        page.ActionButton("Action", ImVec2(200.0f, 48.0f));
        colors = GImGui->ColorStack.Size - colors_before;
        vars = GImGui->StyleVarStack.Size - vars_before;
    });
    WatchImGuiErrors();
    ui->Frames(3);
    CHECK(colors == 0 && vars == 0 && g_imgui_errors == 0);
}

// A long row of choices wraps into a grid on a phone instead of running off the page.
void TestSegmentedGrid() {
    int clicked = -2;
    const std::unique_ptr<HeadlessLauncher> ui = PageLauncher(kPhonePortrait, true, [&](trg::Ui& page) {
        const int chosen = page.Segmented("wide", {"Automatic choice", "Always on screen", "Hidden until touched", "Off"}, 0);
        if (chosen >= 0) clicked = chosen;
    });
    WatchImGuiErrors();
    ui->Frames(3);
    CHECK(ui->PageBody()->ScrollMax.x == 0.0f && g_imgui_errors == 0);
    CHECK(clicked == -2);
}

void TestNoSidewaysPageScroll() {
    for (const bool mobile : {true, false}) {
        const std::unique_ptr<HeadlessLauncher> ui =
            PageLauncher(mobile ? kPhonePortrait : LogicalWindow{900, 648}, mobile, [](trg::Ui&) { ImGui::Dummy(ImVec2(3000, 40)); });
        ui->Frames(4);
        CHECK(ui->PageBody()->ScrollMax.x == 0.0f);
    }
}

// The Off | On switch writes the game screen's own touch settings, keeping everything else in the file.
void TestOnScreenControllerRow() {
    const fs::path base = fs::temp_directory_path() / ("sos_on_screen_controller_" +
                                                         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const fs::path file = OnScreenControllerFile(base / "game" / "user");
    CHECK(file == base / "touch" / "controls.properties");
    const struct {
        const char* saved;
        bool on;
    } cases[] = {{nullptr, true}, {"opacity=0.5\n", true}, {"mode=auto\n", true}, {"mode=on\n", true}, {"mode=off\n", false}};
    for (const auto& entry : cases) {
        RemoveScratch(base);
        if (entry.saved) {
            fs::create_directories(file.parent_path());
            WriteAll(file, entry.saved);
        }
        CHECK(OnScreenControllerOn(trg::TextFileSettings(Utf8(file))) == entry.on);
    }
    for (const LogicalWindow window : {kPhonePortrait, kPhoneLandscape}) {
        RemoveScratch(base);
        trg::TextFileSettings touch(Utf8(file));
        ImRect on;
        const std::unique_ptr<HeadlessLauncher> ui = PageLauncher(window, true, [&](trg::Ui& page) {
            OnScreenControllerRow(page, touch);
            on = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
        });
        ui->Frames(3);
        ui->Click(on.GetCenter());
        CHECK(!fs::exists(file));
        const ImVec2 off(on.Min.x - 6.0f - on.GetWidth() * 0.5f, on.GetCenter().y);
        ui->Click(off);
        CHECK(ReadAll(file).find("mode = off\n") != std::string::npos);
        ui->Click(on.GetCenter());
        CHECK(ReadAll(file).find("mode = on\n") != std::string::npos && ReadAll(file).find("auto") == std::string::npos);
    }
    WriteAll(file, "#saved by the game\nmode=auto\nopacity=0.7\nlayout.x.l1=10.0\n");
    trg::TextFileSettings touch(Utf8(file));
    touch.Set("mode", "off");
    CHECK(touch.Save() && ReadAll(file) == "#saved by the game\nmode = off\nopacity=0.7\nlayout.x.l1=10.0\n");
    RemoveScratch(base);
    SetUiLocale("pt", "BR");
    CHECK(std::string_view(Tr(kOnScreenControllerName)) == "Controle na tela");
    CHECK(std::string_view(Tr(kOnScreenControllerHelp)).rfind("Mostra os controles virtuais", 0) == 0);
    CHECK(std::string_view(Tr(kOnScreenControllerNotSaved)).find("Controle na tela.") != std::string_view::npos);
    SetUiLocale("en", "US");
    CHECK(std::string_view(Tr(kOnScreenControllerName)) == kOnScreenControllerName);
}

// Show Settings Button shares the game screen's file with the On-screen Controller and never changes its key.
void TestSettingsButtonRow() {
    const fs::path base = fs::temp_directory_path() / ("sos_on_screen_controller_button_" +
                                                         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const fs::path file = OnScreenControllerFile(base / "game" / "user");
    const struct {
        const char* saved;
        bool on;
    } cases[] = {{nullptr, true},
                 {"opacity=0.5\n", true},
                 {"settings_button=on\n", true},
                 {"settings_button=off\n", false},
                 {"settings_button=sideways\n", true},
                 {"mode=off\n", true},
                 {"mode=off\nsettings_button=off\n", false}};
    for (const auto& entry : cases) {
        RemoveScratch(base);
        if (entry.saved) WriteAll(file, entry.saved);
        CHECK(SettingsButtonOn(trg::TextFileSettings(Utf8(file))) == entry.on);
    }
    for (const LogicalWindow window : {kPhonePortrait, kPhoneLandscape}) {
        RemoveScratch(base);
        trg::TextFileSettings touch(Utf8(file));
        ImRect on;
        const std::unique_ptr<HeadlessLauncher> ui = PageLauncher(window, true, [&](trg::Ui& page) {
            SettingsButtonRow(page, touch);
            on = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
        });
        ui->Frames(3);
        ui->Click(on.GetCenter());
        CHECK(!fs::exists(file));
        const ImVec2 off(on.Min.x - 6.0f - on.GetWidth() * 0.5f, on.GetCenter().y);
        ui->Click(off);
        CHECK(ReadAll(file).find("settings_button = off\n") != std::string::npos && ReadAll(file).find("mode") == std::string::npos);
        ui->Click(on.GetCenter());
        CHECK(ReadAll(file).find("settings_button = on\n") != std::string::npos);
        // The game screen saved in the meantime: the launcher's switch keeps what it wrote.
        WriteAll(file, "settings_button=on\nopacity=0.9\nmode=off\n");
        ui->Click(off);
        CHECK(ReadAll(file).find("opacity=0.9") != std::string::npos && ReadAll(file).find("mode=off") != std::string::npos &&
              ReadAll(file).find("settings_button = off\n") != std::string::npos);
    }

    RemoveScratch(base);
    WriteAll(file, "settings_button=on\nopacity=0.7\n");
    OnScreenControllerSetting setting;
    CHECK(SettingsButtonOn(setting.Current(base / "game" / "user")));
    WriteAll(file, "settings_button=off\nmode=off\n");
    fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(2));
    trg::TextFileSettings& reread = setting.Current(base / "game" / "user");
    CHECK(!SettingsButtonOn(reread) && !OnScreenControllerOn(reread));
    RemoveScratch(base);

    const fs::path source(SOS_SOURCE_DIR);
    const std::string controls = Between(ReadAll(source / "launcher" / "launcher.cpp"), "void PageControls(trg::Ui& ui) {", "#else");
    const size_t row = controls.find("SettingsButtonRow(ui, touch);");
    CHECK(row != std::string::npos && controls.find("#ifdef __ANDROID__") < row &&
          controls.find("OnScreenControllerRow(ui, touch);") < row &&
          controls.find("trg::TextFileSettings& touch = on_screen_controller_.Current(UserDir());") < row);
    SetUiLocale("pt", "BR");
    CHECK(std::string_view(Tr(kSettingsButtonName)) == "Mostrar bot\xc3\xa3o de configura\xc3\xa7\xc3\xb5" "es");
    CHECK(std::string_view(Tr(kSettingsButtonHelp)) != kSettingsButtonHelp &&
          std::string_view(Tr(kSettingsButtonNotSaved)) != kSettingsButtonNotSaved);
    SetUiLocale("en", "US");
}

void TestRemoveUpdateQuestion() {
    const std::string english = std::string("This removes installed game updates for ") + "CUSA00000" +
                                " and returns the game to its base version.";
    SetUiLocale("pt", "BR");
    CHECK(TrValue(english) ==
          "Isto remove as atualiza\xc3\xa7\xc3\xb5" "es instaladas do jogo CUSA00000 e devolve o jogo \xc3\xa0 vers\xc3\xa3o base.");
    SetUiLocale("en", "US");
    CHECK(TrValue(english) == english);
    CHECK(ReadAll(fs::path(SOS_SOURCE_DIR) / "launcher" / "launcher.cpp")
              .find("TrValue(std::string(\"This removes installed game updates for \") + build_->title_id") !=
          std::string::npos);
}

// D-pad between the sidebar and the page, A into the page, B back out, never Quit.
void TestControllerContentNavigation() {
    for (const float scale : kDisplayScales) {
        ImGuiID setting = 0;
        HeadlessLauncher pad(LogicalWindow{1152, 720}, scale, 0, [&setting](trg::LauncherConfig& config) {
            for (trg::Page& page : config.pages) {
                page.draw = [&setting](trg::Ui&) {
                    ImGui::Button("Setting");
                    setting = ImGui::GetItemID();
                };
            }
        });
        pad.Frames(3);
        pad.Key(ImGuiKey_GamepadDpadDown);
        pad.Key(ImGuiKey_GamepadDpadUp);
        CHECK(GImGui->NavId == pad.PageBody()->ChildId);
        pad.Key(ImGuiKey_GamepadDpadLeft);
        CHECK(pad.SidebarBoxFocused());
        pad.Key(ImGuiKey_GamepadDpadRight);
        CHECK(GImGui->NavId == pad.PageBody()->ChildId);
        pad.Key(ImGuiKey_GamepadFaceDown);
        CHECK(GImGui->NavWindow == pad.PageBody() && setting != 0 && GImGui->NavId == setting);
        pad.Key(ImGuiKey_GamepadFaceRight);
        CHECK(GImGui->NavId == pad.PageBody()->ChildId);
        pad.Key(ImGuiKey_GamepadDpadLeft);
        CHECK(pad.SidebarBoxFocused() && !pad.QuitAsked());
    }
}

// The Android side of the layout: the activity follows the sensor in both orientations and keeps itself through
// rotation and font changes, and the host sizes one ImGui unit as one dp with the system font scale.
void TestAndroidLayoutSources() {
    const fs::path source(SOS_SOURCE_DIR);
    const std::string manifest = ReadAll(source / "android/app/src/main/AndroidManifest.xml");
    const std::string launcher_activity = Between(manifest, "android:name=\".LauncherActivity\"", "/>");
    CHECK(launcher_activity.find("android:screenOrientation=\"fullUser\"") != std::string::npos);
    CHECK(launcher_activity.find("density|fontScale") != std::string::npos && launcher_activity.find("smallestScreenSize") != std::string::npos);
    const std::string activity = ReadAll(source / "android/app/src/main/java/io/github/sonsofspartapc/LauncherActivity.java");
    CHECK(activity.find("public void onConfigurationChanged(") != std::string::npos &&
          activity.find("getResources().getConfiguration().fontScale") != std::string::npos);
    const std::string host = ReadAll(source / "android/native/launcher_host_android.cpp");
    CHECK(host.find("if (gl.density > 0.0f) return gl.density;") != std::string::npos);
    CHECK(host.find("ImGui::GetStyle().FontScaleMain = std::clamp(font_scale, kLeastFontScale, kMostFontScale);") != std::string::npos);
    CHECK(ReadAll(source / "launcher" / "host.cpp").find("ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);") !=
          std::string::npos);
    // Every page dialog closes with Back, B or a tap outside on a phone, and lists use finger-sized rows.
    for (const char* page : {"package_browser.cpp", "problem_dialog.cpp", "trophy_page.cpp", "my_reports.cpp"}) {
        CHECK(ReadAll(source / "launcher" / page).find("trg::TouchDismissed()") != std::string::npos);
    }
    for (const char* page : {"package_browser.cpp", "leaderboard_page.cpp", "launcher.cpp"}) {
        CHECK(ReadAll(source / "launcher" / page).find("ImGui::Selectable(") == std::string::npos);
    }
    CHECK(ReadAll(source / "launcher" / "leaderboard_page.cpp").find("trg::TouchTableSize(least)") != std::string::npos);
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestMobileNavigation();
    TestImGuiErrorCounter();
    TestDriverNames();
    TestAndroidDriverPage();
    TestDriverOrderAndMemoryMode();
    TestDriverPageScopesBalanced();
    TestAndroidStoragePage();
    TestDriverCatalogLoading();
    TestHeaderSponsorButton();
    TestTouchSponsorCard();
    TestSelectedPageStyle();
    TestActionButtonStyleScope();
    TestSegmentedGrid();
    TestNoSidewaysPageScroll();
    TestOnScreenControllerRow();
    TestSettingsButtonRow();
    TestRemoveUpdateQuestion();
    TestControllerContentNavigation();
    TestAndroidLayoutSources();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
