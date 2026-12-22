// Android parity pieces taken from Dragon's Crown Pro PC, headless: the CA store choice of the TLS clients
// (tests/net_tests.cpp there) and the installer's direct file writer the storage benchmark measures
// (tests/pkg_extract_tests.cpp there). argv[1] is an empty scratch directory the test script owns.
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "net/websocket.h"
#include "pkg_extract.h"

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

static int g_checks = 0, g_failures = 0;

static void Check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) ++g_failures;
    std::printf("  [%s] %s\n", ok ? "ok" : "fail", what.c_str());
}

static Bytes ReadAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

static Bytes Payload(size_t size) {
    Bytes out(size);
    uint32_t x = 19;
    for (uint8_t& b : out) {
        x = x * 1664525u + 1013904223u;
        b = uint8_t(x >> 24);
    }
    return out;
}

static std::string ReadSource(const fs::path& root, const char* relative) {
    const Bytes bytes = ReadAll(root / relative);
    return std::string(bytes.begin(), bytes.end());
}

static void TestSystemCaStores(const fs::path& root) {
    using sos::net::system_ca_bundle;
    using sos::net::system_ca_directory;
    const auto only = [](std::vector<std::string> present) {
        return [present](const std::string& path) {
            return std::find(present.begin(), present.end(), path) != present.end();
        };
    };
    Check(system_ca_bundle(only({})).empty(), "no distribution CA bundle: none is named");
    Check(system_ca_bundle(only({"/etc/pki/tls/certs/ca-bundle.crt", "/etc/ssl/certs/ca-certificates.crt"})) ==
              "/etc/ssl/certs/ca-certificates.crt",
          "the Debian CA bundle comes first");
    Check(system_ca_directory(only({})).empty(), "no Android CA directory: none is named");
    Check(system_ca_directory(only({"/system/etc/security/cacerts"})) == "/system/etc/security/cacerts",
          "Android's system CA directory is found");
    Check(system_ca_directory(only({"/system/etc/security/cacerts", "/apex/com.android.conscrypt/cacerts"})) ==
              "/apex/com.android.conscrypt/cacerts",
          "the updatable Conscrypt CA directory comes first");
    Check(system_ca_directory(only({"/etc/ssl/certs"})).empty(), "a Linux folder is not taken for Android's CA directory");

    const std::string report = ReadSource(root, "src/net/websocket_posix.cpp");
    const size_t bundle = report.find("SSL_CTX_load_verify_locations(context, bundle.c_str(), nullptr);");
    const size_t directory = report.find("LoadCaDirectory(context, system_ca_directory(");
    const size_t verify = report.find("SSL_CTX_set_verify(context, SSL_VERIFY_PEER, nullptr);");
    Check(bundle != std::string::npos && directory != std::string::npos && verify != std::string::npos &&
              bundle < directory && directory < verify && report.find("SSL_set1_host") != std::string::npos,
          "report client: bundle, else Android's directory, then peer verification with the host name");
    const std::string online = ReadSource(root, "src/online/websocket_posix.cpp");
    const size_t online_dir = online.find("LoadSystemCaDirectory(*lib, context);");
    const size_t online_verify = online.find("lib->SSL_CTX_set_verify(context, SSL_VERIFY_PEER, nullptr);");
    Check(online_dir != std::string::npos && online_verify != std::string::npos && online_dir < online_verify &&
              online.find("lib->SSL_set1_host(ssl, parts.host.c_str());") != std::string::npos,
          "online client: Android's CA directory before peer verification with the host name");
    const std::string http = ReadSource(root, "android/native/http_android.cpp");
    Check(http.find("sos::net::system_ca_directory(") != std::string::npos &&
              http.find("SSL_CTX_set_verify(context_, SSL_VERIFY_PEER, nullptr);") != std::string::npos,
          "Android downloads: system CA directory with peer verification");
}

