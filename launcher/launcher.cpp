#include "sos_launcher.h"
#include "startup_phase.h"

#include <chrono>
#include <SDL3/SDL.h>
#include <algorithm>
#include <cfloat>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <imgui.h>

#include "trg/headers.h"
#include "trg/launcher.h"
#include "trg/platform.h"

#include "bug_report_page.h"
#include "controller_icons.h"
#include "controller_prompts.h"
#include "dcp_graphics.h"
#include "dcp_png.h"
#include "game_files.h"
#include "game_install.h"
#include "game_process.h"
#include "gpu_probe_process.h"
#include "graphics_probe.h"
#include "header_art.h"
#include "host.h"
#include "launcher_escape.h"
#include "launcher_theme.h"
#include "localization/ui_text.h"
#include "integrity_badge.h"
#include "leaderboard_page.h"
#include "online_page.h"
#include "online_settings.h"
#include "options.h"
#include "package_browser.h"
#include "pad_capture.h"
#include "page_icons.h"
#include "paths.h"
#include "placement.h"
#include "play_gate.h"
#include "problem_dialog.h"
#include "settings.h"
#include "shift_key.h"
#include "sos_cheat_patch.h"
#include "sos_cheats.h"
#include "sos_displays.h"
#include "sos_instance.h"
#include "sos_keys.h"
#include "trophies/trophy_notice_text.h"
#include "trophy_page.h"
#include "update_config.h"
#include "updater/update_platform.h"
#include "updater/update_ui.h"
#include "utf8.h"

#ifndef SOS_PORT_VERSION
#define SOS_PORT_VERSION "unknown"
#endif
#define SOS_TRG_LAUNCHER_VERSION "1.1.0"

// Dear ImGui's SDL3 backend; it is not declared in its header.
ImGuiKey ImGui_ImplSDL3_KeyEventToImGuiKey(SDL_Keycode keycode, SDL_Scancode scancode);

extern "C" int dcp_check_vulkan(char* cause, size_t cause_size, char* advice, size_t advice_size);
extern "C" void dcp_accept_vulkan_probe(void);
extern "C" int dcp_gpu_probe_child(const char* token);

