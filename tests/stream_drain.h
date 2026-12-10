#pragma once

#include <vector>

#include "online/stream_playout.h"

struct ShownPicture {
    double captured;
    double shown;
    int index;
};

// What may still appear after the path is cut: pictures captured before it, each newer than the one on screen, none older
// than the playout can hold and none later than that. Returns the rule broken, or nullptr.
inline const char* DrainViolation(const std::vector<ShownPicture>& drained, double cut, int on_screen) {
    const sos::online::stream::PlayoutConfig playout;
    const double limit = playout.max_delay + playout.max_late;
    for (const ShownPicture& picture : drained) {
        if (picture.index <= on_screen) return "a picture already shown was counted as new";
        on_screen = picture.index;
        if (picture.captured >= cut) return "a picture captured after the cut was shown";
        if (cut - picture.captured > limit) return "a picture older than the playout can hold was shown";
        if (picture.shown - cut > limit) return "the buffer did not run out in time";
    }
    return nullptr;
}
