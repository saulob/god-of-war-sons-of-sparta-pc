// SPDX-License-Identifier: GPL-2.0-or-later
#include "game_import.h"

#include "game_files.h"
#include "game_profile.h"
#include "game_storage.h"
#include "install_session.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace {

namespace fs = std::filesystem;

uint64_t JsonInteger(const std::string& text, const std::string& key) {
    const std::string quoted = "\"" + key + "\"";
    size_t at = text.find(quoted);
    if (at == std::string::npos) return 0;
    at = text.find(':', at + quoted.size());
    return at == std::string::npos ? 0 : std::strtoull(text.c_str() + at + 1, nullptr, 10);
}

void Append(std::string& report, const std::string& line) {
    report += line;
    report += '\n';
}

void Copy(const std::string& text, char* out, size_t size) {
    if (!out || !size) return;
    const size_t n = std::min(text.size(), size - 1);
    std::memcpy(out, text.data(), n);
    out[n] = 0;
}

bool CopyFits(const std::string& text, char* out, size_t size) {
    if (text.size() >= size) return false;
    Copy(text, out, size);
    return true;
}

bool Read64(FILE* f, uint64_t& value) {
    unsigned char bytes[8];
    if (std::fread(bytes, 1, 8, f) != 8) return false;
    value = 0;
    for (int i = 7; i >= 0; --i) value = (value << 8) | bytes[i];
    return true;
}

// The loader's own limits (src/loader.c), so a header this accepts is one the loader starts on.
const char* ReadHeader(FILE* f, DcpBootHeader& h) {
    char magic[8];
    if (std::fread(magic, 1, 8, f) != 8 || std::memcmp(magic, "SOSBOOT1", 8)) return "bad boot file signature";
    uint64_t procparam = 0, tls[4] = {};
    if (!Read64(f, h.image_size) || !Read64(f, h.entry) || !Read64(f, h.segment_count) || !Read64(f, h.reloc_count) ||
        !Read64(f, h.import_count) || !Read64(f, h.capabilities) || !Read64(f, procparam))
        return "boot file header is truncated";
    for (uint64_t& v : tls)
        if (!Read64(f, v)) return "boot file header is truncated";
    if (h.capabilities & ~UINT64_C(1)) return "unknown runtime capabilities";
    if (!h.image_size || h.image_size > 512ull * 1024 * 1024 || h.entry >= h.image_size || !h.segment_count ||
        h.segment_count > 64 || h.reloc_count > 1000000 || h.import_count > 100000)
        return "boot file limits exceeded";
    if (!Read64(f, h.module_count)) return "boot file header is truncated";
    if (!h.module_count || h.module_count > 16) return "invalid module count";
    for (uint64_t m = 0; m < h.module_count * 7; ++m) {
        uint64_t skip;
        if (!Read64(f, skip)) return "boot file module table is truncated";
    }
    if (!Read64(f, h.binding_count)) return "boot file header is truncated";
    if (h.binding_count > h.import_count) return "invalid binding count";
    return nullptr;
}

} // namespace

extern "C" int dcp_boot_header_read(const char* boot_bin, DcpBootHeader* out, char* error, size_t error_size) {
    FILE* f = boot_bin ? std::fopen(boot_bin, "rb") : nullptr;
    if (!f) {
        Copy("cannot open boot.bin", error, error_size);
        return -1;
    }
    DcpBootHeader header {};
    const char* why = ReadHeader(f, header);
    std::fclose(f);
    if (why) {
        Copy(why, error, error_size);
        return -1;
    }
    if (out) *out = header;
    return 0;
}

