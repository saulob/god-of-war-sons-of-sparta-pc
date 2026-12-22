// SPDX-License-Identifier: GPL-2.0-or-later
// The game stream's codec in a package built without FFmpeg (Android without SOS_ANDROID_FFMPEG_DIR): every Open fails
// with that reason, so Remote Play reports it instead of starting a session it cannot carry.
#include "dcp_stream_codec.h"

namespace DcpStreamCodec {

namespace {
constexpr const char* kReason = "H.264 is unavailable: this package was built without FFmpeg";
const std::string kNone = "none";
const std::vector<Attempt> kNoAttempts;
} // namespace

std::vector<std::string> EncoderCandidates() {
    return {};
}

struct Encoder::Impl {};
Encoder::Encoder() = default;
Encoder::~Encoder() = default;
bool Encoder::Open(int, int, int, int, std::string* why, Preference, const std::string&) {
    if (why) *why = kReason;
    return false;
}
bool Encoder::Encode(const uint8_t*, int, bool, std::vector<EncodedPacket>&, std::string* why, bool) {
    if (why) *why = kReason;
    return false;
}
bool Encoder::SetBitrate(int) {
    return false;
}
void Encoder::Close() {}
bool Encoder::is_open() const {
    return false;
}
bool Encoder::hardware() const {
    return false;
}
const std::string& Encoder::name() const {
    return kNone;
}
int Encoder::width() const {
    return 0;
}
int Encoder::height() const {
    return 0;
}
int Encoder::kbps() const {
    return 0;
}
const std::vector<Attempt>& Encoder::attempts() const {
    return kNoAttempts;
}
double Encoder::last_convert_ms() const {
    return 0;
}
double Encoder::last_upload_ms() const {
    return 0;
}
double Encoder::last_codec_ms() const {
    return 0;
}

struct Decoder::Impl {};
Decoder::Decoder() = default;
Decoder::~Decoder() = default;
bool Decoder::Open(std::string* why, Preference) {
    if (why) *why = kReason;
    return false;
}
bool Decoder::Decode(const uint8_t*, size_t, DecodedPicture&, std::string* why) {
    if (why) *why = kReason;
    return false;
}
void Decoder::Reset() {}
void Decoder::Close() {}
const std::string& Decoder::name() const {
    return kNone;
}
bool Decoder::hardware() const {
    return false;
}
const std::vector<Attempt>& Decoder::attempts() const {
    return kNoAttempts;
}
double Decoder::last_convert_ms() const {
    return 0;
}
double Decoder::last_download_ms() const {
    return 0;
}
double Decoder::last_codec_ms() const {
    return 0;
}

} // namespace DcpStreamCodec
