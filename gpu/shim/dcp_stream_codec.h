// SPDX-License-Identifier: GPL-2.0-or-later
// H.264 for the game stream on the pinned LGPL FFmpeg: the host's encoder (hardware first, then the system's software
// encoder) and the guest's decoder. Low delay, no B-frames, Annex B access units.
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

enum class Preference { Automatic, SoftwareOnly };

class Encoder {
public:
    Encoder();
    ~Encoder();
    Encoder(const Encoder&) = delete;
    Encoder& operator=(const Encoder&) = delete;

    // False with a reason when no H.264 encoder in the build can start (Windows: Media Foundation).
    bool Open(int width, int height, int fps, int kbps, std::string* why, Preference preference = Preference::Automatic);
    // `bgra` is a tightly or loosely packed B8G8R8A8 picture of the open size.
    bool Encode(const uint8_t* bgra, int stride, bool force_key, std::vector<EncodedPacket>& out, std::string* why);
    void Close();

    bool is_open() const;
    const std::string& name() const;
    int width() const;
    int height() const;
    // Milliseconds the last Encode spent converting the picture and in the codec itself.
    double last_convert_ms() const;
    double last_codec_ms() const;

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

    bool Open(std::string* why);
    // True when `out` holds a new picture. A false result with an empty reason is a unit that produced no picture yet.
    bool Decode(const uint8_t* data, size_t size, DecodedPicture& out, std::string* why);
    // Drops the reference chain: the next unit has to be a key frame.
    void Reset();
    void Close();
    double last_convert_ms() const;
    double last_codec_ms() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace DcpStreamCodec
