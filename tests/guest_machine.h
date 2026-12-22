// Runs guest code from a chosen state and records the state it ends with, natively on x86-64 and on FEXCore on ARM64: a small
// harness of x86-64 instructions loads every register, jumps to the code and is left through one of the exits the test
// writes where the code goes next.
#ifndef SOS_TEST_GUEST_MACHINE_H
#define SOS_TEST_GUEST_MACHINE_H

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include "sos_guest_call.h"

namespace guest_machine {

constexpr size_t kPage = 0x4000;
constexpr size_t RoundPage(size_t value) { return (value + kPage - 1) & ~(kPage - 1); }

inline uint8_t* MapMemory(size_t size) {
#ifdef _WIN32
    return static_cast<uint8_t*>(VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
#else
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? nullptr : static_cast<uint8_t*>(p);
#endif
}

inline void Writable(uint8_t* at, size_t size) {
#ifndef _WIN32
    mprotect(at, size, PROT_READ | PROT_WRITE | PROT_EXEC);
#else
    (void)at, (void)size;
#endif
}

inline void UnmapMemory(uint8_t* at, size_t size) {
    sos_guest_code_changed(at, size);
#ifdef _WIN32
    VirtualFree(at, 0, MEM_RELEASE);
#else
    munmap(at, size);
#endif
}

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15, GprCount };
constexpr uint64_t kFlags = 0x8d5;  // CF PF AF ZF SF OF
enum Exit : uint64_t { kNowhere, kContinued, kReturned, kBranched, kExits };

struct Registers {
    uint64_t gpr[GprCount];
    uint64_t flags;
    uint8_t ymm[16][32];
};

struct Machine {
    Registers in, out;
    uint64_t start, exit, host_rsp;
};

class Assembler {
public:
    explicit Assembler(uint8_t* at) : at_(at) {}
    uint8_t* At() const { return at_; }
    void Bytes(std::initializer_list<uint8_t> bytes) {
        for (uint8_t b : bytes) *at_++ = b;
    }
    // An instruction whose last four bytes are the rip displacement of `data`; `after` bytes of immediate follow.
    void Rip(std::initializer_list<uint8_t> bytes, const void* data, size_t after = 0) {
        Bytes(bytes);
        const auto distance = static_cast<int32_t>(static_cast<const uint8_t*>(data) - (at_ + 4 + after));
        std::memcpy(at_, &distance, 4);
        at_ += 4;
    }
    void Gpr(unsigned reg, const void* data, bool load) {
        Rip({static_cast<uint8_t>(reg > 7 ? 0x4c : 0x48), static_cast<uint8_t>(load ? 0x8b : 0x89), static_cast<uint8_t>(5 | (reg & 7) << 3)}, data);
    }
    void Ymm(unsigned reg, const void* data, bool load) {
        Rip({0xc5, static_cast<uint8_t>(reg > 7 ? 0x7c : 0xfc), static_cast<uint8_t>(load ? 0x10 : 0x11), static_cast<uint8_t>(5 | (reg & 7) << 3)}, data);
    }

private:
    uint8_t* at_;
};

inline std::vector<uint8_t> JumpBytes(const uint8_t* at, const uint8_t* to) {
    const auto distance = static_cast<int32_t>(to - (at + 5));
    std::vector<uint8_t> bytes(5, 0xe9);
    std::memcpy(&bytes[1], &distance, 4);
    return bytes;
}

inline const uint8_t* JumpTarget(const uint8_t* at) {
    int32_t distance;
    std::memcpy(&distance, at + 1, 4);
    return at + 5 + distance;
}

// The executable image inside a boot.bin.
inline bool ReadImage(const std::filesystem::path& boot, std::vector<uint8_t>& image) {
    std::ifstream in(boot, std::ios::binary);
    char magic[8] = {};
    uint64_t header[5] = {}, modules = 0, bindings = 0;
    if (!in.read(magic, 8) || std::memcmp(magic, "SOSBOOT1", 8) != 0) return false;
    in.read(reinterpret_cast<char*>(header), sizeof(header));
    in.seekg(48, std::ios::cur);
    in.read(reinterpret_cast<char*>(&modules), 8);
    in.seekg(static_cast<std::streamoff>(modules * 56), std::ios::cur);
    in.read(reinterpret_cast<char*>(&bindings), 8);
    in.seekg(static_cast<std::streamoff>(bindings * 24 + header[2] * 24 + header[4] * 128 + header[3] * 32), std::ios::cur);
    if (!in || header[0] > (512u << 20)) return false;
    image.resize(header[0]);
    return static_cast<bool>(in.read(reinterpret_cast<char*>(image.data()), static_cast<std::streamsize>(image.size())));
}

struct Harness {
    uint8_t* enter = nullptr;    // void(void): runs machine->start with machine->in
    uint8_t* returns = nullptr;  // a `ret`
    uint8_t* clobber = nullptr;  // void(void): changes every volatile register
    uint8_t* exits[kExits] = {};

    void Write(uint8_t* code, Machine* machine) {
        Assembler a(code);
        enter = a.At();
        a.Bytes({0x53, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57});
        a.Gpr(RSP, &machine->host_rsp, false);
        for (unsigned i = 0; i < 16; ++i) a.Ymm(i, machine->in.ymm[i], true);
        a.Rip({0xff, 0x35}, &machine->in.flags);
        a.Bytes({0x9d});
        for (unsigned i = 0; i < GprCount; ++i) a.Gpr(i, &machine->in.gpr[i], true);
        a.Rip({0xff, 0x25}, &machine->start);
        for (uint64_t exit = kContinued; exit < kExits; ++exit) {
            exits[exit] = a.At();
            for (unsigned i = 0; i < GprCount; ++i) a.Gpr(i, &machine->out.gpr[i], false);
            a.Gpr(RSP, &machine->host_rsp, true);
            a.Bytes({0x9c});
            a.Rip({0x8f, 0x05}, &machine->out.flags);
            a.Rip({0x48, 0xc7, 0x05}, &machine->exit, 4);
            a.Bytes({static_cast<uint8_t>(exit), 0, 0, 0});
            for (unsigned i = 0; i < 16; ++i) a.Ymm(i, machine->out.ymm[i], false);
            a.Bytes({0xfc, 0xc5, 0xf8, 0x77, 0x41, 0x5f, 0x41, 0x5e, 0x41, 0x5d, 0x41, 0x5c, 0x5d, 0x5b, 0xc3});
        }
        returns = a.At();
        a.Bytes({0xc3});
        clobber = a.At();
        a.Bytes({0xc5, 0xfc, 0x77, 0x31, 0xc0, 0x31, 0xc9, 0x31, 0xd2, 0x31, 0xf6, 0x31, 0xff, 0x45, 0x31, 0xc0, 0x45, 0x31, 0xc9,
                 0x45, 0x31, 0xd2, 0x45, 0x31, 0xdb, 0xc3});
        sos_guest_code_changed(code, kPage);
    }
};

}  // namespace guest_machine

#endif
