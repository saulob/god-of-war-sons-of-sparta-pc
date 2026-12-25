// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <thread>
#include <unordered_map>
#include <magic_enum/magic_enum.hpp>

#include "common/assert.h"
#include "common/debug.h"
#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/orbis_error.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"

extern "C" { // src/runtime.h
void runtime_thread_note_wait(const char* point, std::uintptr_t object);
int runtime_thread_wait_enter(void (*wake)(void*, void*), void* first, void* second);
void runtime_thread_wait_end(void);
int runtime_signal_deliverable(void);
void runtime_signal_deliver_pending(void);
}
#ifdef __ANDROID__
extern "C" int runtime_is_cancelled(void); // a stopped boot releases waiting guest threads
#endif

namespace Libraries::Kernel {

extern boost::asio::io_context io_context;
extern void KernelSignalRequest();

#ifdef DCP_EQUEUE_TEST_HOOKS
namespace EqueueTestHooks {
void OnQueueDestroyed(OrbisKernelEqueue handle);
void OnBeforeTimerCallback();
void OnTimerCallbackEnter(OrbisKernelEqueue handle);
void OnTimerCallbackAcquired(OrbisKernelEqueue handle);
void OnBeforePeriodicReschedule(OrbisKernelEqueue handle);
void OnTriggerAcquired(OrbisKernelEqueue handle);
void OnAcquireLookup(OrbisKernelEqueue handle, bool found);
} // namespace EqueueTestHooks
#endif

namespace {
// The runtime_thread_wake_condition of a std::mutex: once the lock can be taken the waiter is asleep, and the caller must
// not block.
void WakeWaiter(void* cond, void* mutex) {
    auto& queue_mutex = *static_cast<std::mutex*>(mutex);
    for (int attempt = 0; attempt < 64; ++attempt) {
        if (queue_mutex.try_lock()) {
            static_cast<std::condition_variable*>(cond)->notify_all();
            queue_mutex.unlock();
            return;
        }
        std::this_thread::yield();
    }
    static_cast<std::condition_variable*>(cond)->notify_all();
}

class EqueueTable {
public:
    void Insert(OrbisKernelEqueue handle, std::shared_ptr<EqueueInternal> queue) {
        std::unique_lock lock{mutex};
        queues.emplace(handle, std::move(queue));
    }

    std::shared_ptr<EqueueInternal> Find(OrbisKernelEqueue handle) const {
        std::shared_lock lock{mutex};
        const auto it = queues.find(handle);
        return it == queues.end() ? nullptr : it->second;
    }

