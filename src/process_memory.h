// This process's private and resident memory, for the log.
#pragma once

#include <cstdint>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#ifndef PSAPI_VERSION
#define PSAPI_VERSION 2  // declares the kernel32 entry points, so no psapi import library is needed
#endif
#include <psapi.h>
#else
#include <cinttypes>
#include <cstdio>
#endif

namespace sos {

struct ProcessMemory {
    uint64_t private_bytes = 0, resident_bytes = 0;
};

inline ProcessMemory MemoryOfProcess() {
    ProcessMemory memory;
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX counters{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
        memory.private_bytes = counters.PrivateUsage;
        memory.resident_bytes = counters.WorkingSetSize;
    }
#else
    std::FILE* file = std::fopen("/proc/self/status", "rb");
    if (!file) return memory;
    char line[160];
    while (std::fgets(line, sizeof(line), file)) {
        uint64_t kib = 0;
        if (std::sscanf(line, "VmRSS: %" SCNu64, &kib) == 1) memory.resident_bytes = kib * 1024;
        else if (std::sscanf(line, "RssAnon: %" SCNu64, &kib) == 1 || std::sscanf(line, "VmSwap: %" SCNu64, &kib) == 1)
            memory.private_bytes += kib * 1024;
    }
    std::fclose(file);
#endif
    return memory;
}

}  // namespace sos
