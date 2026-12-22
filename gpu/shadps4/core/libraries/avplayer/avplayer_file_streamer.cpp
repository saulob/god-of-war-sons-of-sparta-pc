// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm> // std::max, std::min
#include <chrono>
#include <string>
#include "core/libraries/avplayer/avplayer_file_streamer.h"
#include "core/libraries/avplayer/avplayer_tuning.h"

extern "C" {
#include <libavformat/avio.h>
#include <libavutil/error.h>
#include <libavutil/mem.h>
}

namespace Libraries::AvPlayer {

AvPlayerFileStreamer::AvPlayerFileStreamer(const AvPlayerFileReplacement& file_replacement,
                                           PlaybackCounters* counters)
    : m_file_replacement(file_replacement), m_counters(counters) {}

AvPlayerFileStreamer::~AvPlayerFileStreamer() {
    if (m_avio_context != nullptr) {
        // avio_context_free leaves the buffer, which FFmpeg may have replaced since Init.
        av_freep(&m_avio_context->buffer);
        avio_context_free(&m_avio_context);
    }
    if (m_file_replacement.close != nullptr && m_fd >= 0) {
        const auto close = m_file_replacement.close;
        const auto ptr = m_file_replacement.object_ptr;
        close(ptr);
    }
}

bool AvPlayerFileStreamer::Init(std::string_view path) {
    const auto ptr = m_file_replacement.object_ptr;
    const std::string name(path);
    m_fd = m_file_replacement.open(ptr, name.c_str());
    if (m_fd < 0) {
        return false;
    }
    m_file_size = m_file_replacement.size(ptr);
    const auto avio_buffer = reinterpret_cast<u8*>(av_malloc(kAvioBufferSize));
    if (avio_buffer == nullptr) {
        return false;
    }
    m_avio_context =
        avio_alloc_context(avio_buffer, kAvioBufferSize, 0, this,
                           &AvPlayerFileStreamer::ReadPacket, nullptr, &AvPlayerFileStreamer::Seek);
    if (m_avio_context == nullptr) {
        av_free(avio_buffer);
        return false;
    }
    return true;
}

void AvPlayerFileStreamer::Reset() {
    m_position = 0;
}

s32 AvPlayerFileStreamer::ReadPacket(void* opaque, u8* buffer, s32 size) {
    const auto self = reinterpret_cast<AvPlayerFileStreamer*>(opaque);
    if (self->m_position >= self->m_file_size) {
        return AVERROR_EOF;
    }
    if (self->m_position + size > self->m_file_size) {
        size = self->m_file_size - self->m_position;
    }
    const auto read_offset = self->m_file_replacement.read_offset;
    const auto ptr = self->m_file_replacement.object_ptr;
    const auto started = std::chrono::steady_clock::now();
    const auto bytes_read = read_offset(ptr, buffer, self->m_position, size);
    if (self->m_counters) {
        const auto ns = u64(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started)
                                .count());
        self->m_counters->reads.fetch_add(1, std::memory_order_relaxed);
        self->m_counters->read_ns.fetch_add(ns, std::memory_order_relaxed);
        RaiseTo(self->m_counters->read_peak_ns, ns);
        if (bytes_read > 0) self->m_counters->read_bytes.fetch_add(u64(bytes_read), std::memory_order_relaxed);
    }
    if (bytes_read < 0) {
        return AVERROR(EIO);
    }
    if (bytes_read == 0 && size != 0) {
        return AVERROR_EOF;
    }
    self->m_position += bytes_read;
    return bytes_read;
}

s64 AvPlayerFileStreamer::Seek(void* opaque, s64 offset, int whence) {
    const auto self = reinterpret_cast<AvPlayerFileStreamer*>(opaque);
    if (whence & AVSEEK_SIZE) {
        return self->m_file_size;
    }
    whence &= ~AVSEEK_FORCE;

    if (whence == SEEK_CUR) {
        self->m_position =
            std::min(u64(std::max(s64(0), s64(self->m_position) + offset)), self->m_file_size);
        return self->m_position;
    } else if (whence == SEEK_SET) {
        self->m_position = std::min(u64(std::max(s64(0), offset)), self->m_file_size);
        return self->m_position;
    } else if (whence == SEEK_END) {
        self->m_position =
            std::min(u64(std::max(s64(0), s64(self->m_file_size) + offset)), self->m_file_size);
        return self->m_position;
    }

    return -1;
}

} // namespace Libraries::AvPlayer