static void TestWriter(const fs::path& scratch) {
    const Bytes payload = Payload(10000);
    {
        Bytes written;
        const size_t pattern[] = {1, 7, 137, 4096};
        size_t step = 0;
        int eintr_count = 0, err = 0;
        sos::WriteChunkStats stats;
        const bool ok = sos::WriteAllWith(
            payload.data(), payload.size(),
            [&](const uint8_t* ptr, size_t rem, int& out_err) -> int64_t {
                if ((step % 3) == 0 && eintr_count < 4) {
                    ++eintr_count;
                    out_err = EINTR;
                    return -1;
                }
                const size_t take = std::min(rem, pattern[step % 4]);
                ++step;
                written.insert(written.end(), ptr, ptr + take);
                return int64_t(take);
            },
            &stats, &err, true);
        Check(ok && written == payload, "WriteAllWith handles short writes and EINTR retries");
        Check(stats.syscalls == step + size_t(eintr_count) && eintr_count == 4, "WriteAllWith counts retries and partial calls");
    }
    {
        int calls = 0, err = 0;
        const bool ok = sos::WriteAllWith(
            payload.data(), payload.size(),
            [&](const uint8_t*, size_t, int& out_err) -> int64_t {
                ++calls;
                out_err = ENOSPC;
                return -1;
            },
            nullptr, &err, true);
        Check(!ok && err == ENOSPC && calls == 1, "WriteAllWith stops at once on ENOSPC");
    }
    {
        int calls = 0, err = 0;
        const bool ok = sos::WriteAllWith(
            payload.data(), payload.size(),
            [&](const uint8_t*, size_t, int&) -> int64_t {
                ++calls;
                return 0;
            },
            nullptr, &err, true);
        Check(!ok && err == ENOSPC && calls == 1, "WriteAllWith takes a zero-byte write for ENOSPC");
    }
    {
        int calls = 0, err = 0;
        const bool ok = sos::WriteAllWith(
            payload.data(), payload.size(),
            [&](const uint8_t*, size_t, int& out_err) -> int64_t {
                ++calls;
                out_err = EINTR;
                return -1;
            },
            nullptr, &err, false);
        Check(!ok && err == EINTR && calls == 1, "WriteAllWith does not retry when retry_eintr is false");
    }

    const fs::path target = scratch / "direct.bin";
    sos::InstallFileWriter writer;
    sos::WriteChunkStats stats;
    std::string err;
    uint64_t flush_ns = 0, sync_ns = 0, close_ns = 0;
    Check(writer.Open(target, &err), "InstallFileWriter opens its target " + err);
    Check(writer.Write(payload.data(), payload.size(), &stats, &err), "InstallFileWriter writes the payload " + err);
    Check(writer.Flush(&flush_ns, &err), "InstallFileWriter flushes");
    Check(writer.Sync(&sync_ns, &err), "InstallFileWriter syncs " + err);
    Check(writer.Close(&close_ns, &err), "InstallFileWriter closes " + err);
    Check(stats.syscalls >= 1 && ReadAll(target) == payload, "InstallFileWriter output equals its input");
    err.clear();
    Check(!writer.Open(target / "child.bin", &err) && !err.empty(), "InstallFileWriter reports an unwritable path");
    std::error_code ec;
    fs::remove(target, ec);
}

int main(int argc, char** argv) {
    if (argc != 3) {
        std::printf("usage: android_parity_tests <repository> <empty scratch directory>\n");
        return 2;
    }
    std::error_code ec;
    const fs::path root = fs::canonical(argv[1], ec);
    const fs::path scratch = ec ? fs::path() : fs::canonical(argv[2], ec);
    if (ec || scratch.empty() || !fs::is_directory(scratch) || !fs::is_empty(scratch) || scratch == root ||
        scratch.parent_path() == scratch || !fs::exists(root / "src" / "net" / "websocket.h")) {
        std::printf("refusing to run: the scratch directory must be an existing empty folder outside the repository\n");
        return 2;
    }
    const std::string root_text = root.generic_string() + "/";
    if (scratch.generic_string().rfind(root_text, 0) == 0 || root.generic_string().rfind(scratch.generic_string() + "/", 0) == 0) {
        std::printf("refusing to run: the scratch directory overlaps the repository\n");
        return 2;
    }
    std::printf("CA stores\n");
    TestSystemCaStores(root);
    std::printf("Installer writer\n");
    TestWriter(scratch);
    std::printf("tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