    std::shared_ptr<EqueueInternal> Take(OrbisKernelEqueue handle) {
        std::shared_ptr<EqueueInternal> removed;
        {
            std::unique_lock lock{mutex};
            const auto it = queues.find(handle);
            if (it == queues.end()) {
                return nullptr;
            }
            removed = std::move(it->second);
            queues.erase(it);
        }
        return removed;
    }

private:
    mutable std::shared_mutex mutex;
    std::unordered_map<OrbisKernelEqueue, std::shared_ptr<EqueueInternal>> queues;
};

// Process-lifetime registry avoids static-destruction races with vblank and IRQ threads.
EqueueTable& kqueues = *new EqueueTable;
} // namespace

static constexpr auto HrTimerSpinlockThresholdNs = 1200000u;

std::shared_ptr<EqueueInternal> AcquireEqueue(OrbisKernelEqueue eq) {
    auto found = kqueues.Find(eq);
#ifdef DCP_EQUEUE_TEST_HOOKS
    EqueueTestHooks::OnAcquireLookup(eq, found != nullptr);
#endif
    return found;
}

static void HrTimerCallback(OrbisKernelEqueue eq, const OrbisKernelEvent& kevent) {
#ifdef DCP_EQUEUE_TEST_HOOKS
    EqueueTestHooks::OnTimerCallbackEnter(eq);
#endif
    if (const auto equeue = kqueues.Find(eq)) {
#ifdef DCP_EQUEUE_TEST_HOOKS
        EqueueTestHooks::OnTimerCallbackAcquired(eq);
#endif
        equeue->TriggerEvent(kevent.ident, OrbisKernelEvent::Filter::HrTimer, kevent.udata);
    }
}

static void TimerCallback(OrbisKernelEqueue eq, const OrbisKernelEvent& kevent) {
#ifdef DCP_EQUEUE_TEST_HOOKS
    EqueueTestHooks::OnTimerCallbackEnter(eq);
#endif
    const auto equeue = kqueues.Find(eq);
#ifdef DCP_EQUEUE_TEST_HOOKS
    if (equeue) {
        EqueueTestHooks::OnTimerCallbackAcquired(eq);
    }
#endif
    if (equeue && equeue->EventExists(kevent.ident, kevent.filter)) {
        if (equeue->TriggerEvent(kevent.ident, OrbisKernelEvent::Filter::Timer, kevent.udata) &&
            !(kevent.flags & OrbisKernelEvent::Flags::OneShot)) {
#ifdef DCP_EQUEUE_TEST_HOOKS
            EqueueTestHooks::OnBeforePeriodicReschedule(eq);
#endif
            equeue->ScheduleEvent(kevent.ident, kevent.filter, TimerCallback);
        }
    }
}

EqueueInternal::~EqueueInternal() {
#ifdef DCP_EQUEUE_TEST_HOOKS
    const auto destroyed_handle = m_handle;
    m_handle = -1;
    EqueueTestHooks::OnQueueDestroyed(destroyed_handle);
#endif
}

void EqueueInternal::Close() {
    std::vector<EqueueEvent> removed_events;
    {
        std::scoped_lock lock{m_mutex};
        if (m_closed) {
            return;
        }
        m_closed = true;
        removed_events = std::move(m_events);
        m_events.clear();
        m_small_timers.clear();
    }
    m_cond.notify_all();
}

// Events are uniquely identified by id and filter.
bool EqueueInternal::AddEvent(EqueueEvent& event) {
    // Save id and filter before event is moved into m_events.
    const u64 id = event.event.ident;
    const auto filter = event.event.filter;

    {
        std::scoped_lock lock{m_mutex};
        if (m_closed) {
            return false;
        }

        // Calculate timer interval
        event.time_added = std::chrono::steady_clock::now();
        if (event.event.filter == OrbisKernelEvent::Filter::Timer) {
            // Set timer interval, this is stored in milliseconds for timers.
            event.timer_interval = std::chrono::milliseconds(event.event.data);
        } else if (event.event.filter == OrbisKernelEvent::Filter::HrTimer) {
            // Retrieve inputted time, this is stored in the bintime format.
            OrbisKernelBintime* time = reinterpret_cast<OrbisKernelBintime*>(event.event.data);

            // Convert the bintime format to a timespec.
            OrbisKernelTimespec ts;
            ts.tv_sec = time->sec;
            ts.tv_nsec = (1000000000 * (time->frac >> 32)) >> 32;

            // Then use the timespec to set the timer interval.
            event.timer_interval = std::chrono::nanoseconds(ts.tv_nsec + ts.tv_sec * 1000000000);
        }

        // First, check if there's already an event with the same id and filter.
        const auto& find_it = std::ranges::find_if(m_events, [id, filter](auto& ev) {
            return ev.event.ident == id && ev.event.filter == filter;
        });
        // If there is a duplicate event, we need to update that instead.
        if (find_it != m_events.cend()) {
            // Specifically, update user data and timer_interval.
            // Trigger status and event data should remain intact.
            auto& old_event = *find_it;
            old_event.timer_interval = event.timer_interval;
            old_event.event.udata = event.event.udata;
            return true;
        }

        // Clear input data from event.
        event.event.data = 0;

        // Remove add flag from event
        event.event.flags &= ~OrbisKernelEvent::Flags::Add;

        // Clear flag is appended to most event types internally.
        if (event.event.filter != OrbisKernelEvent::Filter::User) {
            event.event.flags |= OrbisKernelEvent::Flags::Clear;
        }

        const auto& it = std::ranges::find(m_events, event);
        if (it != m_events.cend()) {
            *it = std::move(event);
        } else {
            m_events.emplace_back(std::move(event));
        }
    }

    // Schedule callbacks for timer events
    if (filter == OrbisKernelEvent::Filter::Timer) {
        return this->ScheduleEvent(id, OrbisKernelEvent::Filter::Timer, TimerCallback);
    } else if (filter == OrbisKernelEvent::Filter::HrTimer) {
        return this->ScheduleEvent(id, OrbisKernelEvent::Filter::HrTimer, HrTimerCallback);
    }

    return true;
}

bool EqueueInternal::ScheduleEvent(u64 id, s16 filter,
                                   void (*callback)(OrbisKernelEqueue, const OrbisKernelEvent&)) {
    std::scoped_lock lock{m_mutex};
    if (m_closed) {
        return false;
    }

    const auto& it = std::ranges::find_if(m_events, [id, filter](auto& ev) {
        return ev.event.ident == id && ev.event.filter == filter;
    });
    if (it == m_events.cend()) {
        return false;
    }

    const auto& event = *it;
    ASSERT(event.event.filter == OrbisKernelEvent::Filter::Timer ||
           event.event.filter == OrbisKernelEvent::Filter::HrTimer);

    if (!it->timer) {
        it->timer = std::make_unique<boost::asio::steady_timer>(io_context, event.timer_interval);
    } else {
        // If the timer already exists we are scheduling a reoccurrence after the next period.
        // Set the expiration time to the previous occurrence plus the period.
        it->timer->expires_at(it->timer->expiry() + event.timer_interval);
    }

    // Capture handle by value so callbacks reacquire via the registry after queue deletion.
    it->timer->async_wait(
        [handle = m_handle, event_data = event.event,
         callback](const boost::system::error_code& ec) {
            if (ec) {
                if (ec != boost::system::errc::operation_canceled) {
                    LOG_ERROR(Kernel_Event, "Timer callback error: {}", ec.message());
                } else {
                    LOG_DEBUG(Kernel_Event, "Timer cancelled");
                }
                return;
            }
#ifdef DCP_EQUEUE_TEST_HOOKS
            EqueueTestHooks::OnBeforeTimerCallback();
#endif
            callback(handle, event_data);
        });
    KernelSignalRequest();

    return true;
}

bool EqueueInternal::RemoveEvent(u64 id, s16 filter) {
    std::unique_ptr<boost::asio::steady_timer> removed_timer;
    bool has_found = false;
    {
        std::scoped_lock lock{m_mutex};

        const auto& it = std::ranges::find_if(m_events, [id, filter](auto& ev) {
            return ev.event.ident == id && ev.event.filter == filter;
        });
        if (it != m_events.cend()) {
            removed_timer = std::move(it->timer);
            m_events.erase(it);
            has_found = true;
        }
    }
    return has_found;
}

int EqueueInternal::WaitForEvents(OrbisKernelEvent* ev, int num, const OrbisKernelUseconds* timo) {
    if (timo != nullptr && *timo == 0) {
        // Effectively acts as a poll; only events that have already
        // arrived at the time of this function call can be received
        std::scoped_lock lock{m_mutex};
        if (m_closed) {
            return -1;
        }
        return GetTriggeredEvents(ev, num);
    }
    const auto micros = timo ? *timo : 0u;
    runtime_thread_note_wait("event queue wait", static_cast<std::uintptr_t>(m_handle));

    if (HasSmallTimer()) {
        // If a small timer is set, just wait for it to expire.
        const int expired = WaitForSmallTimer(ev, num, micros);
        runtime_thread_note_wait(nullptr, 0);
        return expired;
    }

    int count = 0;
    bool closed = false;

    const auto predicate = [&] {
        if (m_closed) {
            closed = true;
            return true;
        }
        count = GetTriggeredEvents(ev, num);
        return count > 0;
    };

    const auto end = std::chrono::steady_clock::now() + std::chrono::microseconds(micros);
    std::unique_lock lock{m_mutex};
    while (!predicate() && (micros == 0 || std::chrono::steady_clock::now() < end)) {
#ifdef __ANDROID__
        if (runtime_is_cancelled()) {
            break;
        }
        const auto slice = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
        const auto wake_at = micros ? std::min(end, slice) : slice;
#endif
        ++m_waiters;
        runtime_thread_wait_enter(WakeWaiter, &m_cond, &m_mutex);
#ifdef __ANDROID__
        m_cond.wait_until(lock, wake_at);
#else
        if (micros == 0) {
            m_cond.wait(lock);
        } else {
            m_cond.wait_until(lock, end);
        }
#endif
        runtime_thread_wait_end();
        --m_waiters;
        // The collector's handler blocks until the world resumes, so the queue stays usable meanwhile.
        if (runtime_signal_deliverable()) {
            lock.unlock();
            runtime_signal_deliver_pending();
            lock.lock();
        }
    }
    lock.unlock();
    runtime_thread_note_wait(nullptr, 0);

    return closed ? -1 : count;
}

bool EqueueInternal::TriggerEvent(u64 ident, s16 filter, void* trigger_data) {
    bool has_found = false;
    bool wake = false;
    {
        std::scoped_lock lock{m_mutex};
        if (m_closed) {
            return false;
        }
        for (auto& event : m_events) {
            if (event.event.ident == ident && event.event.filter == filter) {
                if (filter == OrbisKernelEvent::Filter::VideoOut) {
                    event.TriggerDisplay(trigger_data);
                } else if (filter == OrbisKernelEvent::Filter::User) {
                    event.TriggerUser(trigger_data);
                } else if (filter == OrbisKernelEvent::Filter::Timer ||
                           filter == OrbisKernelEvent::Filter::HrTimer) {
                    event.TriggerTimer();
                } else if (filter == OrbisKernelEvent::Filter::GraphicsCore) {
                    event.TriggerCompletion(trigger_data);
                } else {
                    event.Trigger(trigger_data);
                }
                has_found = true;
            }
        }
        wake = has_found && m_waiters > 0;
    }
    if (wake) {
        m_cond.notify_all();
    }
    return has_found;
}

int EqueueInternal::GetTriggeredEvents(OrbisKernelEvent* ev, int num) {
    int count = 0;
    for (auto it = m_events.begin(); it != m_events.end() && count < num;) {
        if (!it->IsTriggered()) {
            ++it;
            continue;
        }
        if (it->event.filter == OrbisKernelEvent::Filter::GraphicsCore) {
            const bool clears = (it->event.flags & OrbisKernelEvent::Flags::Clear) != 0;
            do {
                ev[count++] = it->event;
                if (!clears || !it->ConsumeCompletion()) {
                    break;
                }
            } while (count < num);
            if ((it->event.flags & OrbisKernelEvent::Flags::OneShot) && !it->IsTriggered()) {
                it = m_events.erase(it);
            } else {
                ++it;
            }
            continue;
        }
        ev[count++] = it->event;
        if (it->event.flags & OrbisKernelEvent::Flags::Clear) {
            it->Clear();
        }
        if (it->event.flags & OrbisKernelEvent::Flags::OneShot) {
            it = m_events.erase(it);
        } else {
            ++it;
        }
    }

    return count;
}

bool EqueueInternal::AddSmallTimer(EqueueEvent& ev) {
    // Retrieve inputted time, this is stored in the bintime format
    OrbisKernelBintime* time = reinterpret_cast<OrbisKernelBintime*>(ev.event.data);
    OrbisKernelTimespec ts;
    ts.tv_sec = time->sec;
    ts.tv_nsec = ((1000000000 * (time->frac >> 32)) >> 32);

    // Create the small timer
    SmallTimer st;
    st.event = ev.event;
    st.added = std::chrono::steady_clock::now();
    st.interval = std::chrono::nanoseconds(ts.tv_nsec + ts.tv_sec * 1000000000);
    {
        std::scoped_lock lock{m_mutex};
        if (m_closed) {
            return false;
        }
        m_small_timers[st.event.ident] = std::move(st);
    }
    return true;
}

int EqueueInternal::WaitForSmallTimer(OrbisKernelEvent* ev, int num, u32 micros) {
    ASSERT(num >= 1);

    auto curr_clock = std::chrono::steady_clock::now();
    const auto wait_end_us = (micros == 0) ? std::chrono::steady_clock::time_point::max()
                                           : curr_clock + std::chrono::microseconds{micros};
    int count = 0;
    do {
        curr_clock = std::chrono::steady_clock::now();
        {
            std::scoped_lock lock{m_mutex};
            if (m_closed) {
                return -1;
            }
            for (auto it = m_small_timers.begin(); it != m_small_timers.end() && count < num;) {
                const SmallTimer& st = it->second;

                if (curr_clock - st.added >= st.interval) {
                    ev[count++] = st.event;
                    it = m_small_timers.erase(it);
                } else {
                    ++it;
                }
            }

            if (count > 0)
                return count;
        }
        runtime_signal_deliver_pending();
        std::this_thread::yield();
    } while (curr_clock < wait_end_us);

    return 0;
}

bool EqueueInternal::EventExists(u64 id, s16 filter) {
    std::scoped_lock lock{m_mutex};
    if (m_closed) {
        return false;
    }

    const auto& it = std::ranges::find_if(m_events, [id, filter](auto& ev) {
        return ev.event.ident == id && ev.event.filter == filter;
    });

    return it != m_events.cend();
}

static s32 NextEqueueHandle() { // dcp
    static std::atomic<s32> next{0x40000};
    return next++;
}

s32 PS4_SYSV_ABI posix_kqueue() {
    // Reserve a file handle for the kqueue
    // dcp: equeue handles come from their own range, not the file table.
    s32 kqueue_handle = NextEqueueHandle();

    // Plenty of equeue logic uses names to identify queues.
    // Create a unique name for the queue we create.
    char name[32];
    memset(name, 0, sizeof(name));
    snprintf(name, sizeof(name), "kqueue%i", kqueue_handle);

    // Create the queue
    kqueues.Insert(kqueue_handle, std::make_shared<EqueueInternal>(kqueue_handle, name));
    LOG_INFO(Kernel_Event, "kqueue created with name {}", name);

    // Return handle.
    return kqueue_handle;
}

// Helper method to detect supported filters.
// We don't want to allow adding events we don't handle properly.
bool SupportedEqueueFilter(OrbisKernelEvent::Filter filter) {
    return filter == OrbisKernelEvent::Filter::GraphicsCore ||
           filter == OrbisKernelEvent::Filter::HrTimer ||
           filter == OrbisKernelEvent::Filter::Timer || filter == OrbisKernelEvent::Filter::User ||
           filter == OrbisKernelEvent::Filter::VideoOut;
}

s32 PS4_SYSV_ABI posix_kevent(s32 handle, OrbisKernelEvent* changelist, u64 nchanges,
                              OrbisKernelEvent* eventlist, u64 nevents,
                              OrbisKernelTimespec* timeout) {
    LOG_INFO(Kernel_Event, "called, eq = {}, nchanges = {}, nevents = {}", handle, nchanges,
             nevents);

    const auto equeue = kqueues.Find(handle);
    if (!equeue) {
        *__Error() = POSIX_EBADF;
        return ORBIS_FAIL;
    }

    // First step is to apply all changes in changelist.
    for (u64 i = 0; i < nchanges; i++) {
        auto event = changelist[i];
        if (!SupportedEqueueFilter(event.filter)) {
            LOG_ERROR(Kernel_Event, "Unsupported event filter {}",
                      magic_enum::enum_name(event.filter));
            continue;
        }

        // Check the event flags to determine the appropriate action
        if (event.flags & OrbisKernelEvent::Flags::Add) {
            // The caller is requesting to add an event.
            EqueueEvent internal_event{};
            internal_event.event = event;
            if (!equeue->AddEvent(internal_event)) {
                *__Error() = equeue->IsClosed() ? POSIX_EBADF : POSIX_ENOMEM;
                return ORBIS_FAIL;
            }
        }

        if (event.flags & OrbisKernelEvent::Flags::Delete) {
            // The caller is requesting to remove an event.
            if (!equeue->RemoveEvent(event.ident, event.filter)) {
                *__Error() = equeue->IsClosed() ? POSIX_EBADF : POSIX_ENOENT;
                return ORBIS_FAIL;
            }
        }

        if (event.filter == OrbisKernelEvent::Filter::User && (event.fflags & 0x1000000)) {
            // For user events, this fflags value indicates we need to trigger the event.
            if (!equeue->TriggerEvent(event.ident, OrbisKernelEvent::Filter::User, event.udata)) {
                *__Error() = equeue->IsClosed() ? POSIX_EBADF : POSIX_ENOENT;
                return ORBIS_FAIL;
            }
        } else if (event.fflags != 0) {
            // The title is using filter-specific flags. Right now, these are unhandled.
            LOG_ERROR(Kernel_Event, "Unhandled fflags {:#x} for event filter {}", event.fflags,
                      magic_enum::enum_name(event.filter));
            continue;
        }
    }

    // Now we need to wait on the event list.
    s32 count = 0;
    if (nevents > 0) {
        if (timeout != nullptr) {
            OrbisKernelUseconds micros = (timeout->tv_sec * 1000000) + (timeout->tv_nsec / 1000);
            count = equeue->WaitForEvents(eventlist, nevents, &micros);
        } else {
            count = equeue->WaitForEvents(eventlist, nevents, nullptr);
        }
        if (count < 0) {
            *__Error() = POSIX_EBADF;
            return ORBIS_FAIL;
        }
    }
    return count;
}

int PS4_SYSV_ABI sceKernelCreateEqueue(OrbisKernelEqueue* eq, const char* name) {
    if (eq == nullptr) {
        LOG_ERROR(Kernel_Event, "Event queue is null!");
        return ORBIS_KERNEL_ERROR_EINVAL;
    }

    if (name == nullptr) {
        LOG_ERROR(Kernel_Event, "Event queue name is null!");
        return ORBIS_KERNEL_ERROR_EINVAL;
    }

    // Maximum is 32 including null terminator
    static constexpr u64 MaxEventQueueNameSize = 32;
    if (std::strlen(name) > MaxEventQueueNameSize) {
        LOG_ERROR(Kernel_Event, "Event queue name exceeds 32 bytes!");
        return ORBIS_KERNEL_ERROR_ENAMETOOLONG;
    }

    LOG_INFO(Kernel_Event, "name = {}", name);

    // Reserve a file handle for the kqueue
    // dcp: equeue handles come from their own range, not the file table.
    OrbisKernelEqueue kqueue_handle = NextEqueueHandle();

    // Create the equeue
    kqueues.Insert(kqueue_handle, std::make_shared<EqueueInternal>(kqueue_handle, name));
    *eq = kqueue_handle;

    return ORBIS_OK;
}

int PS4_SYSV_ABI sceKernelDeleteEqueue(OrbisKernelEqueue eq) {
    auto removed = kqueues.Take(eq);
    if (!removed) {
        return ORBIS_KERNEL_ERROR_EBADF;
    }

    removed->Close();
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceKernelWaitEqueue(OrbisKernelEqueue eq, OrbisKernelEvent* ev, int num, int* out,
                                     OrbisKernelUseconds* timo) {
    HLE_TRACE;
    const auto equeue = kqueues.Find(eq);
    if (!equeue) {
        return ORBIS_KERNEL_ERROR_EBADF;
    }

    TRACE_HINT(equeue->GetName());
    LOG_TRACE(Kernel_Event, "equeue = {} num = {}", equeue->GetName(), num);

    if (ev == nullptr || out == nullptr) {
        return ORBIS_KERNEL_ERROR_EFAULT;
    }

    if (num < 1) {
        *out = 0;
        return ORBIS_KERNEL_ERROR_EINVAL;
    }

    const int count = equeue->WaitForEvents(ev, num, timo);
    if (count < 0) {
        *out = 0;
        return ORBIS_KERNEL_ERROR_EBADF;
    }

    *out = count;

    if (*out == 0) {
        return ORBIS_KERNEL_ERROR_ETIMEDOUT;
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelAddHRTimerEvent(OrbisKernelEqueue eq, int id, OrbisKernelTimespec* ts,
                                          void* udata) {
    const auto equeue = kqueues.Find(eq);
    if (!equeue) {
        return ORBIS_KERNEL_ERROR_EBADF;
    }

    const auto total_ns = ts->tv_sec * 1000000000 + ts->tv_nsec;

    EqueueEvent event{};
    event.event.ident = id;
    event.event.filter = OrbisKernelEvent::Filter::HrTimer;
    event.event.flags = OrbisKernelEvent::Flags::Add | OrbisKernelEvent::Flags::OneShot;
    event.event.fflags = 0;
    // Data is stored as the address of a OrbisKernelBintime struct.
    OrbisKernelBintime time{ts->tv_sec, ts->tv_nsec * 0x44b82fa09};
    event.event.data = reinterpret_cast<u64>(&time);
    event.event.udata = udata;

    // HR timers cannot be implemented within the existing event queue architecture due to the
    // slowness of the notification mechanism. For instance, a 100us timer will lose its precision
    // as the trigger time drifts by +50-700%, depending on the host PC and workload. To address
    // this issue, we use a spinlock for small waits (which can be adjusted using
    // `HrTimerSpinlockThresholdUs`) and fall back to boost asio timers if the time to tick is
    // large. Even for large delays, we truncate a small portion to complete the wait
    // using the spinlock, prioritizing precision.
    if (total_ns < HrTimerSpinlockThresholdNs) {
        if (!equeue->AddSmallTimer(event)) {
            return equeue->IsClosed() ? ORBIS_KERNEL_ERROR_EBADF : ORBIS_KERNEL_ERROR_ENOMEM;
        }
        return ORBIS_OK;
    }

    if (!equeue->AddEvent(event)) {
        return equeue->IsClosed() ? ORBIS_KERNEL_ERROR_EBADF : ORBIS_KERNEL_ERROR_ENOMEM;
    }
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceKernelDeleteHRTimerEvent(OrbisKernelEqueue eq, int id) {
    const auto equeue = kqueues.Find(eq);
    if (!equeue) {
        return ORBIS_KERNEL_ERROR_EBADF;
    }

    if (equeue->HasSmallTimer()) {
        if (equeue->RemoveSmallTimer(id)) {
            return ORBIS_OK;
        }
        return equeue->IsClosed() ? ORBIS_KERNEL_ERROR_EBADF : ORBIS_KERNEL_ERROR_ENOENT;
    }
    if (equeue->RemoveEvent(id, OrbisKernelEvent::Filter::HrTimer)) {
        return ORBIS_OK;
    }
    return equeue->IsClosed() ? ORBIS_KERNEL_ERROR_EBADF : ORBIS_KERNEL_ERROR_ENOENT;
}

int PS4_SYSV_ABI sceKernelAddTimerEvent(OrbisKernelEqueue eq, int id, OrbisKernelUseconds usec,
                                        void* udata) {
    const auto equeue = kqueues.Find(eq);
    if (!equeue) {
        return ORBIS_KERNEL_ERROR_EBADF;
    }

    EqueueEvent event{};
    event.event.ident = static_cast<u64>(id);
    event.event.filter = OrbisKernelEvent::Filter::Timer;
    event.event.flags = OrbisKernelEvent::Flags::Add;
    event.event.fflags = 0;
    event.event.data = usec / 1000;
    event.event.udata = udata;

    if (!equeue->AddEvent(event)) {
        return equeue->IsClosed() ? ORBIS_KERNEL_ERROR_EBADF : ORBIS_KERNEL_ERROR_ENOMEM;
    }
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceKernelDeleteTimerEvent(OrbisKernelEqueue eq, int id) {
    const auto equeue = kqueues.Find(eq);
    if (!equeue) {
        return ORBIS_KERNEL_ERROR_EBADF;
    }

    if (equeue->RemoveEvent(id, OrbisKernelEvent::Filter::Timer)) {
        return ORBIS_OK;
    }
    return equeue->IsClosed() ? ORBIS_KERNEL_ERROR_EBADF : ORBIS_KERNEL_ERROR_ENOENT;
}

int PS4_SYSV_ABI sceKernelAddUserEvent(OrbisKernelEqueue eq, int id) {
    const auto equeue = kqueues.Find(eq);
    if (!equeue) {
        return ORBIS_KERNEL_ERROR_EBADF;
    }

    EqueueEvent event{};
    event.event.ident = id;
    event.event.filter = OrbisKernelEvent::Filter::User;
    event.event.udata = 0;
    event.event.flags = OrbisKernelEvent::Flags::Add;
    event.event.fflags = 0;
    event.event.data = 0;

    if (!equeue->AddEvent(event)) {
        return equeue->IsClosed() ? ORBIS_KERNEL_ERROR_EBADF : ORBIS_KERNEL_ERROR_ENOMEM;
    }
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceKernelAddUserEventEdge(OrbisKernelEqueue eq, int id) {
    const auto equeue = kqueues.Find(eq);
    if (!equeue) {
        return ORBIS_KERNEL_ERROR_EBADF;
    }

    EqueueEvent event{};
    event.event.ident = id;
    event.event.filter = OrbisKernelEvent::Filter::User;
    event.event.udata = 0;
    event.event.flags = OrbisKernelEvent::Flags::Add | OrbisKernelEvent::Flags::Clear;
    event.event.fflags = 0;
    event.event.data = 0;

    if (!equeue->AddEvent(event)) {
        return equeue->IsClosed() ? ORBIS_KERNEL_ERROR_EBADF : ORBIS_KERNEL_ERROR_ENOMEM;
    }
    return ORBIS_OK;
}

void* PS4_SYSV_ABI sceKernelGetEventUserData(const OrbisKernelEvent* ev) {
    ASSERT(ev);
    return ev->udata;
}

u64 PS4_SYSV_ABI sceKernelGetEventId(const OrbisKernelEvent* ev) {
    return ev->ident;
}

int PS4_SYSV_ABI sceKernelTriggerUserEvent(OrbisKernelEqueue eq, int id, void* udata) {
    const auto equeue = kqueues.Find(eq);
    if (!equeue) {
        return ORBIS_KERNEL_ERROR_EBADF;
    }
#ifdef DCP_EQUEUE_TEST_HOOKS
    EqueueTestHooks::OnTriggerAcquired(eq);
#endif

    if (!equeue->TriggerEvent(id, OrbisKernelEvent::Filter::User, udata)) {
        return equeue->IsClosed() ? ORBIS_KERNEL_ERROR_EBADF : ORBIS_KERNEL_ERROR_ENOENT;
    }
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceKernelDeleteUserEvent(OrbisKernelEqueue eq, int id) {
    const auto equeue = kqueues.Find(eq);
    if (!equeue) {
        return ORBIS_KERNEL_ERROR_EBADF;
    }

    if (!equeue->RemoveEvent(id, OrbisKernelEvent::Filter::User)) {
        return equeue->IsClosed() ? ORBIS_KERNEL_ERROR_EBADF : ORBIS_KERNEL_ERROR_ENOENT;
    }
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceKernelGetEventFilter(const OrbisKernelEvent* ev) {
    return ev->filter;
}

u64 PS4_SYSV_ABI sceKernelGetEventData(const OrbisKernelEvent* ev) {
    return ev->data;
}

u32 PS4_SYSV_ABI sceKernelGetEventFflags(const OrbisKernelEvent* ev) {
    return ev->fflags;
}

int PS4_SYSV_ABI sceKernelGetEventError(const OrbisKernelEvent* ev) {
    return ev->fflags != 0 ? static_cast<int>(0x80020000 | ev->fflags) : 0;
}

void RegisterEventQueue(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("nh2IFMgKTv8", "libScePosix", 1, "libkernel", posix_kqueue);
    LIB_FUNCTION("RW-GEfpnsqg", "libScePosix", 1, "libkernel", posix_kevent);
    LIB_FUNCTION("D0OdFMjp46I", "libkernel", 1, "libkernel", sceKernelCreateEqueue);
    LIB_FUNCTION("jpFjmgAC5AE", "libkernel", 1, "libkernel", sceKernelDeleteEqueue);
    LIB_FUNCTION("fzyMKs9kim0", "libkernel", 1, "libkernel", sceKernelWaitEqueue);
    LIB_FUNCTION("vz+pg2zdopI", "libkernel", 1, "libkernel", sceKernelGetEventUserData);
    LIB_FUNCTION("4R6-OvI2cEA", "libkernel", 1, "libkernel", sceKernelAddUserEvent);
    LIB_FUNCTION("WDszmSbWuDk", "libkernel", 1, "libkernel", sceKernelAddUserEventEdge);
    LIB_FUNCTION("R74tt43xP6k", "libkernel", 1, "libkernel", sceKernelAddHRTimerEvent);
    LIB_FUNCTION("J+LF6LwObXU", "libkernel", 1, "libkernel", sceKernelDeleteHRTimerEvent);
    LIB_FUNCTION("57ZK+ODEXWY", "libkernel", 1, "libkernel", sceKernelAddTimerEvent);
    LIB_FUNCTION("YWQFUyXIVdU", "libkernel", 1, "libkernel", sceKernelDeleteTimerEvent);
    LIB_FUNCTION("F6e0kwo4cnk", "libkernel", 1, "libkernel", sceKernelTriggerUserEvent);
    LIB_FUNCTION("LJDwdSNTnDg", "libkernel", 1, "libkernel", sceKernelDeleteUserEvent);
    LIB_FUNCTION("mJ7aghmgvfc", "libkernel", 1, "libkernel", sceKernelGetEventId);
    LIB_FUNCTION("23CPPI1tyBY", "libkernel", 1, "libkernel", sceKernelGetEventFilter);
    LIB_FUNCTION("kwGyyjohI50", "libkernel", 1, "libkernel", sceKernelGetEventData);
    LIB_FUNCTION("Q0qr9AyqJSk", "libkernel", 1, "libkernel", sceKernelGetEventFflags);
    LIB_FUNCTION("Uu-iDFC9aUc", "libkernel", 1, "libkernel", sceKernelGetEventError);
}

} // namespace Libraries::Kernel
