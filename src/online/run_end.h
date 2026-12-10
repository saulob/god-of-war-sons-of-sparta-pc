// How the host ends an online co-op session: after a Pit run it waits until the result has reached the service and the game
// is back in The Pit; once the game left The Pit it waits only a bounded time for the result. It then tells the guest and
// leaves once the guest is gone or a short grace has passed. Pure; the runtime feeds it what it observes once per pump.
#pragma once

namespace sos::online {

inline constexpr double kRunEndGraceSeconds = 3.0;

class RunEnd {
 public:
  struct Observed {
    bool run_closed = false;       // a run's close was queued since the last step
    bool hosting = false;          // this player holds seat 0 of a room
    bool closes_pending = false;   // a close has not reached the service yet
    bool back_in_pit = false;      // the Pit entrance or Select Challengers was reached again
    bool left_pit = false;         // the game left The Pit for good
    bool guest_present = false;    // the other seat is still connected
    double now = 0;
  };
  enum class Action { kNone, kAnnounce, kLeave };

  Action Step(const Observed& seen) {
    if (!seen.hosting) {
      phase_ = Phase::kIdle;
      return Action::kNone;
    }
    if (phase_ == Phase::kIdle) {
      if (!seen.run_closed && !seen.left_pit) return Action::kNone;
      phase_ = Phase::kWaitingForPit;
      close_deadline_ = -1;
    }
    if (phase_ == Phase::kWaitingForPit) {
      if (seen.left_pit) {
        if (close_deadline_ < 0) close_deadline_ = seen.now + kRunEndGraceSeconds;
        if (seen.closes_pending && seen.now < close_deadline_) return Action::kNone;
      } else if (seen.closes_pending || !seen.back_in_pit) {
        return Action::kNone;
      }
      phase_ = Phase::kAnnouncing;
      deadline_ = seen.now + kRunEndGraceSeconds;
      return Action::kAnnounce;
    }
    if (seen.guest_present && seen.now < deadline_) return Action::kNone;
    phase_ = Phase::kIdle;
    return Action::kLeave;
  }

  bool waiting() const { return phase_ == Phase::kWaitingForPit; }
  bool announcing() const { return phase_ == Phase::kAnnouncing; }

 private:
  enum class Phase { kIdle, kWaitingForPit, kAnnouncing };
  Phase phase_ = Phase::kIdle;
  double deadline_ = 0;
  double close_deadline_ = -1;
};

}  // namespace sos::online
