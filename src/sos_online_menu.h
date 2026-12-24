// The rules every Online Pit dialog shares: selectable rows, the commands the keyboard, controller and mouse produce,
// the invitation answers that must happen once, the guest's waiting state and the layout of the overlay's boxes.
// Logic only; the overlay draws it.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace sos::online_menu {

struct Rect {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float width() const { return x1 - x0; }
    float height() const { return y1 - y0; }
    bool empty() const { return x1 <= x0 || y1 <= y0; }
};

// ---- Rows ------------------------------------------------------------------------------------------------------

enum class Command { None, Activate, Close };

// What one frame of any input device asked for: the same fields whatever produced them.
struct Frame {
    int move = 0;       // -1 up, 1 down
    bool activate = false;
    bool close = false;
    int hover = -1;     // the row the pointer moved onto
    int click = -1;     // the row a click released on
};

struct Result {
    Command command = Command::None;
    int row = -1;
};

class RowList {
public:
    void Set(std::vector<bool> enabled) {
        enabled_ = std::move(enabled);
        if (!Usable(selected_)) selected_ = First();
    }
    int selected() const { return selected_; }
    int count() const { return int(enabled_.size()); }
    bool Usable(int row) const { return row >= 0 && row < count() && enabled_[size_t(row)]; }

    // Up and down stop at the ends and skip rows that cannot be chosen.
    void Move(int step) {
        for (int row = selected_ + step; row >= 0 && row < count(); row += step) {
            if (Usable(row)) {
                selected_ = row;
                return;
            }
        }
    }

    Result Apply(const Frame& frame) {
        if (frame.hover >= 0 && Usable(frame.hover)) selected_ = frame.hover;
        if (frame.close) return {Command::Close, -1};
        if (frame.click >= 0) {
            if (!Usable(frame.click)) return {};
            selected_ = frame.click;
            return {Command::Activate, selected_};
        }
        if (frame.move) Move(frame.move);
        if (frame.activate && Usable(selected_)) return {Command::Activate, selected_};
        return {};
    }

private:
    int First() const {
        for (int row = 0; row < count(); ++row) {
            if (enabled_[size_t(row)]) return row;
        }
        return 0;
    }
    std::vector<bool> enabled_;
    int selected_ = 0;
};

// ---- Answers that happen once ---------------------------------------------------------------------------------

// Each invitation is shown once and answered once, whatever the frame rate or the number of presses.
class InviteTracker {
public:
    // The first invitation not shown yet, marked as shown; empty when there is none.
    std::string NextToPresent(const std::vector<std::string>& pending) {
        for (const std::string& id : pending) {
            if (std::find(presented_.begin(), presented_.end(), id) != presented_.end()) continue;
            Remember(presented_, id);
            return id;
        }
        return {};
    }
    // True only the first time this invitation is answered.
    bool Answer(const std::string& id) {
        if (id.empty() || std::find(answered_.begin(), answered_.end(), id) != answered_.end()) return false;
        Remember(answered_, id);
        return true;
    }
    bool Answered(const std::string& id) const {
        return std::find(answered_.begin(), answered_.end(), id) != answered_.end();
    }

private:
    static constexpr size_t kRemembered = 64;
    static void Remember(std::deque<std::string>& ids, const std::string& id) {
        ids.push_back(id);
        if (ids.size() > kRemembered) ids.pop_front();
    }
    std::deque<std::string> presented_, answered_;
};

// ---- The guest's wait ---------------------------------------------------------------------------------------------

// The tooltip stays while the host chooses challengers; the options open once per wait and can be dismissed and reopened.
struct GuestWait {
    bool tooltip = false;
    bool panel = false;
    bool offered = false;

    void Update(bool waiting) {
        if (!waiting) {
            *this = {};
            return;
        }
        tooltip = true;
        if (!offered) {
            offered = true;
            panel = true;
        }
    }
    void Dismiss() { panel = false; }
    void Reopen() { panel = tooltip; }
};

// ---- Host departure ---------------------------------------------------------------------------------------------

// The notice is shown until it is acknowledged, once per departure.
class DepartureNotice {
public:
    bool Unacknowledged(unsigned id) const { return id != 0 && id != acknowledged_; }
    void Observe(unsigned id) {
        if (Unacknowledged(id)) id_ = id;
    }
    bool visible() const { return Unacknowledged(id_); }
    unsigned id() const { return id_; }
    void Acknowledge() { acknowledged_ = id_; }

private:
    unsigned id_ = 0, acknowledged_ = 0;
};

