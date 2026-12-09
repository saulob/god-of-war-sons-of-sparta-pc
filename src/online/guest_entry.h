// Leaving this PC's own game before it joins a friend's: the title is watched through its own ticks, the game's main menu
// return is asked for once, and the invitation is taken only after the title has settled with no save open. Pure; the
// runtime feeds it what it observes once per pump.
#pragma once

#include <cstdint>

namespace sos::online {

inline constexpr double kTitleRecentSeconds = 0.5;
inline constexpr double kTitleSettleSeconds = 1.0;
inline constexpr double kReturnQuietSeconds = 0.5;
inline constexpr double kReturnInFlightSeconds = 15.0;
inline constexpr double kTitleTimeoutSeconds = 30.0;

class TitleWatch {
 public:
  void Step(uint32_t ticks, double now) {
    if (ticks == ticks_) return;
    ticks_ = ticks;
    seen_at_ = now;
  }
  bool seen() const { return seen_at_ >= 0; }
  double seen_at() const { return seen_at_; }
  bool at_title(double now) const { return seen() && now - seen_at_ <= kTitleRecentSeconds; }
  // The title was shown once and is not now: there may be unsaved progress to lose.
  bool in_game(double now) const { return seen() && !at_title(now); }

 private:
  uint32_t ticks_ = 0;
  double seen_at_ = -1;
};

class TitleEntry {
 public:
  struct Observed {
    bool at_title = false;
    bool in_game = false;
    bool loading = false;     // the engine is loading a level
    bool saving = false;      // a writable save is mounted
    bool returning = false;   // the game's own return to the main menu is under way
    double now = 0;
  };
  enum class Action { kNone, kReturn, kReady, kFailed };

  void Begin(double now) {
    active_ = true;
    asked_ = false;
    deadline_ = now + kTitleTimeoutSeconds;
    settled_ = quiet_ = -1;
  }
  void Cancel() { active_ = false; }
  bool active() const { return active_; }

  Action Step(const Observed& seen) {
    if (!active_) return Action::kNone;
    const bool calm = !seen.loading && !seen.saving;
    Since(settled_, seen.at_title && calm, seen.now);
    Since(quiet_, seen.in_game && calm && !seen.returning, seen.now);
    if (settled_ >= 0 && seen.now - settled_ >= kTitleSettleSeconds) return Done(Action::kReady);
    // A game still booting has not reached its title yet; the invitation's own lifetime bounds that wait.
    if (!seen.at_title && !seen.in_game) deadline_ = seen.now + kTitleTimeoutSeconds;
    if (seen.now >= deadline_) return Done(Action::kFailed);
    if (!asked_ && quiet_ >= 0 && seen.now - quiet_ >= kReturnQuietSeconds) {
      asked_ = true;
      return Action::kReturn;
    }
    return Action::kNone;
  }

 private:
  static void Since(double& start, bool holds, double now) {
    if (!holds) start = -1;
    else if (start < 0) start = now;
  }
  Action Done(Action action) {
    active_ = false;
    return action;
  }

  bool active_ = false, asked_ = false;
  double deadline_ = 0, settled_ = -1, quiet_ = -1;
};

}  // namespace sos::online
