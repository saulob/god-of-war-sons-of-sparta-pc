# Guest CPU, CPUID and guest calls on ARM64

The game is x86-64 PS4 code. On a desktop the host processor runs it directly. On ARM64 the host runs only the port's own
code; FEXCore translates the game.

## Host processor and guest processor

| Question | Where the answer comes from |
|---|---|
| What can the ARM64 phone execute? | The NDK's compiler target. The host has no x86 instructions and no `cpuid` |
| What x86 features does the game see? | FEXCore's CPUID. `isa_host_features()` runs `cpuid` as guest code through `guest_call` |
| What does a guest feature bit mean? | The same bit as on x86-64. `isa_emulate.h` defines the `bit_*` names that `cpuid.h` gives x86 builds, and the `guest-entry` test compares both |
| Are load-time instruction patches needed? | No. `cpu_compat_plan` plans nothing on ARM64: FEXCore translates every instruction its CPUID reports, and the stubs of `cpu_compat.c` are x86-64 code |

Windows and Linux x86-64 keep reading the physical processor and keep their load-time patches.

## Calls between host and guest

| Direction | x86-64 | ARM64 |
|---|---|---|
| Host to guest | A SysV function pointer | `guest_call*` (`src\guest_cpu.h`), which fills the guest registers |
| Guest to host | The function address | An x86 veneer from `guest_host_function` that FEXCore traps |

A direct call through a pointer to guest code compiles on ARM64 and then executes x86 bytes as ARM code. Every such
call goes through `guest_call`, `SOS_GUEST_CALL_INTS` or `sos_guest::Invoke` (`src\sos_guest_call.h`). This includes
callbacks the game hands to a host library: AvPlayer's allocator, file and event callbacks run through `CallGame`
(`avplayer_common.h`), which wraps `sos_guest::Invoke`.

Every x86-64 target links `src\guest_cpu_native.c`, the native side of the same interface.

FEX predicts guest returns with a call-return stack (`REG_CALLRET_SP`, x25): every guest `ret` pops one entry, so each
host-to-guest entry ends one entry above where it started. `src\guest_cpu_fex.cpp` maps it with a guard page on each
side, as FEX's own frontends do. An outermost entry pushes the empty entry its final `ret` pops, as FEX's
`ExecuteJITCallback` does for callbacks, so it returns x25 to where it started; a nested entry gets its value back
afterwards. Without that push every outermost call left x25 16 bytes lower, and a host thread calling the game some
200000 times (the AvPlayer controller's event callback) ran it off its map and faulted at a guest `ret`. An entry that
ends unbalanced is counted, and a guard fault from a JIT load or store through x25 re-centres it and is counted too
(`guest_cpu_stats`, shown in the `AvPlayer stats:` line); any other fault reaches the fatal handler.

## Typed calls

`sos_guest::Invoke<Ret, Args...>` and the thunks that `sos_guest::Redirect` puts in a binding table classify each value
by the SysV rules:

| Value | Argument | Result |
|---|---|---|
| Integer, pointer, `bool`, enum | Next general register (RDI, RSI, RDX, RCX, R8, R9, then the stack) | RAX (`bool`: AL) |
| `float`, `double` | Next XMM register | XMM0 |
| Float struct up to 16 bytes (`SosVector2`) | One XMM register per 8 bytes | XMM0, XMM1 |
| Integer struct up to 16 bytes (`SosNullableBool`) | One general register per 8 bytes | RAX; larger than 8 bytes is refused at compile time |
| Struct over 16 bytes (`SosBounds`) | Not marshalled | Hidden first pointer argument |
| `void` | | No register read and no hidden pointer |

A struct type states its class with `SOS_GUEST_SSE_STRUCT`, `SOS_GUEST_INTEGER_STRUCT` or `SOS_GUEST_MEMORY_STRUCT`;
without one the build fails. The cheat structs are declared in `src\runtime_cheats_abi.h`, with their sizes asserted.

`void` must be excluded with `if constexpr` before `GuestClass<Ret>` is named: in one expression,
`!std::is_void_v<Ret> && GuestClass<Ret>::kind` still instantiates `GuestClass<void>`.

Not handled, because no current call needs it: a two-register struct argument that no longer fits in the remaining
registers (SysV puts it whole on the stack), and an SSE argument past the eighth XMM register (the call is not made and
returns a zero value). The guest stack and its 16-byte alignment are set by `guest_cpu_fex.cpp`.

## Host structures the guest reads

Some runtime structures are handed to the game as its own objects, so x86-64 code reads them at fixed offsets.
`GuestThread` in `src\runtime_thread.c` is the guest's pthread handle: the 1.01 cancellation helper reads
`guest_cancel_enable`, `guest_cancel_pending`, `guest_cancel_point` and `guest_cancel_async` at +0xd0, +0xd4, +0xd8
and +0xdc.

| Rule | Why |
|---|---|
| Host-only fields go after `guest_cancel_async` (`exiting` is asserted at +0xe0) | The first Android port inserted `exiting`, `guest_stack` and `guest_stack_size` before the guest fields: 4 + 4 padding + 8 + 8 = 24 bytes, so the fields moved to +0xe8 on every 64-bit host, desktop included |
| Every field before +0xe0 has the same size on all hosts; `sizeof(pthread_t) == 8` is asserted | `pthread_t` is 8 bytes on glibc, winpthreads and bionic; a host type of another size would move the guest fields |
| The static asserts stay as they are | They are the contract with the game executable, not a property of one host |

The `Ucontext` and `Siginfo` that guest signal handlers receive (`src\runtime_signal.c`) follow FreeBSD's layout, also
asserted (`mcontext` at +0x40, `rsp` at +0xf8).

## Stack bounds under FEX

FEXCore runs a guest thread on a guest stack of its own (`guest_stack` from `runtime_stack_acquire`), not on the host
pthread's stack. `scePthreadAttrGet`, `scePthreadAttrGetstack(addr|size)` and `runtime_thread_stack_end` report the
stack translated code runs on: the guest stack of threads the guest created, and the backend's private guest stack for
host threads attached to make guest calls. The IL2CPP collector scans from the guest stack pointer up to the base it reads
back; with the host bounds it walked off the guest stack, the fault a motorola edge 30 logged at
`Il2cppUserAssemblies+0xc088` (`movq 0x10(%rcx),%r12` in the mark loop), the same instruction as the main-thread case of
issue #5. `tests\fex_thread_stack_tests.c` reproduces both cases with a fake translated backend (`linux-main-stack`
group, Linux under WSL).

