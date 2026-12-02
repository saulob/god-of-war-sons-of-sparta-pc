// SPDX-License-Identifier: GPL-2.0-or-later
// What the renderer needs of the game stream: the host's final game image goes out, the guest's received picture comes in.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace DcpStream {

struct Picture {
    int width = 0;
    int height = 0;
    uint64_t serial = 0;
    std::vector<uint8_t> bgra;
};

// Host. The presenter captures only while a guest is watching, at the size the rate control asks for.
bool HostWantsFrame();
void HostCaptureSize(uint32_t& width, uint32_t& height);
// One captured game frame, B8G8R8A8; the previous one is replaced if the encoder has not taken it yet.
void HostSubmitFrame(const uint8_t* bgra, uint32_t width, uint32_t height, uint32_t stride);

// Guest. While the stream is live the presenter shows this picture instead of the local game's.
bool GuestLive();
// The newest picture whose time has come; null until the first one. The same object is returned until a newer one is due.
std::shared_ptr<const Picture> GuestPicture();

} // namespace DcpStream
