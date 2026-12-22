// SPDX-License-Identifier: GPL-2.0-or-later
// The installer's direct file writer (from Dragon's Crown Pro PC's pkg_extract.cpp); the Android storage benchmark
// measures it.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "pkg_extract.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>

namespace sos {
namespace {

namespace fs = std::filesystem;

uint64_t NowNs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
}

} // namespace

bool WriteAllWith(const uint8_t* data, size_t size,
                  const std::function<int64_t(const uint8_t*, size_t, int&)>& write_fn, WriteChunkStats* stats,
                  int* out_err, bool retry_eintr) {
    size_t remaining = size;
    const uint8_t* p = data;
    while (remaining > 0) {
        int err = 0;
        const uint64_t began = NowNs();
        const int64_t n = write_fn(p, remaining, err);
        const uint64_t elapsed = NowNs() - began;
        if (stats) {
            ++stats->syscalls;
            stats->syscall_ns += elapsed;
        }
        if (n < 0) {
            if (retry_eintr && err == EINTR) {
                continue;
            }
            if (out_err) *out_err = err;
            return false;
        }
        if (n == 0) {
            if (out_err) *out_err = ENOSPC;
            return false;
        }
        if (uint64_t(n) > remaining) {
            if (out_err) *out_err = EIO;
            return false;
        }
        p += size_t(n);
        remaining -= size_t(n);
    }
    return true;
}

struct InstallFileWriter::Handle {
#ifdef _WIN32
    HANDLE fd = INVALID_HANDLE_VALUE;
#else
    int fd = -1;
#endif
};

InstallFileWriter::InstallFileWriter() : handle_(std::make_unique<Handle>()) {}

InstallFileWriter::~InstallFileWriter() {
    Close();
}

bool InstallFileWriter::IsOpen() const {
#ifdef _WIN32
    return handle_ && handle_->fd != INVALID_HANDLE_VALUE;
#else
    return handle_ && handle_->fd >= 0;
#endif
}

bool InstallFileWriter::Open(const fs::path& path, std::string* error) {
    Close();
#ifdef _WIN32
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = "CreateFileW error " + std::to_string(GetLastError());
        return false;
    }
    handle_->fd = h;
    return true;
#else
    int fd = -1;
    do {
        fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        if (error) *error = std::strerror(errno);
        return false;
    }
    handle_->fd = fd;
    return true;
#endif
}

bool InstallFileWriter::Write(const uint8_t* data, size_t size, WriteChunkStats* stats, std::string* error) {
    if (!IsOpen()) {
        if (error) *error = "file is not open";
        return false;
    }
    int err = 0;
#ifdef _WIN32
    const HANDLE h = handle_->fd;
    const bool ok = WriteAllWith(
        data, size,
        [h](const uint8_t* ptr, size_t rem, int& out_err) -> int64_t {
            const DWORD want = DWORD(std::min<size_t>(rem, 0x7fff0000u));
            DWORD wrote = 0;
            if (!WriteFile(h, ptr, want, &wrote, nullptr)) {
                out_err = int(GetLastError());
                return -1;
            }
            return int64_t(wrote);
        },
        stats, &err, false);
    if (!ok && error) *error = "WriteFile error " + std::to_string(err);
    return ok;
#else
    const int fd = handle_->fd;
    const bool ok = WriteAllWith(
        data, size,
        [fd](const uint8_t* ptr, size_t rem, int& out_err) -> int64_t {
            const size_t want = std::min<size_t>(rem, 0x7ffff000u);
            const ssize_t n = ::write(fd, ptr, want);
            if (n < 0) {
                out_err = errno;
                return -1;
            }
            return int64_t(n);
        },
        stats, &err, true);
    if (!ok && error) *error = std::strerror(err);
    return ok;
#endif
}

bool InstallFileWriter::Flush(uint64_t* elapsed_ns, std::string* error) {
    if (elapsed_ns) *elapsed_ns = 0;
    if (!IsOpen()) {
        if (error) *error = "file is not open";
        return false;
    }
    return true;
}

bool InstallFileWriter::Sync(uint64_t* elapsed_ns, std::string* error) {
    if (!IsOpen()) {
        if (error) *error = "file is not open";
        return false;
    }
    const uint64_t began = NowNs();
#ifdef _WIN32
    const bool ok = FlushFileBuffers(handle_->fd) != 0;
    if (elapsed_ns) *elapsed_ns = NowNs() - began;
    if (!ok && error) *error = "FlushFileBuffers error " + std::to_string(GetLastError());
    return ok;
#else
    int rc = 0;
    do {
        rc = ::fsync(handle_->fd);
    } while (rc != 0 && errno == EINTR);
    if (elapsed_ns) *elapsed_ns = NowNs() - began;
    if (rc != 0 && error) *error = std::strerror(errno);
    return rc == 0;
#endif
}

bool InstallFileWriter::Close(uint64_t* elapsed_ns, std::string* error) {
    if (elapsed_ns) *elapsed_ns = 0;
    if (!IsOpen()) {
        return true;
    }
    const uint64_t began = NowNs();
#ifdef _WIN32
    const HANDLE h = handle_->fd;
    handle_->fd = INVALID_HANDLE_VALUE;
    const bool ok = CloseHandle(h) != 0;
    if (elapsed_ns) *elapsed_ns = NowNs() - began;
    if (!ok && error) *error = "CloseHandle error " + std::to_string(GetLastError());
    return ok;
#else
    const int fd = handle_->fd;
    handle_->fd = -1;
    const int rc = ::close(fd);
    if (elapsed_ns) *elapsed_ns = NowNs() - began;
    if (rc != 0 && error) *error = std::strerror(errno);
    return rc == 0;
#endif
}

} // namespace sos
