// A controller-button capture for a port hotkey: the buttons held when it starts are ignored until released, and one
// frame passes so the press that opened the capture is never bound. Logic only.
#pragma once

#include <cstdint>

namespace sos {

class PadCapture {
public:
    void Begin(uint32_t held, int frame) {
        held_ = held;
        frame_ = frame;
        active_ = true;
    }

    bool Active() const { return active_; }

    void Cancel() {
        active_ = false;
        held_ = 0;
    }

    // Once per frame while active: the first button pressed and not held at the start, or -1. Escape or Back cancels.
    int Step(uint32_t held, uint32_t pressed, int frame, bool escape) {
        if (!active_) {
            return -1;
        }
        if (escape) {
            Cancel();
            return -1;
        }
        if (frame <= frame_) {
            return -1;
        }
        held_ &= held;
        for (int button = 0; button < 32; ++button) {
            const uint32_t bit = 1u << button;
            if ((pressed & bit) != 0 && (held_ & bit) == 0) {
                Cancel();
                return button;
            }
        }
        return -1;
    }

private:
    bool active_ = false;
    uint32_t held_ = 0;
    int frame_ = 0;
};

} // namespace sos