## Signals on ARM64

`src\runtime_signal.c` delivers guest signals (`pthread_kill`, `raise`, `sceKernelRaiseException`) on the target
thread. Three contexts must not be mixed:

| Context | x86-64 hosts | ARM64 hosts |
|---|---|---|
| Host interrupt (`SIGRTMIN + 1`, Windows APC) | Its `RIP` is guest code when the thread was running the game | Its PC is in FEXCore's code buffers; the guest registers are exact only at the checks FEXCore emits at block entries and before backward jumps |
| What a guest handler receives | The interrupted host registers (`gregs`, Windows `CONTEXT`) | `guest_context_get`: the guest's state at the host call or the check that delivers the signal |
| What a handler's changes write back | The interrupted host registers | `guest_context_set` at a host call; nothing at a check, where every register is put back |

On ARM64 a thread takes its signals in one of these places, and the pump interrupts it again until it did:

- a delivery point of the runtime: a blocking wait, event queues included, a mutex wait, a mask change, `sigsuspend`, the waits for another
  thread's static initializer or `scePthreadOnce` routine;
- the end of every host function translated code called (`src\guest_host_return.h`), after the result is in the guest's
  registers, because the collector's handler scans them;
- translated code itself (`guest_cpu_interrupt`, `src\guest_interrupt.h`): the interrupt write-protects the thread's
  check page, the next check faults on it, and the handler runs there with exact guest registers. This is what stops a
  loop that calls nothing, such as a spin lock.

A thread inside a host function is never stopped there; it takes the signal when the function returns or waits. The
IL2CPP collector depends on all of this: it signals every registered thread and waits, without a timeout, for as many
acknowledgements, so one thread that never reaches such a place leaves the whole game waiting. Host fault signals
(SIGBUS from misaligned guest atomics) are handled by `guest_cpu_signal` in `guest_cpu_fex.cpp`, as in Dragon.

## Tests

The `guest-entry` group of `tools\test.ps1` compiles `tests\guest_call_tests.cpp` on the host, where `guest_call_full`
records the registers, and `tests\guest_cpuid_bits_tests.c`. It also compiles the `GuestThread` definition and its
asserts for Windows x86-64 and, when the NDK is installed, for Android ARM64 and x86-64, and requires a copy with a
host field inserted before the guest fields to fail. `android-native` checks that sources making guest calls include
the header, that the desktop list has the native backend, that thread destructors and pthread cleanup routines are not
called directly, that x86-64 `ucontext` registers are read only under an x86-64 guard, and that host-only
`GuestThread` fields follow the guest ones. `android-avplayer` builds the AvPlayer API tests with
`SOS_GUEST_TEST_TRANSLATED`, so `sos_guest::Invoke` takes the ARM64 path into the test's own `guest_call_full`. Every
game callback must arrive through it, and a copy that calls the open callback directly must fail.

These tests prove the register assignment the port asks for. They do not run FEXCore: the ABI on a device is not yet
validated.

## Checking every ARM64 source at once

Gradle stops at the first failing source. After one `tools\build-android.ps1 -Fex -Gpu` run has configured CMake, Ninja
can go on and report every error:

```powershell
$build = (Get-ChildItem build\android\cxx\Debug\*\arm64-v8a)[0].FullName
& "$env:LOCALAPPDATA\Android\Sdk\cmake\3.30.5\bin\ninja.exe" -C $build -k 0 -j 4 sos_android
```
