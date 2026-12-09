// SPDX-License-Identifier: GPL-2.0-or-later
// A wait short enough to pace datagrams with.
#pragma once

#include <algorithm>
#include <chrono>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

namespace DcpStream {

// Owned by the thread that waits, so its timer closes when that thread's loop returns.
class Waiter {
public:
    Waiter() = default;
    Waiter(const Waiter&) = delete;
    Waiter& operator=(const Waiter&) = delete;

#ifdef _WIN32
    ~Waiter() {
        if (timer_) CloseHandle(timer_);
    }

    // sleep_for waits for the system tick (15.6 ms by default); a high-resolution waitable timer does not.
    void SleepFor(double seconds) {
        LARGE_INTEGER due{};
        due.QuadPart = -std::max<LONGLONG>(1, LONGLONG(seconds * 1e7));
        if (timer_ && SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(timer_, DWORD(seconds * 1000.0) + 100);
            return;
        }
        std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    }

private:
    HANDLE timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
#else
    void SleepFor(double seconds) { std::this_thread::sleep_for(std::chrono::duration<double>(seconds)); }
#endif
};

} // namespace DcpStream
