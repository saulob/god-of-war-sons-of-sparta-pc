// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <cstdint>

namespace Libraries::AvPlayer {

// Every AVIO refill is one call of the game's read callback, a guest call. 4 KiB made a 1080p clip about 280 calls a
// second; FFmpeg's own default is 32 KiB. The game's callback reads the requested length straight into this buffer.
constexpr std::uint32_t kAvioBufferSize = 64 * 1024;

// FFmpeg decodes on one thread unless told otherwise. Half the cores, at most four, leaves the translated game threads,
// the renderer and audio their share; a codec without frame or slice threads keeps one.
constexpr int VideoDecoderThreads(unsigned cores, bool codec_threads) {
    return codec_threads ? std::clamp(int(cores / 2), 1, 4) : 1;
}

} // namespace Libraries::AvPlayer