enum class DepartureKind { Left, Lost, Ended };

struct DepartureText {
    std::string title, line1, line2;
};

inline DepartureText DepartureLines(DepartureKind kind, const std::string& host) {
    DepartureText text{kind == DepartureKind::Lost ? "HOST DISCONNECTED" : "SESSION ENDED", "",
                       "Your own game is back, and you can accept a new invitation"};
    switch (kind) {
    case DepartureKind::Left: text.line1 = host + " left the session"; break;
    case DepartureKind::Lost: text.line1 = "The connection to " + host + " was lost"; break;
    case DepartureKind::Ended: text.line1 = "The session with " + host + " ended"; break;
    }
    return text;
}

// ---- Input hints -------------------------------------------------------------------------------------------------

enum class Device { Keyboard, Xbox, PlayStation };

inline const char* ConfirmName(Device device) {
    return device == Device::Keyboard ? "Enter" : device == Device::Xbox ? "A" : "Cross";
}
inline const char* CloseName(Device device) {
    return device == Device::Keyboard ? "Esc" : device == Device::Xbox ? "B" : "Circle";
}
struct Hint {
    std::string keys, action;
    std::string Text() const { return keys + "  " + action; }
};

inline std::vector<Hint> FooterHints(Device device, const std::string& confirm_action, const std::string& close_action = "Close") {
    return {{device == Device::Keyboard ? "Up / Down" : "D-pad Up / Down", "Select"},
            {ConfirmName(device), confirm_action},
            {CloseName(device), close_action}};
}

// The invite shortcut as the hint above the challenger title shows it: "Y  Invite Friend  (F9)".
inline std::string InviteHintText(const std::string& glyph, const std::string& key, const std::string& action = "Invite Friend") {
    return glyph + "  " + action + "  (" + key + ")";
}

using Measure = std::function<float(const std::string&)>;

// Which hints go on which line: as few lines as fit `max_width`, never splitting one hint.
inline std::vector<std::vector<size_t>> WrapHints(const std::vector<Hint>& hints, float max_width, float gap_width,
                                                  const Measure& measure) {
    std::vector<std::vector<size_t>> lines;
    float used = 0;
    for (size_t i = 0; i < hints.size(); ++i) {
        const float width = measure(hints[i].Text());
        if (lines.empty() || (!lines.back().empty() && used + gap_width + width > max_width)) {
            lines.emplace_back();
            used = 0;
        }
        used += (lines.back().empty() ? 0 : gap_width) + width;
        lines.back().push_back(i);
    }
    return lines;
}

// ---- Layout --------------------------------------------------------------------------------------------------------

// Where the game's picture is: the region the presenter reports, else the whole window.
inline Rect ContentRect(const Rect& window, const Rect& reported) {
    if (reported.empty()) return window;
    const Rect clipped{std::max(reported.x0, window.x0), std::max(reported.y0, window.y0), std::min(reported.x1, window.x1),
                       std::min(reported.y1, window.y1)};
    return clipped.empty() ? window : clipped;
}

// The native Select Challengers title sits at about this share of the picture's height, measured from its top.
inline constexpr float kChallengersTitleTop = 0.30f;

struct Box {
    Rect rect;
    float pad_x = 0, pad_y = 0;
};

// A box centred over the picture whose bottom edge ends `gap` above the title; kept inside the picture.
inline Box HintAboveTitle(const Rect& content, float text_width, float text_height, float em, float title_top_share = kChallengersTitleTop) {
    const float pad_x = em * 0.7f, pad_y = em * 0.4f;
    const float width = text_width + 2 * pad_x, height = text_height + 2 * pad_y;
    const float margin = em * 0.5f;
    float x0 = (content.x0 + content.x1 - width) * 0.5f;
    x0 = std::clamp(x0, content.x0 + margin, std::max(content.x0 + margin, content.x1 - margin - width));
    float y1 = content.y0 + content.height() * title_top_share - em * 0.8f;
    y1 = std::max(y1, content.y0 + margin + height);
    return {{x0, y1 - height, x0 + width, y1}, pad_x, pad_y};
}

// A modal as wide as its widest line needs, never wider than the share of the picture it may take.
inline float PanelWidth(float widest_line, float em, float available_width, float min_em = 18.0f, float max_share = 0.92f) {
    const float wanted = widest_line + em * 3.0f;
    return std::min(std::max(wanted, em * min_em), available_width * max_share);
}

} // namespace sos::online_menu
