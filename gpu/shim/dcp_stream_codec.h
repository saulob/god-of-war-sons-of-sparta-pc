// SPDX-License-Identifier: GPL-2.0-or-later
// H.264 for the game stream on the pinned FFmpeg: the host's encoder (hardware first, x264 last) and the guest's decoder
// (hardware first). Low delay, no B-frames, Annex B access units.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace DcpStreamCodec {

struct EncodedPacket {
    std::vector<uint8_t> data;
    bool key = false;
};

enum class Preference { Automatic, SoftwareOnly, HardwareOnly };

// One encoder or decoder backend tried by Open: whether it opened, produced a picture, and how many frames it held back.
struct Attempt {
    std::string name;
    bool opened = false;
    bool working = false;
    int delay_frames = -1;
    std::string why;
};

// The backends Open tries on this platform, in order; only those the pinned FFmpeg was built with are tried.
std::vector<std::string> EncoderCandidates();

class Encoder {
public:
    Encoder();
    ~Encoder();
    Encoder(const Encoder&) = delete;
    Encoder& operator=(const Encoder&) = delete;

    // Opens the first backend whose session starts and turns a test picture into output with at most kMaxDelayFrames of
    // delay. `only` restricts the choice to one backend name (SOS_STREAM_ENCODER). False with the reasons otherwise.
    bool Open(int width, int height, int fps, int kbps, std::string* why, Preference preference = Preference::Automatic,
              const std::string& only = {});
    // `bgra` is a tightly or loosely packed B8G8R8A8 picture of the open size, or R8G8B8A8 when `rgba`. MediaCodec takes a
    // `force_key` too soon after its last key frame as no request. After a failure with !is_open() Open may find another.
    bool Encode(const uint8_t* bgra, int stride, bool force_key, std::vector<EncodedPacket>& out, std::string* why,
                bool rgba = false);
    // True when the open session took the new rate without restarting (NVENC, x264); otherwise the caller reopens.
    bool SetBitrate(int kbps);
    void Close();

    bool is_open() const;
    bool hardware() const;
    const std::string& name() const;
    int width() const;
    int height() const;
    int kbps() const;
    const std::vector<Attempt>& attempts() const;
    // Milliseconds the last Encode spent converting the picture, uploading it to the GPU, and in the codec itself.
    double last_convert_ms() const;
    double last_upload_ms() const;
    double last_codec_ms() const;

    static constexpr int kMaxDelayFrames = 2;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct DecodedPicture {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> bgra;
};

class Decoder {
public:
    Decoder();
    ~Decoder();
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    bool Open(std::string* why, Preference preference = Preference::Automatic);
    // True when `out` holds a new picture. A false result with an empty reason is a unit that produced no picture yet.
    bool Decode(const uint8_t* data, size_t size, DecodedPicture& out, std::string* why);
    // Drops the reference chain: the next unit has to be a key frame.
    void Reset();
    void Close();
    // "h264 (d3d11va)", "h264 (vaapi)" or "h264 (software)"; a hardware decoder that fails mid-stream falls back here.
    const std::string& name() const;
    bool hardware() const;
    const std::vector<Attempt>& attempts() const;
    double last_convert_ms() const;
    double last_download_ms() const;
    double last_codec_ms() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace DcpStreamCodec
