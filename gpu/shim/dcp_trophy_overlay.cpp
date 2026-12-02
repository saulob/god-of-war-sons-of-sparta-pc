// SPDX-License-Identifier: GPL-2.0-or-later
#include "dcp_trophy_overlay.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

#include "dcp_png.h"
#include "dcp_settings.h"
#include "imgui.h"
#include "imgui_internal.h" // RegisterUserTexture
#include "trophies/trophy_notice_draw.h"
#include "trophies/trophy_notice_text.h"
#include "trophies/trophy_runtime.h"
#include "trophies/trophy_sound.h"

namespace DcpTrophyOverlay {

namespace {

namespace notice = sos::trophies::notice;

constexpr int kMaxIconSide = 1024;

// Present thread only.
notice::Queue queue;
notice::Notice current;
notice::Frame frame;
bool has_current = false;
uint64_t serial = 0;
DcpPng::Image pending_icon;
bool icon_pending = false;
ImTextureData* icon = nullptr;
std::vector<ImTextureData*> retired;

struct CardKey {
    uint64_t serial = 0;
    notice::Rect area;
    int position = -1, size = 0;
    std::vector<notice::Rect> avoid;

    static bool Same(const notice::Rect& a, const notice::Rect& b) {
        return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1;
    }
    bool operator==(const CardKey& o) const {
        if (serial != o.serial || !Same(area, o.area) || position != o.position || size != o.size ||
            avoid.size() != o.avoid.size()) {
            return false;
        }
        for (size_t i = 0; i < avoid.size(); ++i) {
            if (!Same(avoid[i], o.avoid[i])) {
                return false;
            }
        }
        return true;
    }
};
CardKey card_key;
notice::Card card;

std::atomic<bool> visible{false};
void (*chime_output)(float) = nullptr;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Lives as long as the process, like the game's own audio streams: no SDL call may run from a static destructor.
notice::SoundPlayer& Player() {
    static notice::SoundPlayer* player = [] {
        auto* created = new notice::SoundPlayer(false);
        const std::string folder = DcpSettings::UserFolder();
        created->SetCustomFile((folder.empty() ? std::string() : folder + "/") + notice::kCustomSoundFile);
        return created;
    }();
    return *player;
}

bool PortugueseUi() {
    static const bool portuguese = [] {
        int count = 0;
        SDL_Locale** locales = SDL_GetPreferredLocales(&count);
        const bool match = locales && count > 0 && locales[0]->language && std::string(locales[0]->language) == "pt" &&
                           locales[0]->country && std::string(locales[0]->country) == "BR";
        SDL_free(locales);
        return match;
    }();
    return portuguese;
}

std::string Localized(const std::string& english) {
    const char* translated = PortugueseUi() ? notice::PortugueseText(english) : nullptr;
    return translated ? translated : english;
}

bool ReadIconImage(const std::string& path, DcpPng::Image& out) {
    out = {};
    if (path.empty()) {
        return false;
    }
    const std::filesystem::path file = notice::PathOfUtf8(path);
    std::error_code ec;
    const std::uintmax_t size = std::filesystem::file_size(file, ec);
    if (ec || size == 0 || size > notice::kMaxIconBytes) {
        return false;
    }
    std::ifstream in(file, std::ios::binary);
    const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (!DcpPng::DecodeRgba(bytes.data(), bytes.size(), out) || out.width > kMaxIconSide || out.height > kMaxIconSide) {
        out = {};
        return false;
    }
    return true;
}

void TakeRuntimeNotices(const notice::Settings& settings) {
    TrophyRuntimeNotice raw;
    while (trophy_runtime_take_notice(&raw)) {
        if (!settings.enabled) {
            continue;
        }
        notice::Notice item;
        item.id = raw.id;
        item.grade = raw.grade >= 1 && raw.grade <= 4 ? sos::trophies::Grade(raw.grade) : sos::trophies::Grade::kUnknown;
        item.name = raw.grade >= 1 && raw.grade <= 4 ? raw.name : "";
        item.np_comm_id = raw.np_comm_id;
        item.icon = raw.icon;
        queue.Push(std::move(item));
    }
}

void Retire(ImTextureData*& texture) {
    if (texture) {
        texture->WantDestroyNextFrame = true;
        retired.push_back(texture);
        texture = nullptr;
    }
}

} // namespace

void Poll() {
    const notice::Settings settings = DcpSettings::TrophyNotice(DcpSettings::Get());
    TakeRuntimeNotices(settings);
    const notice::Queue::Step step = queue.Advance(NowMs(), settings);
    if (step.started) {
        current = *step.notice;
        ++serial;
        icon_pending = true;
        ReadIconImage(current.icon, pending_icon);
        std::printf("[DEBUG_SAULO] Trophies: notification id=%d grade=%d sound=%d\n", current.id, int(current.grade),
                    settings.sound ? 1 : 0);
        if (settings.sound) {
            const float gain = notice::VolumeGain(settings);
            if (chime_output) {
                chime_output(gain);
            } else {
                Player().Play(gain);
            }
        }
    }
    has_current = step.notice != nullptr;
    frame = step.frame;
    visible = has_current || icon_pending || icon || !retired.empty();
}

void PrepareTextures() {
    if (icon_pending) {
        Retire(icon);
        if (!pending_icon.rgba.empty()) {
            icon = IM_NEW(ImTextureData)();
            icon->Create(ImTextureFormat_RGBA32, pending_icon.width, pending_icon.height);
            std::memcpy(icon->GetPixels(), pending_icon.rgba.data(), pending_icon.rgba.size());
            ImGui::RegisterUserTexture(icon);
        }
        pending_icon = {};
        icon_pending = false;
    }
    if (!has_current) {
        Retire(icon);
    }
    std::erase_if(retired, [](ImTextureData* texture) {
        if (texture->Status != ImTextureStatus_Destroyed) {
            return false;
        }
        ImGui::UnregisterUserTexture(texture);
        IM_DELETE(texture);
        return true;
    });
}

void Draw(const notice::Rect& area, const std::vector<notice::Rect>& avoid) {
    if (!has_current) {
        return;
    }
    const notice::Settings settings = DcpSettings::TrophyNotice(DcpSettings::Get());
    CardKey key{serial, area, int(settings.position), settings.size_percent, avoid};
    if (!(key == card_key)) {
        notice::Notice shown = current;
        if (shown.synthetic) {
            shown.name = Localized(shown.name);
        }
        const char* grade = notice::GradeLabel(shown.grade);
        card = notice::PrepareCard(ImGui::GetFont(), area, settings, shown, Localized(notice::kEarnedText),
                                   *grade ? Localized(grade) : "", avoid);
        card_key = std::move(key);
    }
    const ImTextureRef texture = icon ? icon->GetTexRef() : ImTextureRef();
    notice::DrawCard(ImGui::GetForegroundDrawList(), ImGui::GetFont(), card, frame, icon ? &texture : nullptr);
}

bool Visible() {
    return visible.load(std::memory_order_relaxed);
}

void SetChimeOutput(void (*output)(float gain)) {
    chime_output = output;
}

} // namespace DcpTrophyOverlay
