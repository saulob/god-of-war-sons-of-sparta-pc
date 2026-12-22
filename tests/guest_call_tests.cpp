// The FEX marshalling of sos_guest_call.h on any host: guest_call_full here records the guest registers.
#include <cstdio>
#include <cstring>

#include "runtime_cheats_abi.h"

namespace {

struct Recorded {
    uintptr_t entry;
    uint64_t ints[GUEST_CALL_MAX_ARGS];
    uint64_t xmm[GUEST_CALL_MAX_XMM];
    unsigned int_count, xmm_count, calls;
} seen;

uint64_t next_rax, next_xmm[2];
const SosBounds* next_bounds;
int failures;
SosCheatBindings targets{};

void Check(bool ok, const char* name) {
    std::printf("  [%s] %s\n", ok ? "ok" : "fail", name);
    failures += !ok;
}

uint64_t Address(const void* pointer) { return reinterpret_cast<uintptr_t>(pointer); }

uint64_t Bits(SosVector2 value) {
    uint64_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

template <typename T>
T Fake(uintptr_t address) { return reinterpret_cast<T>(address); }

} // namespace

extern "C" uint64_t guest_call_full(uintptr_t entry, const uint64_t* args, unsigned count, const uint64_t* xmm,
                                    unsigned xmm_count, uint64_t xmm_out[2]) {
    seen.entry = entry;
    seen.int_count = count;
    seen.xmm_count = xmm_count;
    ++seen.calls;
    std::memcpy(seen.ints, args, count * sizeof(*args));
    std::memcpy(seen.xmm, xmm, xmm_count * sizeof(*xmm));
    xmm_out[0] = next_xmm[0];
    xmm_out[1] = next_xmm[1];
    if (next_bounds) std::memcpy(reinterpret_cast<void*>(args[0]), next_bounds, sizeof(*next_bounds));
    return next_rax;
}

int main() {
    int a = 0, b = 0, method = 0;
    SosCheatBindings game{};
    game.wallet_add = Fake<decltype(game.wallet_add)>(0x1000);
    game.move_position = Fake<decltype(game.move_position)>(0x2000);
    game.ignore_collision = Fake<decltype(game.ignore_collision)>(0x3000);
    game.my_position_2d = Fake<decltype(game.my_position_2d)>(0x4000);
    game.slope_aligned = Fake<decltype(game.slope_aligned)>(0x5000);
    game.collider_bounds = Fake<decltype(game.collider_bounds)>(0x6000);
    game.is_player = Fake<decltype(game.is_player)>(0x7000);
    game.player_index = Fake<decltype(game.player_index)>(0x8000);
    game.wallet_amount = Fake<decltype(game.wallet_amount)>(0x9000);
    game.item_by_id = Fake<decltype(game.item_by_id)>(0xa000);
    targets = game;
#define REDIRECT(member) sos_guest::RedirectOne<SosCheatBindings, &targets, &SosCheatBindings::member>(game)
    REDIRECT(wallet_add);
    REDIRECT(move_position);
    REDIRECT(ignore_collision);
    REDIRECT(my_position_2d);
    REDIRECT(slope_aligned);
    REDIRECT(collider_bounds);
    REDIRECT(is_player);
    REDIRECT(player_index);
    REDIRECT(wallet_amount);
    REDIRECT(item_by_id);
#undef REDIRECT
    Check(Address(reinterpret_cast<const void*>(game.wallet_add)) != 0x1000, "a redirected binding calls its thunk");

    const SosNullableBool hide{1, 1};
    game.wallet_add(&a, &b, 5, hide, &method);
    Check(seen.entry == 0x1000 && seen.int_count == 5 && seen.xmm_count == 0 && seen.ints[0] == Address(&a) &&
              seen.ints[1] == Address(&b) && seen.ints[2] == 5 && seen.ints[3] == 0x0101 && seen.ints[4] == Address(&method),
          "void result, no hidden pointer, bool? in one general register");

    const SosVector2 delta{1.5f, -2.0f};
    game.move_position(&a, delta, &method);
    Check(seen.entry == 0x2000 && seen.int_count == 2 && seen.xmm_count == 1 && seen.ints[0] == Address(&a) &&
              seen.ints[1] == Address(&method) && seen.xmm[0] == Bits(delta),
          "void result, Vector2 in one xmm register, the pointers in order");

    game.ignore_collision(&a, &b, 1, &method);
    Check(seen.entry == 0x3000 && seen.int_count == 4 && seen.ints[2] == 1 && seen.ints[3] == Address(&method),
          "void result with a byte argument");

    next_xmm[0] = Bits({3.0f, 4.0f});
    next_rax = 0x1234;
    const SosVector2 position = game.my_position_2d(&a, &method);
    Check(position.x == 3.0f && position.y == 4.0f && seen.int_count == 2, "Vector2 result from xmm0");
    const SosVector2 slope = game.slope_aligned(&a, delta, &method);
    Check(slope.x == 3.0f && seen.xmm[0] == Bits(delta) && seen.int_count == 2, "Vector2 argument and result");

    const SosBounds expected{1, 2, 3, 4, 5, 6};
    next_bounds = &expected;
    const SosBounds bounds = game.collider_bounds(&a, &method);
    next_bounds = nullptr;
    Check(!std::memcmp(&bounds, &expected, sizeof(bounds)) && seen.int_count == 3 && seen.ints[1] == Address(&a) &&
              seen.ints[2] == Address(&method),
          "Bounds result through the hidden first pointer");

    next_rax = 0xffffff01;
    Check(game.is_player(&a, &method) == 1, "byte result from al");
    next_rax = 0xfffffffffffffffeull;
    Check(game.player_index(&a, &method) == -2, "signed 32-bit result");
    next_rax = 0x123456789abcull;
    Check(game.wallet_amount(&a, &b, &method) == 0x123456789abcll, "64-bit result");
    Check(Address(game.item_by_id(&a, &method)) == 0x123456789abcull, "pointer result");

    next_rax = 0x100;
    Check(!sos_guest::InvokeTranslated<bool>(0xb000), "bool result reads al only");
    float second = 2.5f;
    uint32_t second_bits;
    std::memcpy(&second_bits, &second, sizeof(second_bits));
    next_xmm[0] = second_bits;
    Check(sos_guest::InvokeTranslated<float>(0xc000, &a, second, 7, 0.5) == 2.5f && seen.int_count == 2 &&
              seen.ints[1] == 7 && seen.xmm_count == 2 && seen.xmm[0] == second_bits,
          "integer and float arguments are numbered separately");

    const unsigned before = seen.calls;
    sos_guest::InvokeTranslated<void>(0xd000, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0);
    Check(seen.calls == before, "more float arguments than xmm registers are not called");

    std::printf("guest call tests: %d failures\n", failures);
    return failures != 0;
}
