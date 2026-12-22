/* SoS hooks and IL2CPP calls on every guest CPU backend. Natively a guest function is called through its typed SysV
 * pointer and a hook stub calls its handler directly; on FEX (ARM64) both cross guest_cpu.h. */
#ifndef SOS_GUEST_CALL_H
#define SOS_GUEST_CALL_H

#include <stdint.h>

#include "guest_cpu.h"

#if defined(__x86_64__) || defined(_M_X64)
#define SOS_GUEST_SYSV_ABI __attribute__((sysv_abi))
#else
#define SOS_GUEST_SYSV_ABI
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* x86-64 always runs the guest natively, so these need no guest_cpu object there and hook units link alone. */
#if defined(__x86_64__) || defined(_M_X64)
static inline int sos_guest_native(void) { return 1; }
static inline int sos_guest_avx(void) { return __builtin_cpu_supports("avx"); }
static inline uint64_t sos_guest_handler(const void *handler, const char *name) {
    (void)name;
    return (uint64_t)(uintptr_t)handler;
}
static inline void sos_guest_code_changed(const void *code, uint64_t size) {
    (void)code;
    (void)size;
}
static inline uint64_t sos_guest_call_ints(const void *fn, const uint64_t *args, unsigned count) {
    typedef uint64_t(SOS_GUEST_SYSV_ABI * Fn6)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
    uint64_t a[6] = {0};
    if (count > 6) return 0;
    for (unsigned i = 0; i < count; ++i) a[i] = args[i];
    return ((Fn6)(uintptr_t)fn)(a[0], a[1], a[2], a[3], a[4], a[5]);
}
#else
static inline int sos_guest_native(void) { return 0; }
static inline int sos_guest_avx(void) { return guest_cpu_feature(GUEST_FEATURE_AVX); }
/* The address a guest hook stub calls for `handler` (its FEX veneer); 0 when none can be made (the hook must then not be
 * installed). */
static inline uint64_t sos_guest_handler(const void *handler, const char *name) {
    return (uint64_t)guest_host_function(handler, name);
}
static inline void sos_guest_code_changed(const void *code, uint64_t size) {
    guest_cpu_invalidate_code((uint64_t)(uintptr_t)code, size);
}
static inline uint64_t sos_guest_call_ints(const void *fn, const uint64_t *args, unsigned count) {
    return guest_call((uintptr_t)fn, args, count);
}
#endif

/* Calls a guest function whose arguments and result are all integers or pointers. */
#define SOS_GUEST_ARG(x) ((uint64_t)(uintptr_t)(x))
#ifdef __cplusplus
#define SOS_GUEST_CALL_INTS(fn, ...) sos_guest::CallInts((const void *)(uintptr_t)(fn), __VA_ARGS__)
#else
#define SOS_GUEST_CALL_INTS(fn, ...)                                                                                       \
    sos_guest_call_ints((const void *)(uintptr_t)(fn), (const uint64_t[]){__VA_ARGS__},                                  \
                        (unsigned)(sizeof((const uint64_t[]){__VA_ARGS__}) / sizeof(uint64_t)))
#endif

#ifdef __cplusplus
}

#include <cstring>
#include <type_traits>

namespace sos_guest {

template <typename... Args>
inline uint64_t CallInts(const void *fn, Args... args) {
    const uint64_t values[] = {static_cast<uint64_t>(args)...};
    return sos_guest_call_ints(fn, values, sizeof...(Args));
}

// SysV classes of a call's argument or result. Class types must say theirs (GuestClass below).
enum class Kind { Integer, Sse, Memory };

template <typename T, typename = void>
struct GuestClass {
    static_assert(std::is_scalar_v<T>, "a struct argument or result needs a GuestClass specialization");
    static constexpr Kind kind = std::is_floating_point_v<T> ? Kind::Sse : Kind::Integer;
};

// Structs of floats up to 16 bytes travel in xmm registers, two floats per register.
#define SOS_GUEST_SSE_STRUCT(Type)                                                                                         \
    template <>                                                                                                            \
    struct sos_guest::GuestClass<Type> {                                                                                   \
        static_assert(sizeof(Type) <= 16, #Type " is larger than two xmm registers");                                      \
        static constexpr sos_guest::Kind kind = sos_guest::Kind::Sse;                                                      \
    };
// Structs of integers up to 16 bytes travel in general registers, eight bytes each.
#define SOS_GUEST_INTEGER_STRUCT(Type)                                                                                     \
    template <>                                                                                                            \
    struct sos_guest::GuestClass<Type> {                                                                                   \
        static_assert(sizeof(Type) <= 16, #Type " is larger than two general registers");                                  \
        static constexpr sos_guest::Kind kind = sos_guest::Kind::Integer;                                                  \
    };
// Larger structs are returned through a hidden pointer and passed on the stack (not supported as arguments here).
#define SOS_GUEST_MEMORY_STRUCT(Type)                                                                                      \
    template <>                                                                                                            \
    struct sos_guest::GuestClass<Type> {                                                                                   \
        static constexpr sos_guest::Kind kind = sos_guest::Kind::Memory;                                                   \
    };

struct Marshal {
    uint64_t ints[GUEST_CALL_MAX_ARGS] = {};
    uint64_t xmm[GUEST_CALL_MAX_XMM] = {};
    unsigned int_count = 0, xmm_count = 0;
    bool ok = true;

