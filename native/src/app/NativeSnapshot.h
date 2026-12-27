// The snapshot taker and album hosts (NativeSnapshot.cpp).
#pragma once
#include <cstdint>
#include <vector>

class cIGZWin;

namespace native {
// The frame's pixels as top-down BGRA bytes (the GL driver's read-back); false when there is no frame.
using FrameReader = bool (*)(std::vector<std::uint8_t>& bgra, std::uint32_t& width, std::uint32_t& height);
void SetSnapshotFrameReader(FrameReader reader);
// The driver color-buffer extension over that reader (an IWinAnimationColorBuffer*), for the GL driver's Punt(0xe69bfe2a). Its
// rectangles are in the main window's coordinates, or with `cameraPixels` in the city camera's pixels (finer with a UI scale).
void* SnapshotColorBufferExtension(bool cameraPixels = false);
// The frame's pixels through the reader above (top-down BGRA); false without a reader or a frame.
bool NativeReadFrame(std::vector<std::uint8_t>& bgra, std::uint32_t& width, std::uint32_t& height);
// Installs the snapshot host and the picture view's host.
void InstallSnapshotHost();
// cSC4WinSnapshotTaker::CreateWinSnapshotTaker(parent, size): the frame over the city view (size 0), or over the region
// screen's parent at the first size (1).
bool CreateSnapshotTaker(cIGZWin* parent, std::uint32_t size = 0);
// cSC4WinSnapshotTaker::ShowSnapshotAlbum + DoModalWin: the album at the current city's album.
void ShowSnapshotAlbum(cIGZWin* parent);
// The region screen's album button (cSC4WinRegionScreen::GZOnCommand 0xca1da670): the album under `parent`, at the current
// city's album (GoToAlbumForCurrentCity(false)), modal.
void ShowRegionSnapshotAlbum(cIGZWin* parent);
}  // namespace native