namespace sos {
namespace {

const char* TranslateLauncherText(const char* english) { return Tr(english); }

ImVec4 Rgb(int red, int green, int blue) { return ImVec4(red / 255.0f, green / 255.0f, blue / 255.0f, 1.0f); }

ImVec4 Hex(int rgb) { return Rgb((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }

ImU32 Col32(int rgb) { return IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255); }

const ImVec4 kAccent = Hex(palette::kAccent);
constexpr double kPlayFeedbackSeconds = 0.0;
// PLAY's steps as startup phases (the watchdog budgets them by the "play:" prefix).
constexpr const char kPlayRecheckStage[] = "play: game files recheck";
constexpr const char kPlayGraphicsStage[] = "play: graphics preflight";
constexpr const char kPlaySaveStage[] = "play: settings save";
constexpr const char kPlayStartingStage[] = "play: starting";
constexpr char kPortTitle[] = "God of War: Sons of Sparta PC";
constexpr char kInstallTitle[] = "Select your Sons of Sparta base game package";
constexpr char kInstallUpdateTitle[] = "Select your Sons of Sparta update package";
const std::string kPortUrl = std::string("https://") + kPortRepository;

ImGuiKey ImGuiKeyOf(int scancode) {
    const SDL_Keycode keycode = SDL_GetKeyFromScancode(static_cast<SDL_Scancode>(scancode), SDL_KMOD_NONE, false);
    return ImGui_ImplSDL3_KeyEventToImGuiKey(keycode, static_cast<SDL_Scancode>(scancode));
}

// The physical key behind a key ImGui reported; 0 when none is bindable.
int ScancodeOf(ImGuiKey key) {
    for (int scancode = 1; scancode < SDL_SCANCODE_COUNT; ++scancode) {
        if (sos_key_bindable(scancode) && ImGuiKeyOf(scancode) == key) {
            return scancode;
        }
    }
    return 0;
}

// The controller buttons a shortcut may use, as Dear ImGui reports them.
struct PadBinding {
    ImGuiKey key;
    SDL_GamepadButton button;
};

constexpr PadBinding kPadBindings[] = {
    {ImGuiKey_GamepadFaceDown, SDL_GAMEPAD_BUTTON_SOUTH},
    {ImGuiKey_GamepadFaceRight, SDL_GAMEPAD_BUTTON_EAST},
    {ImGuiKey_GamepadFaceLeft, SDL_GAMEPAD_BUTTON_WEST},
    {ImGuiKey_GamepadFaceUp, SDL_GAMEPAD_BUTTON_NORTH},
    {ImGuiKey_GamepadBack, SDL_GAMEPAD_BUTTON_BACK},
    {ImGuiKey_GamepadStart, SDL_GAMEPAD_BUTTON_START},
    {ImGuiKey_GamepadL1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
    {ImGuiKey_GamepadR1, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
    {ImGuiKey_GamepadL3, SDL_GAMEPAD_BUTTON_LEFT_STICK},
    {ImGuiKey_GamepadR3, SDL_GAMEPAD_BUTTON_RIGHT_STICK},
    {ImGuiKey_GamepadDpadUp, SDL_GAMEPAD_BUTTON_DPAD_UP},
    {ImGuiKey_GamepadDpadDown, SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    {ImGuiKey_GamepadDpadLeft, SDL_GAMEPAD_BUTTON_DPAD_LEFT},
    {ImGuiKey_GamepadDpadRight, SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
};

uint32_t HeldPadButtons() {
    uint32_t held = 0;
    for (const PadBinding& binding : kPadBindings) {
        if (ImGui::IsKeyDown(binding.key)) {
            held |= 1u << static_cast<unsigned>(binding.button);
        }
    }
    return held;
}

uint32_t PressedPadButtons() {
    uint32_t pressed = 0;
    for (const PadBinding& binding : kPadBindings) {
        if (ImGui::IsKeyPressed(binding.key, false)) {
            pressed |= 1u << static_cast<unsigned>(binding.button);
        }
    }
    return pressed;
}

std::string GameFilesHelp() {
    return Tr("Select your own legally obtained Sons of Sparta package (.pkg). Supported: ") + SupportedBuildsText() +
           Tr(". The base game is required and plays on its own; an update is optional and can be added later. The game "
              "is unpacked into the game folder next to the program (about 9 GB). No game files are included. "
              "Reinstalling keeps your saves and settings.");
}
constexpr char kUpdateHelp[] =
    "Optional. Select the update package (.pkg) of the installed game: it is checked, laid over the base game and "
    "activated. The base game stays installed, and saves and settings are kept.";
#ifdef _WIN32
constexpr char kShowLauncherHelp[] = "Off starts the game directly. Hold Shift while starting to bring it back.";
#else
constexpr char kShowLauncherHelp[] =
    "Off starts the game directly. Hold Shift while starting, or start the program with --launcher, to bring it back.";
#endif
constexpr char kWindowSizeHelp[] =
    "The game window's size in pixels in Windowed mode. The picture keeps its shape: other window shapes get black bars.";
constexpr char kGraphicsCardHelp[] =
    "Selects which graphics card renders the game. If the selected card is no longer available, the first available "
    "card is used.";
constexpr char kMonitorHelp[] = "The display the game opens on.";
constexpr char kVSyncHelp[] = "On prevents tearing. Off allows it, for the lowest latency and G-Sync/FreeSync.";
constexpr char kPresentationHelp[] =
    "Controls how the rendered image fits a window or display with a different aspect ratio.";
constexpr char kUpscaleHelp[] =
    "Enlarges the game's picture to a bigger window with AMD FidelityFX Super Resolution 1. It has no effect when the "
    "window is the size of the render resolution or smaller.";
constexpr char kSharpenHelp[] =
    "Sharpens the final picture (AMD RCAS). It applies when the window is the size of the render resolution, or "
    "together with FSR 1 in a bigger window.";
constexpr char kAspectRatioHelp[] =
    "Sets the shape of the render target and the Window size choices. 21:9 and 32:9 show more of the world at the "
    "sides with the same vertical view; some 2D scenes may show visual edges of the original backgrounds. "
    "The HUD and menus keep their proportions. Shapes other than 16:9 are experimental.";
constexpr char kRenderResolutionHelp[] =
    "The resolution the game renders at. It is separate from the window size: the picture is scaled to the window. "
    "Above 1080p the game runs in its PlayStation 4 Pro mode and needs a powerful graphics card.";
constexpr char kControllerPromptsHelp[] =
    "Automatic shows Xbox symbols while an Xbox controller is used and PlayStation symbols otherwise. PlayStation and "
    "Xbox always show that set. Only the symbols change, not the controls. Applies at the next game start.";
constexpr char kFrameCounterHelp[] = "Shows the new game frames a second and the time between them in a corner of the game.";
constexpr char kSkipIntroHelp[] = "Skips the startup logos and video; the game continues to the title screen as usual.";
constexpr char kUnlockHermesModeHelp[] =
    "Unlocks Hermes Mode from the beginning, without completing the campaign or entering the secret code. Existing saves "
    "are not modified.";
constexpr char kUnlockThePitHelp[] = "Unlock The Pit of Agonies without completing the main story";
constexpr char kAntiAliasingHelp[] =
    "SMAA smooths jagged edges on the finished picture, at a small cost in performance.";
constexpr char kAnisotropyHelp[] =
    "Sharper textures on floors and walls seen at an angle. Game uses the game's own filtering.";
constexpr char kFrameRateHelp[] =
    "60 FPS is the game's original rate. 30 FPS shows every second frame at the game's normal speed. Above 60 the game "
    "itself renders that many new frames a second, as far as your PC allows (its physics step stays at 60 Hz); with "
    "VSync on the display's refresh is the limit. Unlimited goes up to 480.";
constexpr char kShowFpsTitleHelp[] =
    "Shows the new game frames a second in the window title: God of War: Sons of Sparta | FPS: 60.00";
constexpr char kShowResolutionTitleHelp[] =
    "Shows the game's render resolution in the window title: God of War: Sons of Sparta | 1920x1080";
constexpr char kAllowOverlayProgramsHelp[] =
    "For programs that draw over games (recording, chat, store and performance overlays). On, PLAY starts the game as a "
    "separate program from this launcher, so they can attach to it cleanly. Off starts the game the usual way.";

trg::Theme LauncherTheme() {
    trg::Theme theme = trg::Theme::Midnight().WithAccent(kAccent).WithAction(
        kAccent, Hex(palette::kActionEdge), Hex(palette::kActionLink));
    theme.bg = Hex(palette::kBackground);
    theme.panel = Hex(palette::kPanel);
    theme.frame = Hex(palette::kFrame);
    theme.frame_hot = Hex(palette::kFrameHot);
    theme.frame_active = Hex(palette::kFrameActive);
    theme.popup = Hex(palette::kPopup);
    theme.popup.w = 0.99f;
    theme.border_row = Hex(palette::kRowBorder);
    theme.border_panel = Hex(palette::kPanelBorder);
    theme.text = Hex(palette::kText);
    theme.dim = Hex(palette::kDim);
    theme.accent_hot = Hex(palette::kAccentHot);
    theme.on_accent = Hex(palette::kOnAction);
    theme.action_hot = Hex(palette::kAccentHot);
    theme.action_active = Hex(palette::kActionPressed);
    theme.on_action = Hex(palette::kOnAction);
    // Warnings stay red-orange so they are never mistaken for the accent.
    theme.warn = Hex(palette::kWarning);
    theme.warn_dot = Hex(palette::kWarningDot);
    theme.action_edge_width = palette::kActionEdgeWidth;
    return theme;
}

trg::HeaderPainter LauncherHeader(std::function<ImTextureID(int, int)> art, float art_aspect) {
    const trg::HeaderPainter gradient = trg::headers::Gradient(
        Col32(palette::kHeaderEdge), Col32(palette::kHeaderGlow), Col32(palette::kHeaderMid),
        Col32(palette::kHeaderBottom));
    return [gradient, art = std::move(art), art_aspect](const trg::HeaderContext& c) {
        gradient(c);
        if (!art) {
            return;
        }
        const HeaderArtRect rect = PlaceHeaderArt(c.min.y, c.max.x, c.max.y, art_aspect);
        const float framebuffer = std::max(ImGui::GetIO().DisplayFramebufferScale.x, 1.0f);
        const ImTextureID texture = art(static_cast<int>((rect.max_x - rect.min_x) * framebuffer + 0.5f),
                                        static_cast<int>((rect.max_y - rect.min_y) * framebuffer + 0.5f));
        if (texture == ImTextureID{}) {
            return;
        }
        for (const HeaderArtStrip& strip : SplitHeaderArt(rect)) {
            c.draw->AddImage(ImTextureRef(texture), ImVec2(strip.min_x, rect.min_y), ImVec2(strip.max_x, rect.max_y),
                             ImVec2(strip.min_u, 0.0f), ImVec2(strip.max_u, 1.0f));
        }
    };
}

__attribute__((format(printf, 1, 2))) void Log(const char* format, ...) {
    std::printf("Launcher: ");
    va_list args;
    va_start(args, format);
    std::vprintf(format, args);
    va_end(args);
    std::printf("\n");
}

bool LoadLauncherImage(const char* file, DcpPng::Image& image) {
    const char* base = SDL_GetBasePath();
    if (!base) {
        return false;
    }
    const std::filesystem::path path = PathFromUtf8(base) / "assets" / "launcher" / file;
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    const std::vector<unsigned char> encoded((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (!DcpPng::DecodeRgba(encoded.data(), encoded.size(), image)) {
        Log("launcher image could not be decoded: %s", Utf8(path).c_str());
        return false;
    }
    return true;
}

ImTextureID LoadSponsorIcon(LauncherHost& host) {
    DcpPng::Image image;
    if (!LoadLauncherImage("sponsor-heart.png", image)) {
        return ImTextureID{};
    }
    // Transparent texels are white too, so linear filtering does not darken the heart's edge.
    for (size_t i = 0; i + 3 < image.rgba.size(); i += 4) {
        if (image.rgba[i + 3] == 0) {
            image.rgba[i] = image.rgba[i + 1] = image.rgba[i + 2] = 255;
        }
    }
    return host.CreateTexture(image.rgba.data(), image.width, image.height);
}

const char* StatusTitle(GameFileState state) {
    switch (state) {
    case GameFileState::kValid: return Tr("Ready to play");
    case GameFileState::kMissing: return Tr("Game files needed");
    case GameFileState::kDifferentVersion: return Tr("Different version of Sons of Sparta");
    case GameFileState::kReadError: return Tr("Could not read the game files");
    case GameFileState::kIncompatibleContent: return Tr("Incompatible game files");
    }
    return "";
}

std::string StatusDetail(GameFileState state) {
    switch (state) {
    case GameFileState::kValid: return "";
    case GameFileState::kMissing: return Tr("Install the game from your own .pkg file.");
    case GameFileState::kDifferentVersion: return Tr("Install a supported build from your own .pkg file.");
    case GameFileState::kReadError: return Tr("Check that the game folder can be read, then install again.");
    case GameFileState::kIncompatibleContent: return Tr("Install a supported build from your own .pkg file.");
    }
    return "";
}

GameCheck CheckAndLog(const GamePaths& paths) {
    const GameCheck check = CheckGameFiles(paths);
    Log("game files in %s: %s%s%s%s", Utf8(paths.app0).c_str(), StateName(check.state), check.detail.empty() ? "" : " (",
        check.detail.c_str(), check.detail.empty() ? "" : ")");
    if (check.build) {
        Log("build %s (%s)", check.build->label, check.build->content_id);
    }
    if (!check.eboot_sha256.empty()) {
        Log("eboot.bin SHA-256 %s", check.eboot_sha256.c_str());
    }
    return check;
}

std::filesystem::path SettingsFile(const SosLauncherConfig& config) {
    if (config.settings_file && *config.settings_file) {
        return PathFromUtf8(config.settings_file);
    }
    return SettingsPath(PathFromUtf8(config.user_dir ? config.user_dir : "user"));
}

bool SeparateGameProcess(const SosLauncherConfig& config, const LauncherSettings& settings) {
    return config.game_process && SeparateGameProcessWanted(settings.GetBool(kAllowOverlayProgramsKey, false));
}

// The saved settings are final here: the game process reads them from the same file.
bool StartGameProcess(const SosLauncherConfig& config, std::string& error) {
    Log("starting overlay-compatible game process");
    const std::vector<std::string> arguments =
        GameProcessArguments(trg::update::CurrentProcessArguments(), config.log_file ? config.log_file : "");
    if (!CreateGameProcess(trg::update::CurrentExecutablePath(), arguments, error)) {
        Log("could not start the game process: %s", error.c_str());
        return false;
    }
    return true;
}

enum class Outcome { kRunning, kPlay, kQuit };

class LauncherApp {
public:
    LauncherApp(const SosLauncherConfig& config, LauncherSettings& settings, GamePaths paths, GameCheck check)
        : config_(config), settings_(settings), paths_(std::move(paths)), files_(check.state), build_(check.build) {
        RefreshInstalledUpdates();
    }

    bool game_process_started() const { return game_process_started_; }

    // Runs the launcher window until Play or Quit. False when no window could be opened.
    bool Run(Outcome& outcome) {
        HostOptions options;
        const std::string instance = sos::InstanceSuffix();
        options.title = instance.empty() ? std::string(kGameTitle) : std::string(kPortTitle) + instance;
        const WindowPlacement saved = ReadPlacement(settings_);
        if (PlacementIsSet(saved)) {
            options.restore = saved;
        }
        sos_startup_phase("launcher opening");
        if (!host_.Open(options)) {
            return false;
        }
        auto step = std::chrono::steady_clock::now();
        std::string step_times;
        const auto timed = [&](const char* name) {
            const auto now = std::chrono::steady_clock::now();
            step_times += std::string(" ") + name + "_ms=" +
                          std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now - step).count());
            step = now;
        };
        displays_ = ListDisplays();
        timed("displays");
        if (!FinishInterruptedRemovals(RootsOf(paths_))) {
            Log("an interrupted update removal could not be finished yet");
        }
        RefreshInstalledUpdates();
        placement_ = PlacementTracker(host_.Restored());
        timed("install_files");
        fonts_ = trg::LoadSystemFonts(trg::layout::kTextBody);
        timed("fonts");
        sponsor_icon_ = LoadSponsorIcon(host_);
        if (LoadLauncherImage("header-art.png", header_art_image_)) {
            header_art_aspect_ = float(header_art_image_.width) / float(header_art_image_.height);
        }
        timed("art");
        trophy_page_ = std::make_unique<TrophyPage>(host_, UserDir());
        timed("trophy_page");
        std::vector<std::filesystem::path> install_folders;
        if (!InstallDir().empty()) install_folders.push_back(InstallDir());
        if (!paths_.app0.empty()) install_folders.push_back(paths_.app0);
        online_page_ = std::make_unique<OnlinePage>(UserDir());
        timed("online_page");
        leaderboard_page_ = std::make_unique<LeaderboardPage>(UserDir(), LeaderboardHooks{
            [this]() -> OnlineClient* { return online_page_ ? online_page_->client() : nullptr; },
            [this] {
                if (!ConfirmLeaderboards(settings_)) std::printf("Leaderboards: could not save the confirmation\n");
            },
            [this] { GoToPage(PageId::kOnline); },
            [this] { GoToPage(PageId::kTrophies); },
            [this] {
                settings_.SetBool(kLeaderboardParticipationKey, true);
                if (!PersistOnlineChoices(settings_)) std::printf("Leaderboards: could not save participation\n");
            },
            [this] { return files_ == GameFileState::kValid ? paths_.app0 : std::filesystem::path(); },
            [this](const FileIconAsset& icon, int pixels) { return FileIconTexture(icon, pixels); },
        });
        SetIntegrityIconSource([this](const FileIconAsset& icon, int pixels) { return FileIconTexture(icon, pixels); });
        bug_report_page_ = std::make_unique<BugReportPage>(BugReportPage::Places{
            config_.logs_dir ? PathFromUtf8(config_.logs_dir) : std::filesystem::path(),
            config_.log_file ? PathFromUtf8(config_.log_file) : std::filesystem::path(),
            UserDir(),
            std::move(install_folders),
        });
        timed("leaderboard_and_report_pages");
        os_text_ = OperatingSystemText();
        timed("os_text");
        int locale_count = 0;
        SDL_Locale** locales = SDL_GetPreferredLocales(&locale_count);
        if (locales && locale_count > 0) {
            SetUiLocale(locales[0]->language, locales[0]->country ? locales[0]->country : "");
        }
        SDL_free(locales);
        SetExtraTranslation(&trophies::notice::PortugueseText);
        trg::SetTranslator(&TranslateLauncherText);
        timed("locale");
        launcher_ = std::make_unique<trg::Launcher>(MakeConfig());
        timed("launcher_config");
        if (!sos_recomplauncher_managed()) {
            timed("recomplauncher_check");
            trg::update::UpdateConfig update_config = MakeUpdateConfig(InstallDir());
            timed("updater_config");
            updater_ = std::make_unique<trg::update::UpdateController>(std::move(update_config));
            timed("updater_create");
            updater_->StartCheck();
            timed("updater_start");
        }
        Log("pages prepared:%s", step_times.c_str());

        probe_enabled_ = config_.check_graphics != nullptr;
        if (probe_enabled_ && ProbeInterrupted(UserDir() / kGpuProbeMarker)) {
            std::error_code marker_error;
            std::filesystem::remove(UserDir() / kGpuProbeMarker, marker_error);
            cards_.SkipAutoProbe();
            Log("graphics card detection skipped: the last one did not finish (%s); PLAY checks again", kGpuProbeMarker);
        }
        outcome = Outcome::kRunning;
        host_.Reach(StartupStage::kPagesReady);
        host_.BeginFrame();
        outcome = Frame();
        host_.EndFrame(LauncherTheme().bg);
        host_.Show();
        Log("shown");
        sos_startup_phase("launcher running");

        const double shown_at = ImGui::GetTime();
        int frames_shown = 0;
        while (outcome == Outcome::kRunning) {
            if (!host_.WaitForFrame()) {
                outcome = Outcome::kQuit;
                break;
            }
            host_.BeginFrame();
            outcome = Frame();
            host_.EndFrame(LauncherTheme().bg);
            if (outcome == Outcome::kRunning && !play_.starting()) {
                PumpGraphicsProbe(++frames_shown, ImGui::GetTime() - shown_at);
            }
        }
        if (probe_task_.Shutdown()) {
            std::error_code marker_error;
            std::filesystem::remove(UserDir() / kGpuProbeMarker, marker_error);
            Log("graphics probe cancelled: the launcher is closing");
        }
        sos_startup_phase("launcher loop ended");
        if (outcome == Outcome::kPlay) sos_startup_milestone("launcher closing");
        if (!skip_finish_save_) {
            SavePlacement(placement_.Flush());
        }
        if (updater_) {
            updater_->Cancel();
            if (updater_->Busy()) {
                // Do not join a network call on the UI thread when the launcher leaves.
                updater_.release();
            }
        }
        launcher_.reset();
        SetIntegrityIconSource({});
        leaderboard_page_.reset();
        online_page_.reset();
        trophy_page_.reset();
        sos_startup_phase("launcher renderer teardown");
        host_.Close();
        sos_startup_stage_result("launcher host closed", true, "%s", "window, renderer and SDL released");
        Log(outcome == Outcome::kPlay ? "closed, starting the game" : "closed");
        return true;
    }

private:
    Outcome Frame() {
        TrackPlacement();
        PollInstall();
        PollUpdate();
        NormalizeGraphicsCard();
        NormalizeGraphicsSettings();
        if (online_page_) {
            online_page_->Tick(settings_, OnlineBuildKey(), ImGui::GetTime());
            if (leaderboard_page_) leaderboard_page_->Tick(settings_, ImGui::GetTime());
            KeepCheatsOffOnline();
            std::string pending_join;
            if (online_page_->TakePlayRequest(&pending_join) && !play_.starting()) {
                if (online_page_->PlayNeedsTest(settings_)) {
                    online_page_->PointToConnectionTest();
                    launcher_->SetStatus(Tr("Run the Connection test, then press PLAY to join the invitation."), 10.0);
                } else {
                    launcher_->SetStatus(Tr("Starting the game to join the invitation..."), 6.0);
                    RequestPlay();
                }
            }
        }
        if (play_.starting() && ImGui::GetTime() - play_started_ >= kPlayFeedbackSeconds) {
            if (!SeparateGameProcess(config_, settings_)) {
                ApplyOnlineEnvironment(EffectiveOnlineConfig(settings_));
                return Outcome::kPlay;
            }
            SavePlacement(placement_.Flush());
            std::string error;
            ApplyOnlineEnvironment(EffectiveOnlineConfig(settings_));
            if (StartGameProcess(config_, error)) {
                skip_finish_save_ = true;
                game_process_started_ = true;
                sos_startup_event("Runtime handoff: separate game process created");
                return Outcome::kPlay;
            }
            ClearOnlineEnvironment();
            sos_startup_event("PLAY failed: the game process could not be started");
            sos_startup_phase("launcher running");
            play_.Cancel();
            launcher_->SetStatus(Tr("Could not start the game. ") + TrValue(error), 10.0);
        }
        ImGuiIO& io = ImGui::GetIO();
        if (play_.starting()) {
            io.ClearInputKeys();
            io.ClearInputMouse();
        }
        ImGui::BeginDisabled(play_.starting());
        const trg::Result result = launcher_->Frame();
        ImGui::EndDisabled();
        if (updater_ && result == trg::Result::kNone && !play_.starting()) {
            if (HandleUpdateAction(
                    trg::update::DrawUpdateBanner(updater_->snapshot(), launcher_->config().theme, fonts_))) {
                return Outcome::kQuit;
            }
        }
        if (const std::optional<std::filesystem::path> picked = browser_.Draw(fonts_.regular, fonts_.size, LauncherTheme())) {
            StartInstall(Utf8(*picked), browsing_for_);
        }
        if (play_.starting()) {
            DrawStartingMessage();
        }
        problem_.Draw(fonts_, LauncherTheme());
        switch (result) {
        case trg::Result::kPlay:
            RequestPlay();
            break;
        case trg::Result::kQuit:
            if (!play_.starting() && LauncherEscape().QuitAllowed()) {
                return Outcome::kQuit;
            }
            break;
        case trg::Result::kNone:
            break;
        }
        if (online_page_ && online_page_->TakePlayRequest(nullptr) && !play_.starting()) {
            RequestPlay();
        }
        return Outcome::kRunning;
    }

    std::string OnlineBuildKey() const {
        return build_ ? std::string(build_->title_id) + "-" + build_->version : std::string();
    }

    std::filesystem::path InstallDir() const {
        const std::filesystem::path executable = trg::update::CurrentExecutablePath();
        return executable.has_parent_path() ? executable.parent_path() : std::filesystem::current_path();
    }

    void PollUpdate() {
        if (updater_) {
            updater_->Poll();
        }
    }

    bool HandleUpdateAction(trg::update::UpdateUiAction action) {
        switch (action) {
        case trg::update::UpdateUiAction::kDownload:
            updater_->StartDownload();
            break;
        case trg::update::UpdateUiAction::kRetry:
            if (updater_->RetryNeedsInstall()) {
                if (install_.running()) {
                    launcher_->SetStatus("Wait for the current install to finish.", 5.0);
                    break;
                }
                if (!launcher_->Save()) {
                    break;
                }
                SavePlacement(placement_.Flush());
                if (updater_->Retry()) {
                    skip_finish_save_ = true;
                    return true;
                }
            } else {
                updater_->Retry();
            }
            break;
        case trg::update::UpdateUiAction::kRestart:
            if (install_.running()) {
                launcher_->SetStatus("Wait for the current install to finish.", 5.0);
                break;
            }
            if (!launcher_->Save()) {
                break;
            }
            SavePlacement(placement_.Flush());
            if (updater_->BeginInstall()) {
                skip_finish_save_ = true;
                return true;
            }
            break;
        case trg::update::UpdateUiAction::kNone:
            break;
        }
        return false;
    }

    void NotePlayAvailability(const std::string& refusal) {
        if (refusal == play_refusal_) {
            return;
        }
        play_refusal_ = refusal;
        if (refusal.empty()) {
            Log("PLAY available");
        } else {
            Log("PLAY unavailable: %s", refusal.c_str());
        }
    }

    // PLAY saves the settings once here, then starts the transition. A failed save keeps the launcher open. Each step
    // logs a flushed "Stage:" line with its result, so a session that ends here still names the step.
    void RequestPlay() {
        if (play_.starting()) {
            Log("PLAY pressed again while the game is starting (ignored)");
            return;
        }
        // Only a usable answer passes, whatever the files say, so the preflight below never loads the driver.
        if (probe_enabled_) {
            if (cards_.play_waiting()) return;
            if (cards_.CheckForPlay() == GraphicsCards::Play::kWait) {
                launcher_->SetStatus(Tr("Checking the graphics card..."), kProbeTimeoutNs / 1e9);
                Log("PLAY waits for the graphics probe");
                StartGraphicsProbe();
                return;
            }
        }
        sos_startup_play();
        sos_startup_event("PLAY requested input=%s", InputKindName(host_.LastInput()));
        sos_startup_phase(kPlayRecheckStage);
        Recheck();
        sos_startup_stage_result(kPlayRecheckStage, files_ == GameFileState::kValid, "%s", StateName(files_));
        if (files_ == GameFileState::kValid) {
            sos_startup_phase(kPlayGraphicsStage);
            const bool usable = GraphicsUsable();
            sos_startup_stage_result(kPlayGraphicsStage, usable, "%s",
                                     usable ? "Vulkan usable" : "this system cannot run the game");
            if (!usable) {
                sos_startup_event("PLAY blocked: graphics preflight failed");
                sos_startup_phase("launcher running");
                return;
            }
        }
        sos_startup_phase(kPlaySaveStage);
        bool save_attempted = false;
        const PlayRequest request = play_.Request(install_.running(), files_ == GameFileState::kValid, [&] {
            save_attempted = true;
            return launcher_->Save();
        });
        if (save_attempted) {
            sos_startup_stage_result(kPlaySaveStage, request != PlayRequest::kSaveFailed, "%s",
                                     request == PlayRequest::kSaveFailed ? "the settings could not be written" : "saved");
        }
        switch (request) {
        case PlayRequest::kStarting:
            play_started_ = ImGui::GetTime();
            launcher_->SetStatus("", 0.0);
            Log("settings saved, starting the game");
            sos_startup_phase(kPlayStartingStage);
            return;
        case PlayRequest::kFilesNotReady:
            sos_startup_event("PLAY blocked: game files %s", StateName(files_));
            launcher_->SetStatus(std::string(StatusTitle(files_)) + Tr(". Install the game files first."), 6.0);
            break;
        case PlayRequest::kBusy:
            sos_startup_event("PLAY blocked: game file changes in progress");
            launcher_->SetStatus("Wait for the game file changes to finish.", 6.0);
            break;
        case PlayRequest::kSaveFailed:
            Log("could not save the settings");
            sos_startup_event("PLAY blocked: settings save failed");
            break;
        }
        sos_startup_phase("launcher running");
    }

    bool GraphicsUsable() {
        if (!config_.check_graphics) {
            return true;
        }
        char cause[320] = "", advice[320] = "";
        if (config_.check_graphics(cause, sizeof(cause), advice, sizeof(advice))) {
            return true;
        }
        problem_.Show(cause, advice);
        Log("this system cannot run the game, staying open");
        return false;
    }

    void RefreshInstalledUpdates() {
        has_installed_updates_ = build_ && !InstalledUpdatesOf(RootsOf(paths_), build_->title_id).empty();
    }

    void Recheck() {
        const GameCheck check = CheckAndLog(paths_);
        files_ = check.state;
        build_ = check.build;
        RefreshInstalledUpdates();
    }

    // A build without verified render resolution sites runs at its native 16:9 size.
    void NormalizeGraphicsSettings() {
        if (!RestrictedToNativeResolution(build_)) {
            return;
        }
        if (settings_.Get(kRenderResolutionKey, kNativeResolution) != kNativeResolution) {
            settings_.Set(kRenderResolutionKey, kNativeResolution);
        }
        if (settings_.Get(kAspectRatioKey, kDefaultAspectRatio) != kDefaultAspectRatio) {
            settings_.Set(kAspectRatioKey, kDefaultAspectRatio);
        }
    }

    void NormalizeGraphicsCard() {
        const std::string current = settings_.Get(kGraphicsCardKey);
        const int found = DcpGraphics::ResolveGpuByName(gpu_names_, current);
        if (found >= 0 && gpu_names_[found] != current) {
            settings_.Set(kGraphicsCardKey, gpu_names_[found]);
        }
    }

    void TrackPlacement() {
        const auto state = host_.State();
        if (!state) {
            return;
        }
        placement_.Observe(*state, host_.Fullscreen(), ImGui::GetTime());
        SavePlacement(placement_.TakeSettled(ImGui::GetTime()));
    }

    void SavePlacement(const std::optional<WindowPlacement>& placement) {
        if (placement && !settings_.SaveNow(PlacementValues(*placement))) {
            Log("could not save the launcher window placement");
        }
    }

    void DrawStartingMessage() {
        const char* text = Tr("Settings saved. Starting game...");
        ImGui::PushFont(fonts_.semibold, fonts_.size * 1.5f);
        const float size = ImGui::GetFontSize();
        const ImVec2 text_size = ImGui::CalcTextSize(text);
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        const ImVec2 pos(viewport->Pos.x + (viewport->Size.x - text_size.x) * 0.5f,
                         viewport->Pos.y + (viewport->Size.y - text_size.y) * 0.5f);
        ImGui::GetForegroundDrawList()->AddText(ImGui::GetFont(), size, pos, ImGui::GetColorU32(kAccent), text);
        ImGui::PopFont();
    }

    trg::LauncherConfig MakeConfig() {
        trg::LauncherConfig c;
        c.settings = &settings_;
        c.save_on_play = false;
        c.theme = LauncherTheme();
        c.hints = kLauncherHints;
        c.fonts = fonts_;
        c.branding.title = "GOD OF WAR: SONS OF SPARTA";
        c.branding.fade_into_page = false;
        c.branding.subtitle_color = kAccent;
        c.branding.subtitle_segments = {
            {"PC PORT   \xC2\xB7   ", ""},
            {"v" SOS_PORT_VERSION "   \xC2\xB7   ", ""},
            {"BY SAULOB", kAuthorUrl},
        };
        c.branding.background =
            LauncherHeader(header_art_image_.rgba.empty()
                               ? std::function<ImTextureID(int, int)>()
                               : [this](int width, int height) { return HeaderArtTexture(width, height); },
                           header_art_aspect_);
        c.sponsor = {"Sponsor on GitHub", kSponsorUrl, sponsor_icon_};
        c.note = "Play applies the changes. Save keeps them without starting.";
        for (const PageId page : kPageOrder) {
            c.pages.push_back(MakePage(page));
            c.pages.back().icon = [this, page](int pixels) { return PageIconTexture(page, pixels); };
        }
        // TRG asks every frame and refuses PLAY without a word in the log, so each change of the answer is logged.
        c.can_play = [this] {
            trg::PlayCheck check;
            if (install_.running()) {
                check = trg::PlayCheck{false, "Wait for the installation to finish.", 0};
            } else if (files_ != GameFileState::kValid) {
                check = trg::PlayCheck{false, "The game files are not ready: see the Play page.", 0};
            } else if (online_page_ && online_page_->PlayNeedsTest(settings_)) {
                if (play_attempts_.Pressed(ImGui::GetFrameCount())) online_page_->PointToConnectionTest();
                const auto online = std::find(std::begin(kPageOrder), std::end(kPageOrder), PageId::kOnline);
                check = trg::PlayCheck{false, kConnectionTestRequired, static_cast<int>(online - std::begin(kPageOrder))};
            }
            NotePlayAvailability(check.ok ? std::string() : check.reason);
            return check;
        };
        return c;
    }

    ImTextureID HeaderArtTexture(int width, int height) {
        if (width != header_art_width_ || height != header_art_height_) {
            header_art_width_ = width;
            header_art_height_ = height;
            host_.DestroyTexture(header_art_);
            const std::vector<uint8_t> rgba = ScaleArtRgba(header_art_image_.rgba.data(), header_art_image_.width,
                                                           header_art_image_.height, width, height);
            header_art_ = rgba.empty() ? ImTextureID{} : host_.CreateTexture(rgba.data(), width, height);
        }
        return header_art_;
    }

    ImTextureID PageIconTexture(PageId page, int pixels) {
        const auto [icon, is_new] = page_icons_.try_emplace({page, pixels});
        if (is_new) {
            const std::vector<uint8_t> rgba = RenderPageIcon(page, pixels);
            if (!rgba.empty()) {
                icon->second = host_.CreateTexture(rgba.data(), pixels, pixels);
            }
            if (icon->second == ImTextureID{}) {
                Log("sidebar icon unavailable: page %d at %d px", static_cast<int>(page), pixels);
            }
        }
        return icon->second;
    }

    ImTextureID FileIconTexture(const FileIconAsset& asset, int pixels) {
        const std::string key = std::string(asset.file) + (asset.shapes ? std::string("#") + asset.shapes : std::string());
        const auto [icon, is_new] = file_icons_.try_emplace({key, pixels});
        if (is_new) {
            const std::vector<uint8_t> rgba = RenderFileIcon(asset, pixels);
            if (!rgba.empty()) {
                icon->second = host_.CreateTexture(rgba.data(), pixels, pixels);
            }
        }
        return icon->second;
    }

    trg::Page MakePage(PageId page) {
        const std::string name(PageName(page));
        switch (page) {
        case PageId::kPlay:
            return {name, "Check the game files and start playing.", [this](trg::Ui& ui) { PagePlay(ui); },
                    [this] { return files_ != GameFileState::kValid; }, nullptr};
        case PageId::kDisplay:
            return {name, "Window, monitor, scaling and presentation.", [this](trg::Ui& ui) { PageDisplay(ui); },
                    nullptr, nullptr};
        case PageId::kGraphics:
            return {name, "Resolution, anti-aliasing and texture filtering.", [this](trg::Ui& ui) { PageGraphics(ui); },
                    nullptr, nullptr};
        case PageId::kGameplay:
            return {name, "Frame rate, readouts and startup options.", [this](trg::Ui& ui) { PageGameplay(ui); },
                    nullptr, nullptr};
        case PageId::kOnline:
            return {name, "Friends, invitations and the two-player Pit over the internet.",
                    [this](trg::Ui& ui) { if (online_page_) online_page_->Draw(ui); }, nullptr, nullptr};
        case PageId::kLeaderboards:
            return {name, "The Pit rankings, trophies, community statistics and your records.",
                    [this](trg::Ui& ui) { if (leaderboard_page_) leaderboard_page_->Draw(ui); }, nullptr, nullptr};
        case PageId::kCheats:
            return {name, "Optional gameplay modifiers, all Off by default.", [this](trg::Ui& ui) { PageCheats(ui); },
                    nullptr, nullptr};
        case PageId::kControls:
            return {name, "Controller and keyboard.", [this](trg::Ui& ui) { PageControls(ui); }, nullptr, nullptr};
        case PageId::kTrophies:
            return {name, "Your trophies on this PC.", [this](trg::Ui& ui) { PageTrophies(ui); }, nullptr, nullptr};
        case PageId::kBugReport:
            return {name, "Send a problem report with your game log and optional crash dump.",
                    [this](trg::Ui& ui) { PageBugReport(ui); }, nullptr, nullptr};
        case PageId::kAbout:
            return {name, "This port, and where your files and settings live.", [this](trg::Ui& ui) { PageAbout(ui); },
                    nullptr, nullptr};
        }
        return {};
    }

    void PagePlay(trg::Ui& ui) {
        const bool ready = files_ == GameFileState::kValid;
        const std::string title =
            ready && build_ ? std::string(StatusTitle(files_)) + " \xC2\xB7 " + BuildDisplayName(*build_) : StatusTitle(files_);
        const std::string detail = ready && build_ ? BuildMetadataText(*build_) : StatusDetail(files_);
        ui.StatusCard(ready ? trg::Status::kReady : trg::Status::kAttention, title.c_str(), detail.c_str());
        if (!install_failure_.empty()) {
            ui.Spacer(4);
            ImGui::PushStyleColor(ImGuiCol_Text, ui.theme().warn_dot);
            ImGui::TextUnformatted(Tr(install_failure_.c_str()));
            ImGui::PopStyleColor();
            ui.Help(install_failure_text_.c_str());
            ui.Spacer(4);
        }
        ui.Row("Game files");
        if (!ui.TaskProgress(install_)) {
            const bool clicked = ready ? ImGui::Button(Tr("Reinstall game..."), ImVec2(-FLT_MIN, 0))
                                       : ui.AccentButton("Install game...");
            if (clicked) {
                BrowseAndInstall(PackageKind::kBase);
            }
        }
        ui.EndRows();
        ui.Help(GameFilesHelp().c_str());
        if (ready) {
            ui.Row("Update", kUpdateHelp);
            ImGui::BeginDisabled(install_.running());
            if (ImGui::Button(Tr("Install update..."), ImVec2(-FLT_MIN, 0))) {
                BrowseAndInstall(PackageKind::kUpdate);
            }
            ImGui::EndDisabled();
            if (build_ && has_installed_updates_) {
                const std::string question = std::string(Tr("Remove installed updates?")) + "\n\n" +
                                             Tr("This removes installed game updates for ") + build_->title_id +
                                             Tr(" and returns the game to its base version.") + "\n" +
                                             Tr("The base game and save data will not be removed.");
                if (ui.ConfirmRow("Remove update", "Returns to the base game; saves are kept.", "Remove Update...",
                                  question.c_str(), "Remove Update")) {
                    RemoveUpdates();
                }
            }
            ui.EndRows();
        }
        ui.Toggle("Show this launcher", kShowLauncherHelp, kShowLauncherKey, true, "Off", "On");
        ui.EndRows();
    }

    // The desktop's chooser (Windows' own, zenity or kdialog) unless there is none or SOS_FILE_CHOOSER=builtin.
    static bool UseBuiltInChooser() {
#ifdef _WIN32
        return false;
#else
        const std::string_view preference = FileChooserPreference();
        if (preference != "") {
            return preference == "builtin";
        }
        return std::system("command -v zenity >/dev/null 2>&1 || command -v kdialog >/dev/null 2>&1") != 0;
#endif
    }

    void RemoveUpdates() {
        if (install_.running() || !build_) {
            return;
        }
        if (OtherProcessRunning(trg::update::CurrentExecutablePath())) {
            launcher_->SetStatus(Tr("Close the game before removing installed updates"), 6.0);
            return;
        }
        const std::string title_id = build_->title_id;
        const RemoveAllResult removed = RemoveInstalledUpdatesOf(RootsOf(paths_), title_id);
        Log("remove updates of %s: %zu removed, %zu failed%s%s", title_id.c_str(), removed.removed, removed.failed,
            removed.detail.empty() ? "" : ": ", removed.detail.c_str());
        paths_ = ActiveBuildPaths(RootsOf(paths_));
        Recheck();
        if (trophy_page_) {
            trophy_page_->Invalidate();
        }
        if (build_) {
            Log("active game build: %s (%s)", build_->label, BuildMetadataText(*build_).c_str());
        }
        launcher_->SetStatus(removed.ok() ? Tr("Installed updates removed")
                                          : Tr("Some installed updates could not be removed. Close anything using the "
                                               "game files and try again."),
                             removed.ok() ? 6.0 : 8.0);
    }

    void BrowseAndInstall(PackageKind kind) {
        if (install_.running() || browser_.active() || BuildPinned()) {
            return;
        }
        if (UseBuiltInChooser()) {
            browsing_for_ = kind;
            browser_.Open(paths_.app0.parent_path().parent_path().parent_path());
            return;
        }
        StartInstall(trg::BrowseForFile(Tr(kind == PackageKind::kUpdate ? kInstallUpdateTitle : kInstallTitle),
                                        {{Tr("PS4 packages (*.pkg)"), "*.pkg"}}),
                     kind);
    }

    // A test instance keeps its SOS_GAME_BUILD: installing or activating another build would move the active build
    // of every other instance.
    bool BuildPinned() const {
        const char* pinned = std::getenv(kPinnedBuildVariable);
        if (!pinned || !*pinned) {
            return false;
        }
        Log("game build pinned by %s=%s: package selection is off", kPinnedBuildVariable, pinned);
        return true;
    }

    void StartInstall(const std::string& picked, PackageKind kind) {
        if (picked.empty() || BuildPinned()) {
            return;
        }
        install_failure_.clear();
        install_failure_text_.clear();
        outcome_ = std::make_shared<InstallResult>();
        const bool started = install_.Start(
            "Checking the package...",
            [outcome = outcome_, source = PathFromUtf8(picked), roots = RootsOf(paths_),
             replace = files_ == GameFileState::kValid, kind](trg::Task& task) {
                InstallHooks hooks;
                hooks.replace_active = replace;
                hooks.expected = kind;
                hooks.phase = [&task](const char* text) {
                    task.SetLabel(text);
                    task.Progress(0, 0);
                };
                hooks.progress = [&task](uint64_t done, uint64_t total) {
                    task.Progress(static_cast<long long>(done), static_cast<long long>(total));
                    return !task.cancelled();
                };
                *outcome = InstallGame(source, roots, hooks);
                return outcome->ok() ? std::string() : std::string(DescribeInstall(*outcome).title);
            });
        if (started) {
            Log("%s from %s", kind == PackageKind::kUpdate ? "installing an update" : "installing the game", picked.c_str());
        }
    }

    // Runs every frame so a finished install is picked up whichever page is open.
    void PollInstall() {
        if (install_.Finish() == trg::Task::State::kIdle) {
            return;
        }
        const std::shared_ptr<InstallResult> outcome = std::move(outcome_);
        if (!outcome) {
            return;
        }
        const InstallMessage message = DescribeInstall(*outcome);
        if (!outcome->recognition.empty()) {
            Log("%s", outcome->recognition.c_str());
        }
        if (outcome->ok()) {
            if (outcome->status == InstallStatus::kUpToDate) {
                Log("game already up to date: %s", outcome->detail.c_str());
            } else {
                Log("game installed: %zu files (%zu linked), %llu bytes", outcome->files, outcome->linked,
                    static_cast<unsigned long long>(outcome->bytes));
                LogInstallPaths(*outcome);
            }
            paths_ = ActiveBuildPaths(RootsOf(paths_));
            Recheck();
            if (trophy_page_) {
                trophy_page_->Invalidate();
            }
            std::string status = std::string(message.title) + ". " + message.text;
            if (build_ && files_ == GameFileState::kValid) {
                Log("active game build: %s (%s)", build_->label, BuildMetadataText(*build_).c_str());
                status += std::string(" ") + Tr("Installed version: ") + BuildDisplayName(*build_) + ".";
            }
            launcher_->SetStatus(status, 6.0);
            return;
        }
        if (outcome->status == InstallStatus::kCancelled) {
            Log("game install cancelled");
            for (const std::string& leftover : outcome->leftovers) {
                Log("install staging left for the next attempt: %s", leftover.c_str());
            }
            launcher_->SetStatus(std::string(message.title) + ". " + message.text, 6.0);
            return;
        }
        for (const std::string& line : outcome->diagnostics) {
            std::printf("%s\n", line.c_str());
        }
        Log("game install failed: %s (%s)", message.title.c_str(), outcome->detail.c_str());
        LogInstallFailure(*outcome);
        install_failure_ = message.title;
        install_failure_text_ = message.text;
        launcher_->SetStatus(Tr("Install failed: ") + install_failure_, 8.0);
    }

    // session_outcome.h reads these lines.
    static void LogInstallFailure(const InstallResult& outcome) {
        std::string step = outcome.stage;
        while (!step.empty() && step.back() == '.') {
            step.pop_back();
        }
        std::string progress = "unknown";
        if (outcome.stage_total > 0) {
            progress = std::to_string(outcome.stage_done * 100 / outcome.stage_total) + "% (" +
                       std::to_string(outcome.stage_done) + "/" + std::to_string(outcome.stage_total) + " bytes)";
        }
        Log("install failure: status=%s stage=%s progress=%s", InstallStatusKey(outcome.status),
            step.empty() ? "-" : step.c_str(), progress.c_str());
        if (outcome.fs_error.failed()) {
            Log("install filesystem error: %s", outcome.fs_error.Describe().c_str());
        }
        LogInstallPaths(outcome);
        for (const std::string& leftover : outcome.leftovers) {
            Log("install staging left for the next attempt: %s", leftover.c_str());
        }
    }

    static void LogInstallPaths(const InstallResult& outcome) {
        if (outcome.paths.target > 0) {
            Log("install paths: target_length=%zu staging_length=%zu longest_final=%zu longest_staging=%zu "
                "max_path=%zu long_paths=%s longest_file=%s",
                outcome.paths.target, outcome.paths.staging, outcome.paths.longest_final, outcome.paths.longest_staging,
                installfs::kMaxPath - 1, outcome.paths.long_paths ? "on" : "off", outcome.paths.longest_relative.c_str());
        }
    }

    const SosAspectRatio& SavedAspectRatio() const {
        return sos_aspect_ratios[sos_aspect_index(settings_.Get(kAspectRatioKey, kDefaultAspectRatio).c_str())];
    }

    const Display* SelectedDisplay() const { return DisplayForSetting(displays_, settings_.GetInt(kMonitorKey, 1)); }

    void PageDisplay(trg::Ui& ui) {
        const std::string window_mode_key = KeyDisplayName(SavedKey(settings_, SOS_KEY_HOTKEY_WINDOW_MODE));
        const std::string display_help = std::string("Borderless Fullscreen fills the monitor. ") + window_mode_key +
                                         " switches while playing.";
        ui.Choice("Display mode", display_help.c_str(), kDisplayModeKey, "windowed",
                  {{"windowed", "Windowed"}, {"borderless", "Borderless Fullscreen"}}, 2);
        ui.Row("Window size", kWindowSizeHelp);
        WindowSizeCombo();
        ui.Row("Monitor", kMonitorHelp);
        MonitorCombo();
        if (!RestrictedToNativeResolution(build_)) {
            const SosAspectRatio& previous_aspect = SavedAspectRatio();
            std::vector<trg::Option> aspects;
            for (const SosAspectRatio& aspect : sos_aspect_ratios) {
                aspects.push_back({aspect.key, aspect.name});
            }
            ui.Combo("Aspect Ratio", kAspectRatioHelp, kAspectRatioKey, kDefaultAspectRatio, aspects);
            if (&SavedAspectRatio() != &previous_aspect) {
                const int height = settings_.GetInt(kWindowHeightKey, kDefaultWindowHeight);
                settings_.SetInt(kWindowWidthKey, WindowSizeOf(height, SavedAspectRatio()).width);
            }
        }
        ui.Row("Graphics card", kGraphicsCardHelp);
        GraphicsCardCombo();
        ui.Toggle("VSync", kVSyncHelp, kVSyncKey, true, "Off", "On");
        std::vector<trg::Option> presentations;
        for (const PresentationChoice& choice : kPresentationChoices) {
            presentations.push_back({std::string(choice.key), std::string(choice.name)});
        }
        ui.Choice("Presentation", kPresentationHelp, kPresentationKey, kDefaultPresentation, presentations, 2);
        ui.Heading("Scaling and sharpening");
        ui.Toggle("Upscaling", kUpscaleHelp, kUpscaleKey, false, "Off", "FSR 1");
        ui.Toggle("Sharpening", kSharpenHelp, kSharpenKey, true, "Off", "On");
        ImGui::BeginDisabled(!settings_.GetBool(kSharpenKey, true));
        ui.SliderInt("Sharpening strength", "How strong the sharpening is.", kSharpenStrengthKey, 75, 0, 100, "%d%%", 5);
        ImGui::EndDisabled();
        ui.EndRows();
    }

    void WindowSizeCombo() {
        int width = settings_.GetInt(kWindowWidthKey, kDefaultWindowWidth);
        int height = settings_.GetInt(kWindowHeightKey, kDefaultWindowHeight);
        if (width <= 0 || height <= 0) {
            width = kDefaultWindowWidth;
            height = kDefaultWindowHeight;
        }
        const WindowSize current{width, height};
        const Display* display = SelectedDisplay();
        if (ImGui::BeginCombo("##window_size", WindowSizeLabel(current).c_str())) {
            for (const WindowSize size : WindowSizesFor(SavedAspectRatio())) {
                const bool selected = size == current;
                if (!selected && display && !WindowSizeFits(size, *display)) {
                    continue;
                }
                if (ImGui::Selectable(WindowSizeLabel(size).c_str(), selected) && !selected) {
                    settings_.SetInt(kWindowWidthKey, size.width);
                    settings_.SetInt(kWindowHeightKey, size.height);
                }
            }
            ImGui::EndCombo();
        }
    }

    void StartGraphicsProbe() {
        if (!cards_.Begin()) return;
        probe_started_ = std::chrono::steady_clock::now();
        const uint64_t run = ++probe_runs_;
        Log("graphics probe started run=%llu (separate process)", static_cast<unsigned long long>(run));
        const std::filesystem::path marker = UserDir() / kGpuProbeMarker;
        if (!probe_task_.Start([marker, run](const std::atomic<bool>& cancel) {
                return ProbeWithMarker(marker, cancel,
                                       [run](const std::atomic<bool>& stop) { return ProbeInChildProcess(run, stop); });
            })) {
            cards_.Accept(Unanswered(ProbeEnd::kNotStarted));
        }
    }

    // Once per shown frame: nothing here waits for the probe.
    void PumpGraphicsProbe(int frames_shown, double seconds_shown) {
        if (!probe_enabled_) return;
        cards_.FrameShown(frames_shown, seconds_shown);
        StartGraphicsProbe();
        if (std::optional<GpuProbeOutcome> outcome = probe_task_.Take()) {
            const gpu_probe::Answer& answer = outcome->answer;
            const auto total = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - probe_started_).count();
            Log("graphics probe %s usable=%d cards=%zu total_ms=%lld loader_ms=%d instance_ms=%d devices_ms=%d",
                ProbeEndName(outcome->end), outcome->available(), answer.names.size(), static_cast<long long>(total),
                answer.loader_ms, answer.instance_ms, answer.devices_ms);
            if (outcome->available()) {
                dcp_accept_vulkan_probe();
                gpu_names_ = DcpGraphics::GpuChoices(answer.names);
            }
            cards_.Accept(std::move(*outcome));
        }
        if (const auto play = cards_.TakePlayAnswer()) {
            launcher_->SetStatus("", 0.0);
            if (*play == GraphicsCards::Play::kReady) {
                RequestPlay();
            } else {
                sos_startup_event("PLAY blocked: graphics preflight failed");
                problem_.Show(cards_.last().answer.cause.c_str(), cards_.last().answer.advice.c_str());
            }
        }
    }

    void GraphicsCardCombo() {
        const std::string current = settings_.Get(kGraphicsCardKey);
        if (gpu_names_.empty()) {
            const std::string waiting = current.empty() ? std::string() : current + "  -  ";
            ImGui::TextUnformatted((waiting + Tr(GraphicsCardsText(cards_))).c_str());
            return;
        }
        if (ImGui::BeginCombo("##graphics_card", current.c_str())) {
            for (const std::string& name : gpu_names_) {
                if (ImGui::Selectable(name.c_str(), name == current) && name != current) {
                    settings_.Set(kGraphicsCardKey, name);
                }
            }
            ImGui::EndCombo();
        }
    }

    void MonitorCombo() {
        const int current = settings_.GetInt(kMonitorKey, 1);
        if (ImGui::BeginCombo("##monitor", MonitorLabel(current, displays_).c_str())) {
            for (int i = 1; i <= static_cast<int>(displays_.size()); ++i) {
                if (ImGui::Selectable(MonitorLabel(i, displays_).c_str(), i == current) && i != current) {
                    settings_.SetInt(kMonitorKey, i);
                }
            }
            ImGui::EndCombo();
        }
    }

    void PageGraphics(trg::Ui& ui) {
        if (!RestrictedToNativeResolution(build_)) {
            std::vector<trg::Option> options;
            for (const SosResolution& resolution : sos_resolutions) {
                options.push_back({resolution.key, ResolutionLabel(resolution)});
            }
            ui.Combo("Render resolution", kRenderResolutionHelp, kRenderResolutionKey, kNativeResolution, options);
        }
        ui.Toggle("Anti-aliasing", kAntiAliasingHelp, kAntiAliasingKey, false, "Off", "SMAA");
        ui.Combo("Texture filtering", kAnisotropyHelp, kAnisotropyKey, "0",
                 {{"0", "Game"}, {"2", "2x"}, {"4", "4x"}, {"8", "8x"}, {"16", "16x"}});
        ui.EndRows();
    }

    void PageGameplay(trg::Ui& ui) {
        std::vector<trg::Option> frame_rates;
        for (const int fps : {30, 60, 90, 120, 144, 165, 240, 0}) {
            frame_rates.push_back({std::to_string(fps), FrameRateLabel(fps)});
        }
        ui.Combo("Frame rate", kFrameRateHelp, kFrameRateKey, "60", frame_rates);
        ui.Toggle("Frame rate in title", kShowFpsTitleHelp, kShowFpsTitleKey, false, "Off", "On");
        ui.Toggle("Render resolution in title", kShowResolutionTitleHelp, kShowResolutionTitleKey, false, "Off", "On");
        ui.Toggle("Frame counter", kFrameCounterHelp, kShowFrameCounterKey, false, "Hidden", "Shown");
        if (build_ && build_->skip_intro) {
            ui.Toggle("Skip Intro", kSkipIntroHelp, kSkipIntroKey, false, "Off", "On");
        }
        ui.Toggle("Unlock Hermes Mode", kUnlockHermesModeHelp, kUnlockHermesModeKey, false, "Off", "On");
        ui.Toggle("Unlock The Pit Early", kUnlockThePitHelp, kUnlockThePitKey, false, "Off", "On");
        ui.Toggle(kSkipDialogueLabel, SkipDialogueHelp(settings_, PromptStyle()).c_str(), kSkipDialogueKey, false, "Off",
                  "On");
        ui.Toggle(kRevealFullMapLabel, kRevealFullMapHelp, kRevealFullMapKey, false, "Off", "On");
        if (kSeparateGameProcessAvailable) {
            ui.Toggle("Allow overlay programs", kAllowOverlayProgramsHelp, kAllowOverlayProgramsKey, false, "Off", "On");
        }
        ui.EndRows();
    }

    void CheatToggle(trg::Ui& ui, cheats::Toggle toggle) {
        const cheats::ToggleInfo& info = cheats::Info(toggle);
        ui.Toggle(info.label, info.help, info.key, false, "Off", "On");
    }

    void CheatChoice(trg::Ui& ui, cheats::Multiplier multiplier) {
        const cheats::MultiplierInfo& info = cheats::Info(multiplier);
        std::vector<trg::Option> options;
        for (const cheats::Choice& choice : info.choices) {
            options.push_back({choice.saved, choice.label});
        }
        ui.Combo(info.label, info.help, info.key, "1", options);
    }

    // The saved values are the defaults of the next game; the Cheats menu hotkey changes them for one session only.
    void PageCheats(trg::Ui& ui) {
        if (OnlinePlayRequested(settings_)) {
            ui.Help(cheats::kOnlineLockoutText);
            ui.EndRows();
            return;
        }
        const std::string menu_key = KeyDisplayName(SavedKey(settings_, SOS_KEY_HOTKEY_CHEATS_MENU));
        ui.Help(CheatsMenuHelp(Tr(cheats::kLauncherHelp), menu_key).c_str());
        const bool available = build_ && sos_cheat_build(BuildKey(*build_).c_str()) != nullptr;
        if (!available) {
            ui.Help(Tr("Cheats are not available for this game build."));
        }
        ImGui::BeginDisabled(!available);
        ui.Heading("PLAYER");
        CheatToggle(ui, cheats::Toggle::GodMode);
        CheatToggle(ui, cheats::Toggle::InfiniteSpirit);
        CheatToggle(ui, cheats::Toggle::InfiniteMagic);
        ui.Heading("COMBAT");
        CheatToggle(ui, cheats::Toggle::SuperArmor);
        CheatChoice(ui, cheats::Multiplier::Damage);
        ui.Heading("MOVEMENT");
        CheatChoice(ui, cheats::Multiplier::MovementSpeed);
        CheatChoice(ui, cheats::Multiplier::JumpHeight);
        CheatToggle(ui, cheats::Toggle::PassThroughGates);
        ImGui::EndDisabled();
        ui.Heading("ITEMS");
        ui.Help(CheatsMenuHelp(Tr(cheats::kActionsHelp), menu_key).c_str());
        ui.EndRows();
    }

    void KeepCheatsOffOnline() {
        if (OnlinePlayRequested(settings_) && TurnCheatsOff(settings_)) {
            Log("cheats turned off for Online Play");
        }
    }

    void PageControls(trg::Ui& ui) {
        if (build_ && sos_controller_prompts_supported(BuildKey(*build_).c_str())) {
            ui.Combo("Controller prompts", kControllerPromptsHelp, kControllerPromptsKey, kDefaultControllerPrompts,
                     {{kPromptsAutomatic, "Automatic (Default)"},
                      {kPromptsPlayStation, sos_prompt_style_label(SOS_PROMPTS_PLAYSTATION)},
                      {kPromptsXbox, sos_prompt_style_label(SOS_PROMPTS_XBOX)}});
        }
        ui.Info("Controller", "Automatic: PlayStation and Xbox controllers work without setup.");
        ui.Info("Keyboard", "Always on, together with the controller.");
        if (ui.ConfirmRow("Keyboard defaults",
                          "Puts the keyboard controls, the port hotkeys and the controller shortcuts back to their "
                          "defaults.",
                          "Reset to defaults", "Put every key back to its default?", "Reset")) {
            ResetKeys(settings_);
            ui.SetStatus("Keys reset to defaults.");
        }
        if (ui.Section("Keyboard controls", true)) {
            ui.Help("Click a key, then press the new one. Esc cancels. A key can be used for more than one control.");
            for (int action = 0; action < SOS_KEY_FIRST_HOTKEY; ++action) {
                KeyRow(ui, static_cast<SosKeyAction>(action));
            }
        }
        if (ui.Section("Port hotkeys", true)) {
            ui.Help(Tr(kPortHotkeysHelp));
            for (int action = SOS_KEY_FIRST_HOTKEY; action < SOS_KEY_COUNT; ++action) {
                KeyRow(ui, static_cast<SosKeyAction>(action));
                if (action == SOS_KEY_HOTKEY_SKIP_DIALOGUE) {
                    ControllerButtonRow(ui);
                }
            }
        }
        if (ui.Section(Tr(kControllerShortcutsLabel), true)) {
            OnlineChordRow(ui);
        }
    }

    void OnlineChordRow(trg::Ui& ui) {
        std::vector<trg::Option> chords;
        for (const SosPadChord& chord : sos_online_chords) {
            chords.push_back({chord.name, Tr(chord.label)});
        }
        const std::string before = sos_online_chords[SavedOnlineChord(settings_)].name;
        if (ui.Combo(Tr(kOnlineChordLabel), Tr(kOnlineChordHelp), SOS_ONLINE_CHORD_KEY, sos_online_chords[0].name, chords) &&
            OnlineChordUses(SavedOnlineChord(settings_), SavedSkipDialogueButton(settings_))) {
            char text[160];
            std::snprintf(text, sizeof(text), Tr(kChordTakenHelp), sos_online_chords[SavedOnlineChord(settings_)].label);
            settings_.Set(SOS_ONLINE_CHORD_KEY, before);
            ui.SetStatus(text);
        }
    }

    int PromptStyle() const {
        int style = SOS_PROMPTS_AUTOMATIC;
        sos_prompt_style_parse(settings_.Get(kControllerPromptsKey, kDefaultControllerPrompts).c_str(), &style);
        return style;
    }

    void KeyRow(trg::Ui& ui, SosKeyAction action) {
        const std::optional<ImGuiKey> key = ui.KeyBindRow(Tr(sos_key_actions[action].label), nullptr,
                                                          KeyDisplayName(SavedKey(settings_, action)));
        if (!key) {
            return;
        }
        if (const int scancode = ScancodeOf(*key)) {
            if (const char* used = PortHotkeyConflict(settings_, action, scancode)) {
                char text[160];
                std::snprintf(text, sizeof(text), Tr(kHotkeyTakenHelp), KeyDisplayName(scancode).c_str(), Tr(used));
                ui.SetStatus(text);
                return;
            }
            SetKey(settings_, action, scancode);
        } else {
            ui.SetStatus("That key cannot be used.");
        }
    }

    // Skip Dialogue's controller button: the next button pressed binds it; Back or a click on the row cancels.
    void ControllerButtonRow(trg::Ui& ui) {
        const int saved = SavedSkipDialogueButton(settings_);
        ui.Row(Tr(kSkipDialogueButtonLabel));
        if (pad_capture_.Active()) {
            // Not reachable by navigation: the next controller button must be captured, A included.
            ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
            const bool cancelled = ui.AccentButton(Tr(kPressButtonHelp), ImVec2(-FLT_MIN, 0));
            ImGui::PopItemFlag();
            const bool back = ImGui::IsKeyPressed(ImGuiKey_GamepadBack, false);
            const int button = pad_capture_.Step(HeldPadButtons(), PressedPadButtons(), ImGui::GetFrameCount(),
                                                 cancelled || LauncherEscape().Take() || back);
            if (button >= 0 && OnlineChordUses(SavedOnlineChord(settings_), button)) {
                char text[160];
                std::snprintf(text, sizeof(text), Tr(kButtonTakenHelp), sos_online_chords[SavedOnlineChord(settings_)].label);
                ui.SetStatus(text);
            } else if (button >= 0) {
                SetSkipDialogueButton(settings_, button);
            }
            return;
        }
        if (ImGui::Button(ControllerButtonDisplayName(saved, PromptStyle()).c_str(), ImVec2(-FLT_MIN, 0))) {
            pad_capture_.Begin(HeldPadButtons(), ImGui::GetFrameCount());
        }
    }

    void GoToPage(PageId page) {
        const auto at = std::find(std::begin(kPageOrder), std::end(kPageOrder), page);
        if (launcher_ && at != std::end(kPageOrder)) launcher_->GoToPage(static_cast<int>(at - std::begin(kPageOrder)));
    }

    std::filesystem::path UserDir() const { return PathFromUtf8(config_.user_dir ? config_.user_dir : "user"); }

    void PageTrophies(trg::Ui& ui) {
        trophy_page_->SetGame(files_ == GameFileState::kValid ? paths_.app0 : std::filesystem::path());
        trophy_page_->Draw(ui);
    }

    void PageBugReport(trg::Ui& ui) {
        const ReportFacts facts{
            SOS_PORT_VERSION,
            build_ ? BuildDisplayName(*build_) : InstalledGameName(files_, build_),
            build_ ? std::string(build_->version) : std::string(),
            build_ ? std::string(build_->title_id) : std::string(),
            os_text_,
        };
        bug_report_page_->Draw(ui, facts);
    }

    void PageAbout(trg::Ui& ui) {
        ui.SponsorCard(
            "This open source PC port is maintained and developed in my free time. If you enjoy the project and would "
            "like to support its continued development, you can sponsor my work on GitHub.",
            "Support is completely optional and helps support ongoing improvements and future projects.");
        const std::string about = "God of War: Sons of Sparta for PlayStation 4, running natively on this PC from your own "
                                  "Sons of Sparta package (" + SupportedBuildsText() + "). No game files are included.";
        ui.Paragraph(about.c_str());
        ui.Spacer(4);
        std::error_code ec;
        if (std::filesystem::is_directory(paths_.app0, ec)) {
            ui.FolderRow("Game files", "Where the prepared game is read from.", "Open game folder", Utf8(paths_.app0));
        }
        const std::filesystem::path user = UserDir();
        std::filesystem::create_directories(user, ec);
        ui.FolderRow("Saves and settings", "Settings, saves and caches.", "Open user folder", Utf8(user));
        if (ui.ButtonRow("Settings file", "Launcher choices stored as plain text.", "Show settings file") &&
            launcher_->Save()) {
            trg::OpenInFileManager(Utf8(std::filesystem::exists(settings_.file(), ec) ? settings_.file() : user));
        }
        if (ui.ConfirmRow("Reset settings", "Put the launcher and display settings back to their defaults.",
                          "Reset all settings", "Put every setting back to its default?", "Reset")) {
            settings_.ResetToDefaults();
            launcher_->SetStatus("Settings reset to defaults. Save or press Play to keep them.", 6.0);
            Log("settings reset to defaults (pending)");
        }
        ui.Heading("Diagnostics");
        ui.Toggle("Detailed logging", "Keeps logs for normal sessions. Crash diagnostics are always preserved.",
                  kDetailedLoggingKey, true);
        if (ui.ButtonRow("Logs folder", "Open the folder containing session and crash logs", "Open logs folder")) {
            OpenLogsFolder();
        }
#ifdef _WIN32
        const char* platform = "Windows x64";
#else
        const char* platform = "Linux x86-64 (experimental)";
#endif
        ui.InfoGrid({{"Port version", SOS_PORT_VERSION},
                     {"Game", InstalledGameName(files_, build_)},
                     {"Renderer", "Vulkan"},
                     {"Platform", platform}});
        char libraries[96];
        std::snprintf(libraries, sizeof(libraries), "SDL %d.%d.%d  \xC2\xB7  Dear ImGui %s  \xC2\xB7  TRG Launcher %s",
                      SDL_VERSIONNUM_MAJOR(SDL_GetVersion()), SDL_VERSIONNUM_MINOR(SDL_GetVersion()),
                      SDL_VERSIONNUM_MICRO(SDL_GetVersion()), IMGUI_VERSION, SOS_TRG_LAUNCHER_VERSION);
        ui.Info("Libraries", libraries);
        ui.Link(kPortRepository, kPortUrl);
    }

    void OpenLogsFolder() {
        if (!config_.logs_dir || !*config_.logs_dir) {
            Log("could not open the logs folder: no logs directory is configured");
            launcher_->SetStatus("Could not open the logs folder.", 6.0);
            return;
        }
        std::error_code ec;
        std::filesystem::path folder = PathFromUtf8(config_.logs_dir);
        std::filesystem::create_directories(folder, ec);
        if (!std::filesystem::is_directory(folder, ec)) {
            Log("could not create the logs folder %s: %s", Utf8(folder).c_str(), ec.message().c_str());
            const std::filesystem::path parent = folder.parent_path();
            ec.clear();
            if (parent.empty() || !std::filesystem::is_directory(parent, ec)) {
                launcher_->SetStatus("Could not open the logs folder.", 6.0);
                return;
            }
            folder = parent;
        }
        trg::OpenInFileManager(Utf8(folder));
    }

    const SosLauncherConfig& config_;
    LauncherSettings& settings_;
    GamePaths paths_;
    GameFileState files_;
    const GameBuild* build_ = nullptr;
    LauncherHost host_;
    ImTextureID sponsor_icon_{};
    DcpPng::Image header_art_image_;
    ImTextureID header_art_{};
    int header_art_width_ = 0;
    int header_art_height_ = 0;
    float header_art_aspect_ = kHeaderArtAspect;
    std::map<std::pair<PageId, int>, ImTextureID> page_icons_;
    std::map<std::pair<std::string, int>, ImTextureID> file_icons_;
    std::vector<Display> displays_;
    std::vector<std::string> gpu_names_;
    GraphicsCards cards_;
    GpuProbeTask probe_task_;
    std::chrono::steady_clock::time_point probe_started_{};
    uint64_t probe_runs_ = 0;
    bool probe_enabled_ = false;
    trg::Fonts fonts_;
    std::unique_ptr<trg::Launcher> launcher_;
    std::unique_ptr<trg::update::UpdateController> updater_;
    std::unique_ptr<TrophyPage> trophy_page_;
    std::unique_ptr<OnlinePage> online_page_;
    std::unique_ptr<LeaderboardPage> leaderboard_page_;
    std::unique_ptr<BugReportPage> bug_report_page_;
    std::string os_text_;
    PlayGate play_;
    PlayAttemptDetector play_attempts_;
    ProblemDialog problem_;
    PlacementTracker placement_;
    PadCapture pad_capture_;
    double play_started_ = 0.0;
    std::shared_ptr<InstallResult> outcome_;
    trg::Task install_;
    PackageBrowser browser_;
    PackageKind browsing_for_ = PackageKind::kBase;
    std::string install_failure_;
    std::string install_failure_text_;
    std::string play_refusal_;
    bool skip_finish_save_ = false;
    bool game_process_started_ = false;
    bool has_installed_updates_ = false;
};

SosLauncherResult ExplainInWindow(const char* topic, const char* cause, const char* advice) {
    LauncherHost host;
    HostOptions options;
    options.title = kPortTitle;
    options.width = 640;
    options.height = 300;
    options.min_width = 360;
    options.min_height = 220;
    if (!host.Open(options)) {
        std::fprintf(stderr, "%s: %s %s\n", topic, cause, advice);
        return SOS_LAUNCHER_BLOCKED;
    }
    const trg::Fonts fonts = trg::LoadSystemFonts(18.0f);
    const trg::Theme theme = LauncherTheme();
    ProblemDialog dialog;
    dialog.Show(cause, advice);
    host.BeginFrame();
    dialog.Draw(fonts, theme);
    host.EndFrame(theme.bg);
    host.Show();
    while (dialog.open() && host.WaitForFrame()) {
        host.BeginFrame();
        dialog.Draw(fonts, theme);
        host.EndFrame(theme.bg);
    }
    return SOS_LAUNCHER_BLOCKED;
}

// A small window with an indeterminate bar while `work` runs on another thread.
void RunWithPreparingWindow(const std::function<void()>& work) {
    std::atomic<bool> finished{false};
    std::thread worker([&] {
        work();
        finished = true;
    });
    {
        LauncherHost host;
        HostOptions options;
        options.title = kPortTitle;
        options.width = 560;
        options.height = 180;
        options.min_width = 360;
        options.min_height = 140;
        if (host.Open(options)) {
            const trg::Fonts fonts = trg::LoadSystemFonts(18.0f);
            const trg::Theme theme = LauncherTheme();
            const auto draw = [&] {
                const ImGuiViewport* viewport = ImGui::GetMainViewport();
                ImGui::SetNextWindowPos(viewport->Pos);
                ImGui::SetNextWindowSize(viewport->Size);
                constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                                    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
                ImGui::PushStyleColor(ImGuiCol_WindowBg, theme.bg);
                ImGui::PushStyleColor(ImGuiCol_Text, theme.text);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(fonts.size * 1.5f, fonts.size * 1.5f));
                ImGui::Begin("##preparing", nullptr, kFlags);
                ImGui::PushFont(fonts.bold ? fonts.bold : fonts.regular, fonts.size * 1.2f);
                ImGui::TextUnformatted(Tr("Preparing controller button icons"));
                ImGui::PopFont();
                ImGui::PushFont(fonts.regular, fonts.size);
                ImGui::TextUnformatted(Tr("This is a one-time setup."));
                ImGui::Dummy(ImVec2(0.0f, fonts.size));
                const ImVec2 from = ImGui::GetCursorScreenPos();
                const float width = ImGui::GetContentRegionAvail().x, height = fonts.size * 0.6f;
                ImDrawList* list = ImGui::GetWindowDrawList();
                list->AddRectFilled(from, ImVec2(from.x + width, from.y + height), ImGui::ColorConvertFloat4ToU32(theme.frame), height * 0.5f);
                const float span = width * 0.3f, travel = width - span;
                const float phase = static_cast<float>(ImGui::GetTime() * 0.8);
                const float lead = (phase - static_cast<float>(static_cast<int>(phase))) * 2.0f;
                const float offset = (lead < 1.0f ? lead : 2.0f - lead) * travel;
                list->AddRectFilled(ImVec2(from.x + offset, from.y), ImVec2(from.x + offset + span, from.y + height),
                                    ImGui::ColorConvertFloat4ToU32(theme.accent), height * 0.5f);
                ImGui::PopFont();
                ImGui::End();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor(2);
            };
            host.BeginFrame();
            draw();
            host.EndFrame(theme.bg);
            host.Show();
            // The window's own startup phases are done; the long part is the work it waits for.
            sos_startup_phase("controller icon preparation");
            bool open = true;
            while (!finished) {
                if (open && !host.WaitForFrame()) open = false;
                if (!open) {
                    SDL_Delay(30);
                    continue;
                }
                host.BeginFrame();
                draw();
                host.EndFrame(theme.bg);
            }
        }
    }
    // The window may have failed to open or closed early (its teardown set launcher phases): the work goes on.
    sos_startup_phase("controller icon preparation");
    worker.join();
}

// Play without the launcher on screen: the same checks, explained in a window of its own.
SosLauncherResult PlayOrExplain(const SosLauncherConfig& config, const LauncherSettings& settings) {
    char cause[320] = "", advice[320] = "";
    if (config.check_graphics && !config.check_graphics(cause, sizeof(cause), advice, sizeof(advice))) {
        return ExplainInWindow("System", cause, advice);
    }
    ApplyOnlineEnvironment(EffectiveOnlineConfig(settings));
    if (!SeparateGameProcess(config, settings)) {
        return SOS_LAUNCHER_PLAY;
    }
    std::string error;
    if (StartGameProcess(config, error)) {
        return SOS_LAUNCHER_GAME_STARTED;
    }
    ClearOnlineEnvironment();
    return ExplainInWindow("Launcher", "Could not start the game.", TrValue(error).c_str());
}

} // namespace
} // namespace sos

extern "C" void sos_prepare_controller_icons(const char* app0, const char* image_dir, const char* user_dir,
                                             int prompt_style, int build_supported, SosControllerIcons* icons) {
    using namespace sos;
    icons->assets[0] = icons->streamed[0] = icons->bundle[0] = icons->report[0] = '\0';
    if (prompt_style == SOS_PROMPTS_PLAYSTATION || !build_supported || !app0 || !image_dir || !user_dir) return;
    std::string report;
    IconPlan plan;
    try {
        const std::filesystem::path media = PathFromUtf8(app0) / "Media";
        const std::filesystem::path cache = ControllerIconCachePath(PathFromUtf8(image_dir), PathFromUtf8(user_dir));
        plan = PlanControllerIcons(media, cache);
        report = plan.note + "\n";
        if (plan.kind == IconPlanKind::kPrepare) {
            std::string work;
            RunWithPreparingWindow([&] {
                try {
                    plan = PrepareControllerIcons(media, cache, work);
                } catch (const std::exception& failure) {
                    plan = IconPlan{};
                    work += std::string("Failed: ") + failure.what() + "\n";
                }
            });
            report += work + plan.note + "\n";
        }
    } catch (const std::exception& failure) {
        plan = IconPlan{};
        report += std::string("the icons could not be prepared: ") + failure.what() + "; the game's own files are used\n";
    }
    if (plan.kind == IconPlanKind::kUsePrepared) {
        const std::string assets = Utf8(plan.files.assets), streamed = Utf8(plan.files.streamed), bundle = Utf8(plan.files.bundle);
        if (assets.size() < sizeof(icons->assets) && streamed.size() < sizeof(icons->streamed) && bundle.size() < sizeof(icons->bundle)) {
            std::snprintf(icons->assets, sizeof(icons->assets), "%s", assets.c_str());
            std::snprintf(icons->streamed, sizeof(icons->streamed), "%s", streamed.c_str());
            std::snprintf(icons->bundle, sizeof(icons->bundle), "%s", bundle.c_str());
        } else {
            report += "the prepared copies' paths are too long; the game's own files are used\n";
        }
    }
    std::snprintf(icons->report, sizeof(icons->report), "%s", report.c_str());
}

extern "C" int sos_gpu_probe_child(const char* token) { return dcp_gpu_probe_child(token); }
extern "C" int sos_check_vulkan(char* cause, size_t cause_size, char* advice, size_t advice_size) {
    return dcp_check_vulkan(cause, cause_size, advice, advice_size);
}

extern "C" SosLauncherResult sos_launcher_run(const SosLauncherConfig* config) {
    using namespace sos;
    const GamePaths paths{PathFromUtf8(config->app0 ? config->app0 : ""), PathFromUtf8(config->image_dir ? config->image_dir : "")};
    LauncherSettings settings(SettingsFile(*config));
    const GameCheck check = CheckAndLog(paths);
    const bool ready = check.state == GameFileState::kValid;
    const bool show_setting = settings.GetBool(kShowLauncherKey, true);
    const bool shift = ShiftHeldAtStart() || config->force_show != 0;
    const SosLauncherConfig effective = [&] {
        SosLauncherConfig copy = *config;
        if (!copy.check_graphics) {
            copy.check_graphics = sos_check_vulkan;
        }
        return copy;
    }();
    if (!LauncherWanted(ready, show_setting, shift, config->skip_once != 0)) {
        Log("skipped (show_launcher %s%s)", show_setting ? "on" : "off", config->skip_once ? ", skip requested" : "");
        return PlayOrExplain(effective, settings);
    }
    Log("settings file %s", Utf8(settings.file()).c_str());
    Log("opening: %s%s%s", ready ? "game ready" : "game files not ready", show_setting ? ", show_launcher on" : "",
        shift ? ", Shift held or --launcher" : "");

    LauncherApp app(effective, settings, paths, check);
    Outcome outcome = Outcome::kRunning;
    if (!app.Run(outcome)) {
        std::fprintf(stderr, "Launcher: could not open its window; %s\n", ready ? "starting the game" : "game files are not ready");
        return ready ? PlayOrExplain(effective, settings) : SOS_LAUNCHER_QUIT;
    }
    if (app.game_process_started()) {
        return SOS_LAUNCHER_GAME_STARTED;
    }
    return outcome == Outcome::kPlay ? SOS_LAUNCHER_PLAY : SOS_LAUNCHER_QUIT;
}