    template <typename T>
    void Add(const T& value) {
        constexpr Kind kind = GuestClass<T>::kind;
        static_assert(kind != Kind::Memory, "struct arguments larger than 16 bytes are not marshalled");
        uint64_t words[2] = {};
        std::memcpy(words, &value, sizeof(T));
        const unsigned count = sizeof(T) > 8 ? 2 : 1;
        if constexpr (kind == Kind::Sse) {
            if (xmm_count + count > GUEST_CALL_MAX_XMM) { ok = false; return; }
            for (unsigned i = 0; i < count; ++i) xmm[xmm_count++] = words[i];
        } else {
            if (int_count + count > GUEST_CALL_MAX_ARGS) { ok = false; return; }
            for (unsigned i = 0; i < count; ++i) ints[int_count++] = words[i];
        }
    }
};

// A constant expression with && would still instantiate GuestClass<void>.
template <typename Ret>
constexpr bool ReturnsInMemory() {
    if constexpr (std::is_void_v<Ret>) return false;
    else return GuestClass<Ret>::kind == Kind::Memory;
}

template <typename Ret, typename... Args>
Ret InvokeTranslated(uintptr_t function, Args... args) {
    constexpr bool in_memory = ReturnsInMemory<Ret>();
    Marshal call;
    [[maybe_unused]] std::conditional_t<in_memory, Ret, char> memory_result{};
    if constexpr (in_memory) {
        call.ints[call.int_count++] = reinterpret_cast<uintptr_t>(&memory_result);
    }
    (call.Add(args), ...);
    if (!call.ok) {
        if constexpr (!std::is_void_v<Ret>) return Ret{};
        else return;
    }
    uint64_t xmm_out[2] = {};
    const uint64_t rax = guest_call_full(function, call.ints, call.int_count, call.xmm, call.xmm_count, xmm_out);
    if constexpr (std::is_void_v<Ret>) {
        (void)rax;
    } else if constexpr (in_memory) {
        return memory_result;
    } else if constexpr (GuestClass<Ret>::kind == Kind::Sse) {
        Ret result{};
        std::memcpy(&result, xmm_out, sizeof(Ret));
        return result;
    } else if constexpr (std::is_same_v<Ret, bool>) {
        return (rax & 0xff) != 0;
    } else {
        static_assert(sizeof(Ret) <= 8, "a result in rax:rdx is not returned by guest_call_full");
        Ret result{};
        std::memcpy(&result, &rax, sizeof(Ret));
        return result;
    }
}

// Calls guest code at `function` with SysV arguments; natively through the typed pointer.
// SOS_GUEST_TEST_TRANSLATED lets an x86-64 test take the FEX path through its own guest_call_full.
template <typename Ret, typename... Args>
Ret Invoke(uintptr_t function, Args... args) {
#if (defined(__x86_64__) || defined(_M_X64)) && !defined(SOS_GUEST_TEST_TRANSLATED)
    using Native = Ret(SOS_GUEST_SYSV_ABI*)(Args...);
    return reinterpret_cast<Native>(function)(args...);
#else
    return InvokeTranslated<Ret, Args...>(function, args...);
#endif
}

// A table of typed guest function pointers whose callers must keep calling them directly: on FEX each pointer is
// replaced with a host thunk that marshals the call to the guest address kept in `Targets`.
template <typename Table, const Table* Targets, auto Member, typename Fn>
struct Thunk;
template <typename Table, const Table* Targets, auto Member, typename Ret, typename... Args>
struct Thunk<Table, Targets, Member, Ret(SOS_GUEST_SYSV_ABI*)(Args...)> {
    static Ret SOS_GUEST_SYSV_ABI Call(Args... args) {
        return InvokeTranslated<Ret, Args...>(reinterpret_cast<uintptr_t>(Targets->*Member), args...);
    }
};

template <typename Table, const Table* Targets, auto Member>
void RedirectOne(Table& table) {
    using Fn = std::remove_reference_t<decltype(table.*Member)>;
    if (table.*Member) table.*Member = &Thunk<Table, Targets, Member, Fn>::Call;
}

// Natively nothing changes; on FEX `targets` keeps the guest addresses and `table` gets the thunks.
template <typename Table, Table* Targets, auto... Members>
void Redirect([[maybe_unused]] Table& table) {
#if !defined(__x86_64__) && !defined(_M_X64)
    *Targets = table;
    (RedirectOne<Table, Targets, Members>(table), ...);
#endif
}

} // namespace sos_guest
#endif
#endif