extern "C" DcpGameState dcp_game_check(const char* game_dir, char* report_out, size_t report_size) {
    std::string report;
    auto done = [&](DcpGameState state) {
        Copy(report, report_out, report_size);
        return state;
    };
    const fs::path root = game_dir ? game_dir : "";
    const sos::android::storage::Location location = sos::android::storage::Resolve(root);
    if (!location.available()) {
        Append(report, std::string("game storage unavailable: ") +
                           sos::android::storage::LogName(location.record.kind, location.record.volume) + ", " +
                           location.reason);
        return done(DCP_GAME_STORAGE_UNAVAILABLE);
    }
    const sos::GameRoots roots = sos::android::storage::RootsFor(location);
    const sos::GameBuild* last = sos::LastPreparedBuild(roots);
    if (!last) {
        Append(report, "installed game: none (no complete prepared build)");
        return done(DCP_GAME_MISSING);
    }
    const sos::GamePaths paths = sos::BuildPaths(roots, *last);
    const sos::GameCheck check = sos::CheckGameFiles(paths);
    Append(report, std::string("installed game: ") + last->label + ", region " + last->region + ", version " +
                       sos::BuildMetadataText(*last) + ", files " + sos::StateName(check.state));
    if (!check.detail.empty()) Append(report, "detail: " + check.detail);
    if (!check.eboot_sha256.empty()) Append(report, "eboot.bin SHA-256: " + check.eboot_sha256);
    if (check.state == sos::GameFileState::kDifferentVersion) return done(DCP_GAME_UNSUPPORTED);
    if (check.state != sos::GameFileState::kValid || !check.build) return done(DCP_GAME_INVALID);

    std::string json;
    {
        std::ifstream file(paths.image_dir / "image.json", std::ios::binary);
        json.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    DcpBootHeader header {};
    char error[128];
    if (dcp_boot_header_read((paths.image_dir / "boot.bin").string().c_str(), &header, error, sizeof(error)) != 0) {
        Append(report, std::string("boot.bin: ") + error);
        return done(DCP_GAME_INVALID);
    }
    Append(report, "boot.bin: image " + std::to_string(header.image_size) + " bytes, " +
                       std::to_string(header.segment_count) + " segments, " + std::to_string(header.module_count) +
                       " modules, " + std::to_string(header.import_count) + " imports, " +
                       std::to_string(header.reloc_count) + " relocations");
    const uint64_t image_bytes = JsonInteger(json, "image_bytes");
    if (image_bytes && image_bytes != header.image_size) {
        Append(report, "boot.bin does not match image.json (image_bytes " + std::to_string(image_bytes) + ")");
        return done(DCP_GAME_INVALID);
    }
    Append(report, sos::android::RuntimeStatus(check.build));
    return done(DCP_GAME_TARGET);
}

extern "C" int dcp_game_active_image(const char* game_dir, char* out, size_t out_size) {
    const sos::GameRoots roots = sos::android::RootsOf(game_dir ? game_dir : "");
    const sos::GameBuild* last = sos::LastPreparedBuild(roots);
    if (!last) return -1;
    Copy(sos::BuildPaths(roots, *last).image_dir.string(), out, out_size);
    return 0;
}

extern "C" int dcp_game_active_info(const char* game_dir, DcpActiveGame* out) {
    if (!out) return -1;
    std::memset(out, 0, sizeof(*out));
    const sos::GameRoots roots = sos::android::RootsOf(game_dir ? game_dir : "");
    const sos::GameBuild* last = sos::LastPreparedBuild(roots);
    if (!last) return -1;
    const sos::GamePaths paths = sos::BuildPaths(roots, *last);
    Copy(paths.app0.string(), out->app0, sizeof(out->app0));
    Copy(paths.image_dir.string(), out->image_dir, sizeof(out->image_dir));
    Copy(last->label, out->build_label, sizeof(out->build_label));
    Copy(last->title_id, out->title_id, sizeof(out->title_id));
    Copy(last->title_id, out->savedata_dir, sizeof(out->savedata_dir));
    out->is_target = 1;

    std::ifstream sfo_file(paths.app0 / "sce_sys" / "param.sfo", std::ios::binary);
    if (sfo_file) {
        std::string sfo((std::istreambuf_iterator<char>(sfo_file)), std::istreambuf_iterator<char>());
        const std::string title = sos::SfoString(sfo, "TITLE_ID");
        const std::string save_dir = sos::SfoString(sfo, "INSTALL_DIR_SAVEDATA");
        if (!title.empty()) Copy(title, out->title_id, sizeof(out->title_id));
        if (!save_dir.empty()) Copy(save_dir, out->savedata_dir, sizeof(out->savedata_dir));
        else if (!title.empty()) Copy(title, out->savedata_dir, sizeof(out->savedata_dir));
    }
    return 0;
}

extern "C" int dcp_game_paths(const char* game_dir, DcpGamePaths* out) {
    if (!out || !game_dir || !*game_dir) return -1;
    std::memset(out, 0, sizeof(*out));
    const fs::path root = game_dir;
    const sos::GameRoots roots = sos::android::RootsOf(root);
    const sos::GameBuild* last = sos::LastPreparedBuild(roots);
    if (!last) return -1;
    const sos::GamePaths paths = sos::BuildPaths(roots, *last);
    const bool fits = CopyFits((paths.image_dir / "boot.bin").string(), out->boot, sizeof(out->boot)) &&
                      CopyFits(paths.app0.string(), out->app0, sizeof(out->app0)) &&
                      CopyFits(paths.image_dir.string(), out->image_dir, sizeof(out->image_dir)) &&
                      CopyFits((root / DCP_GAME_USER_DIR).string(), out->user_dir, sizeof(out->user_dir)) &&
                      CopyFits(last->title_id, out->title_id, sizeof(out->title_id)) &&
                      CopyFits(last->version, out->version, sizeof(out->version)) &&
                      CopyFits(last->label, out->build_label, sizeof(out->build_label));
    if (!fits) {
        std::memset(out, 0, sizeof(*out));
        return -1;
    }
    return 0;
}
