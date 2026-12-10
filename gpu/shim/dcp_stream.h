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
// The size of the game's own image (never the window's), which decides the stream's size and aspect ratio.
void HostNoteSource(uint32_t width, uint32_t height);
// One new game frame offered to the capture while a guest watches: `recorded` is false when it could not be captured.
void HostNoteOffer(bool recorded);
// One captured game frame, B8G8R8A8 (R8G8B8A8 when `rgba`); the previous one is replaced if the encoder has not taken it yet.
void HostSubmitFrame(const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t stride, bool rgba = false);

// Guest. While the stream is live the presenter shows this picture instead of the local game's.
bool GuestLive();
// Whether a vblank without a local flip still presents: the host's pictures are shown at the guest's own vblank rate, however
// often (or rarely) the guest's own game flips.
inline bool PresentsWithoutFlip(bool port_open, bool stream_live) { return port_open && stream_live; }
// New pictures taken for display since the stream started, and the size of the picture being shown.
uint64_t GuestShownFrames();
void GuestPictureSize(int& width, int& height);
double GuestPlayoutDelayMs();
// The newest picture whose time has come; null until the first one. The same object is returned until a newer one is due.
std::shared_ptr<const Picture> GuestPicture();

} // namespace DcpStream
