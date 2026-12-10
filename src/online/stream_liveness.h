// When a side of the game stream gives the other up, in seconds of one monotonic clock. Pure.
#pragma once

namespace sos::online::stream {

inline constexpr double kGuestSilentSeconds = 6.0;
inline constexpr double kHostSilentSeconds = 8.0;
inline constexpr double kFirstPictureSeconds = 15.0;

// The host captures only for a guest it has heard recently; `seen` is 0 before the first datagram.
inline bool GuestWatching(double seen, double now) { return seen > 0 && now - seen <= kGuestSilentSeconds; }

// Why the guest gives the stream up, or nullptr while it goes on; `heard` is 0 before the first datagram.
inline const char* GuestGiveUp(bool connecting, bool live, double started, double heard, double now) {
  if (connecting && now - started > kFirstPictureSeconds) {
    return heard > 0 ? "the host's game picture could not be decoded" : "no video from the host";
  }
  if (live && heard > 0 && now - heard > kHostSilentSeconds) return "the host stopped streaming";
  return nullptr;
}

}  // namespace sos::online::stream
