#include "trophies/trophy_runtime.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

#include "trophies/trophy_service.h"
#include "utf8.h"

namespace {

// Distinct from the label a game's own sceNpTrophyCreateContext would use.
constexpr uint32_t kToolkitLabel = 0x544B3200;

sos::trophies::TrophyService& Service() {
    static sos::trophies::TrophyService service;
    return service;
}

void CopyNotice(const sos::trophies::UnlockNotice &notice, TrophyRuntimeNotice *out) {
    const auto copy = [](char *to, size_t size, const std::string &text) {
        const size_t length = text.size() < size ? text.size() : 0;
        std::memcpy(to, text.data(), length);
        to[length] = '\0';
    };
    out->id = notice.id;
    out->grade = static_cast<int32_t>(notice.grade);
    copy(out->name, sizeof(out->name), notice.name);
    copy(out->np_comm_id, sizeof(out->np_comm_id), notice.np_comm_id);
    copy(out->icon, sizeof(out->icon), notice.icon.empty() ? std::string() : sos::Utf8(notice.icon));
}

std::atomic<int (*)(void)> g_unlock_gate{nullptr};

bool UnlockBlocked() {
    int (*gate)(void) = g_unlock_gate.load();
    return gate && gate() != 0;
}

struct ToolkitSession {
    std::mutex lock;
    int32_t handle = 0;
    std::map<int32_t, int32_t> contexts;
};

ToolkitSession& Toolkit() {
    static ToolkitSession session;
    return session;
}

int32_t EnsureContext(ToolkitSession& session, int32_t user, int32_t& context) {
    if (session.handle == 0) {
        int32_t handle = 0;
        if (const int32_t status = Service().CreateHandle(&handle)) {
            return status;
        }
        session.handle = handle;
    }
    const auto found = session.contexts.find(user);
    if (found != session.contexts.end()) {
        context = found->second;
        return 0;
    }
    int32_t created = 0;
    if (const int32_t status = Service().CreateContext(&created, user, kToolkitLabel, 0)) {
        return status;
    }
    if (const int32_t status = Service().RegisterContext(created, session.handle, 0)) {
        Service().DestroyContext(created);
        return status;
    }
    session.contexts.emplace(user, created);
    context = created;
    return 0;
}

} // namespace

extern "C" {

void trophy_runtime_configure(const char *app0, const char *user_dir) {
    {
        ToolkitSession& session = Toolkit();
        std::lock_guard<std::mutex> guard(session.lock);
        session.handle = 0;
        session.contexts.clear();
    }
    Service().Configure(sos::PathFromUtf8(app0 ? app0 : ""), sos::PathFromUtf8(user_dir ? user_dir : "user"));
}

int32_t trophy_runtime_create_context(int32_t *context, int32_t user, uint32_t label, uint64_t options) {
    return Service().CreateContext(context, user, label, options);
}

int32_t trophy_runtime_create_handle(int32_t *handle) {
    return Service().CreateHandle(handle);
}

int32_t trophy_runtime_register_context(int32_t context, int32_t handle, uint64_t options) {
    return Service().RegisterContext(context, handle, options);
}

int32_t trophy_runtime_destroy_handle(int32_t handle) {
    return Service().DestroyHandle(handle);
}

int32_t trophy_runtime_destroy_context(int32_t context) {
    return Service().DestroyContext(context);
}

void trophy_runtime_set_unlock_listener(TrophyRuntimeUnlockListener listener) {
    if (!listener) {
        Service().SetUnlockListener(nullptr);
        return;
    }
    Service().SetUnlockListener([listener](const std::string& np, int id, int grade) { listener(np.c_str(), id, grade); });
}

int trophy_runtime_set_info(char *np_comm_id, unsigned size, int32_t *trophies) {
    std::string np;
    int count = 0;
    if (!Service().SetInfo(&np, &count) || !np_comm_id || size <= np.size()) return 0;
    std::memcpy(np_comm_id, np.c_str(), np.size() + 1);
    if (trophies) *trophies = count;
    return 1;
}

void trophy_runtime_set_unlock_gate(int (*blocked)(void)) {
    g_unlock_gate.store(blocked);
}

int32_t trophy_runtime_unlock(int32_t context, int32_t handle, int32_t trophy_id, int32_t *platinum_id) {
    if (UnlockBlocked()) {
        return sos::trophies::err::kAbort;
    }
    return Service().UnlockTrophy(context, handle, trophy_id, platinum_id);
}

int32_t trophy_runtime_game_info(int32_t context, int32_t handle, void *details, void *data) {
    return Service().GetGameInfo(context, handle, details, data);
}

int32_t trophy_runtime_trophy_info(int32_t context, int32_t handle, int32_t trophy_id, void *details, void *data) {
    return Service().GetTrophyInfo(context, handle, trophy_id, details, data);
}

int32_t trophy_runtime_unlock_state(int32_t context, int32_t handle, uint32_t *flags, uint32_t *count) {
    return Service().GetUnlockState(context, handle, reinterpret_cast<sos::trophies::FlagArray *>(flags), count);
}

int trophy_runtime_take_notice(TrophyRuntimeNotice *out) {
    sos::trophies::UnlockNotice notice;
    if (!out || !Service().TakeNotice(notice)) {
        return 0;
    }
    CopyNotice(notice, out);
    return 1;
}

int32_t trophy_runtime_toolkit_register(int32_t user) {
    ToolkitSession& session = Toolkit();
    std::lock_guard<std::mutex> guard(session.lock);
    int32_t context = 0;
    const int32_t status = EnsureContext(session, user, context);
    std::printf("[DEBUG_SAULO] Trophies: toolkit register user=%d context=%d result=0x%08x\n", user, context,
                static_cast<uint32_t>(status));
    return status;
}

int32_t trophy_runtime_toolkit_unlock(int32_t user, int32_t trophy_id) {
    ToolkitSession& session = Toolkit();
    if (UnlockBlocked()) {
        std::printf("[DEBUG_SAULO] Trophies: unlock refused while watching the host's game\n");
        return sos::trophies::err::kAbort;
    }
    std::lock_guard<std::mutex> guard(session.lock);
    int32_t context = 0;
    int32_t status = EnsureContext(session, user, context);
    if (status == 0) {
        int32_t platinum = sos::trophies::kNoTrophy;
        status = Service().UnlockTrophy(context, session.handle, trophy_id, &platinum);
    }
    std::printf("[DEBUG_SAULO] Trophies: toolkit unlock user=%d trophy=%d result=0x%08x\n", user, trophy_id,
                static_cast<uint32_t>(status));
    return status;
}

}
