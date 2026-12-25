// cSC4WinMiniMap — see WinMiniMap.h for the object layout, the vtable groups and the quirks kept.
//
// Compile without FMA contraction: every float operation below follows the original's single-precision order.
#include "platform/CityLock.h"
#include "platform/ToolEvents.h"
#include "sc4/CellKey.h"
#include "sc4/WinMiniMap.h"

#include <algorithm>
#include <iterator>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "gz/DrawContext.h"
#include "gz/cGZMessageServer.h"
#include "s3d/Camera.h"

namespace sc4 {
namespace {

IMiniMapHost* g_host = nullptr;

// The original inlines the add-12582912 round (ties to even) at 0x1005c6f1e and 0x1005c6f74.
int RoundToInt(float value) {
    const float magic = value + 12582912.0f;                       // 1.5 * 2^23
    return static_cast<int>(std::bit_cast<std::uint32_t>(magic)) - 0x4b400000;
}

// The image ops the block resampler calls through the table at 0x100ad12e0. Each one works on the caller's
// stride in bytes; the low two bits of a stride are dropped like the original does.
std::uint8_t* Advance(std::uint8_t* base, long stride) {
    return base + static_cast<std::uintptr_t>(stride & ~3L);
}
const std::uint8_t* Advance(const std::uint8_t* base, long stride) {
    return base + static_cast<std::uintptr_t>(stride & ~3L);
}

// 0x1005c75c4: a straight copy of `width` pixels per row (the block is already at map resolution).
void Downsample1(std::uint32_t* dst, long dstStride, const std::uint32_t* src, long srcStride, unsigned width,
                 unsigned height) {
    do {
        std::memcpy(dst, src, static_cast<std::size_t>(width) << 2);
        src = reinterpret_cast<const std::uint32_t*>(Advance(reinterpret_cast<const std::uint8_t*>(src), srcStride));
        dst = reinterpret_cast<std::uint32_t*>(Advance(reinterpret_cast<std::uint8_t*>(dst), dstStride));
        --height;
    } while (height != 0);
}

// 0x1005c74c0: each output pixel is the rounded average of a 2x2 source block.
void Downsample4(std::uint32_t* dst, long dstStride, const std::uint32_t* src, long srcStride, unsigned width,
                 unsigned height) {
    do {
        const std::uint8_t* second = Advance(reinterpret_cast<const std::uint8_t*>(src), srcStride);
        for (unsigned i = 0; i < width; ++i) {
            const std::uint32_t p0 = src[2 * i];
            const std::uint32_t p1 = src[2 * i + 1];
            const std::uint32_t p2 = *reinterpret_cast<const std::uint32_t*>(second + 8 * i);
            const std::uint32_t p3 = *reinterpret_cast<const std::uint32_t*>(second + 8 * i + 4);
            const std::uint32_t rb = ((p0 & 0xff00ff) + (p1 & 0xff00ff) + (p2 & 0xff00ff) + (p3 & 0xff00ff) + 0x20002) &
                                     0x3fc03fc;
            const std::uint32_t g = ((p0 & 0xff00) + (p1 & 0xff00) + (p2 & 0xff00) + (p3 & 0xff00) + 0x200) & 0x3fc00;
            dst[i] = (rb | g) >> 2;
        }
        src = reinterpret_cast<const std::uint32_t*>(
            Advance(reinterpret_cast<const std::uint8_t*>(src), srcStride * 2));
        dst = reinterpret_cast<std::uint32_t*>(Advance(reinterpret_cast<std::uint8_t*>(dst), dstStride));
        --height;
    } while (height != 0);
}

// 0x1005c722c: each output pixel is the rounded average of a 4x4 source block.
void Downsample16(std::uint32_t* dst, long dstStride, const std::uint32_t* src, long srcStride, unsigned width,
                  unsigned height) {
    const long rowStep = srcStride & ~3L;
    do {
        for (unsigned i = 0; i < width; ++i) {
            std::uint32_t rb = 0, g = 0;
            for (unsigned row = 0; row < 4; ++row) {
                const std::uint32_t* rowPtr =
                    reinterpret_cast<const std::uint32_t*>(reinterpret_cast<const std::uint8_t*>(src) +
                                                           static_cast<std::ptrdiff_t>(row) * rowStep);
                for (unsigned col = 0; col < 4; ++col) {
                    const std::uint32_t p = rowPtr[4 * i + col];
                    rb += p & 0xff00ff;
                    g += p & 0xff00;
                }
            }
            dst[i] = (((rb + 0x80008) & 0xff00ff0) | ((g + 0x8000) & 0xff000)) >> 4;
        }
        src = reinterpret_cast<const std::uint32_t*>(Advance(reinterpret_cast<const std::uint8_t*>(src), srcStride * 4));
        dst = reinterpret_cast<std::uint32_t*>(Advance(reinterpret_cast<std::uint8_t*>(dst), dstStride));
        --height;
    } while (height != 0);
}

// Port (phase 14): each output pixel is the rounded average of a source block of 8x8 (shift 3: a 512-cell city on a 64-pixel
// map) or 16x16 pixels (shift 4: a 1024-cell city on one); the original's cities need at most the 4x4 average. The sums of
// 256 pixels stay inside each channel's 16 bits.
void DownsampleSquare(std::uint32_t* dst, long dstStride, const std::uint32_t* src, long srcStride, unsigned width,
                      unsigned height, unsigned shift) {
    const long rowStep = srcStride & ~3L;
    const unsigned side = 1u << shift, bits = shift * 2;
    do {
        for (unsigned i = 0; i < width; ++i) {
            std::uint32_t rb = 0, g = 0;
            for (unsigned row = 0; row < side; ++row) {
                const std::uint32_t* rowPtr =
                    reinterpret_cast<const std::uint32_t*>(reinterpret_cast<const std::uint8_t*>(src) +
                                                           static_cast<std::ptrdiff_t>(row) * rowStep);
                for (unsigned col = 0; col < side; ++col) {
                    const std::uint32_t p = rowPtr[side * i + col];
                    rb += p & 0xff00ff;
                    g += p & 0xff00;
                }
            }
            dst[i] = (((rb + (0x10001u << (bits - 1))) >> bits) & 0xff00ff) | (((g + (0x100u << (bits - 1))) >> bits) & 0xff00);
        }
        src = reinterpret_cast<const std::uint32_t*>(Advance(reinterpret_cast<const std::uint8_t*>(src), srcStride * long(side)));
        dst = reinterpret_cast<std::uint32_t*>(Advance(reinterpret_cast<std::uint8_t*>(dst), dstStride));
        --height;
    } while (height != 0);
}
void Downsample64(std::uint32_t* dst, long dstStride, const std::uint32_t* src, long srcStride, unsigned width, unsigned height) {
    DownsampleSquare(dst, dstStride, src, srcStride, width, height, 3);
}
void Downsample256(std::uint32_t* dst, long dstStride, const std::uint32_t* src, long srcStride, unsigned width, unsigned height) {
    DownsampleSquare(dst, dstStride, src, srcStride, width, height, 4);
}

// 0x1005c761a: every source pixel becomes a 2x2 block (the map is coarser than the city cells).
void Upsample4(std::uint32_t* dst, long dstStride, const std::uint32_t* src, long srcStride, unsigned width,
               unsigned height) {
    const unsigned srcWidth = width >> 1;
    std::uint32_t* second = reinterpret_cast<std::uint32_t*>(Advance(reinterpret_cast<std::uint8_t*>(dst), dstStride));
    unsigned rows = height >> 1;
    do {
        for (unsigned i = 0; i < srcWidth; ++i) {
            const std::uint32_t value = src[i];
            dst[2 * i] = value;
            dst[2 * i + 1] = value;
            second[2 * i] = value;
            second[2 * i + 1] = value;
        }
        src = reinterpret_cast<const std::uint32_t*>(Advance(reinterpret_cast<const std::uint8_t*>(src), srcStride));
        dst = reinterpret_cast<std::uint32_t*>(Advance(reinterpret_cast<std::uint8_t*>(dst), dstStride * 2));
        second = reinterpret_cast<std::uint32_t*>(Advance(reinterpret_cast<std::uint8_t*>(second), dstStride * 2));
        --rows;
    } while (rows != 0);
}

// 0x1005c7691: every source pixel becomes a 4x4 block.
void Upsample16(std::uint32_t* dst, long dstStride, const std::uint32_t* src, long srcStride, unsigned width,
                unsigned height) {
    const unsigned srcWidth = width >> 2;
    std::uint8_t* rowBase = reinterpret_cast<std::uint8_t*>(dst);
    const long rowStep = dstStride & ~3L;
    unsigned rows = height >> 2;
    do {
        for (unsigned row = 0; row < 4; ++row) {
            std::uint32_t* line = reinterpret_cast<std::uint32_t*>(rowBase + static_cast<std::ptrdiff_t>(row) * rowStep);
            for (unsigned i = 0; i < srcWidth; ++i)
                for (unsigned col = 0; col < 4; ++col) line[4 * i + col] = src[i];
        }
        src = reinterpret_cast<const std::uint32_t*>(Advance(reinterpret_cast<const std::uint8_t*>(src), srcStride));
        rowBase = Advance(rowBase, dstStride * 4);
        --rows;
    } while (rows != 0);
}

// 0x1005c6266: copy a size x size image into a buffer, rotated by a quarter-turn count. The mapping the binary
// implements (destination (column, row) reads source at):
//   0: (col, row)   1: (size-1-row, col)   2: (size-1-col, size-1-row)   3: (row, size-1-col)
// Windows 0x007a66f0 (steps from 0x007a65d0): the source steps come from the caller's stride in pixels, which for the
// overlay path is the overlay buffer's own (it may be wider than the map).
void RotateBlt(cIGZBuffer* target, const std::uint32_t* src, int srcStride, unsigned size, int rotation) {
    int stepX, stepY;
    switch (rotation) {
        case 1: stepX = srcStride; stepY = -1; break;
        case 2: stepX = -1; stepY = -srcStride; break;
        case 3: stepX = -srcStride; stepY = 1; break;
        default: stepX = 1; stepY = srcStride; break;
    }
    if (!target->Lock(static_cast<cIGZBuffer::eLockFlags>(kMiniMapLockReadOnly))) return;                       // 0x8040
    std::uint32_t* bits = static_cast<std::uint32_t*>(target->GetColorSurfaceBits());
    const std::uint32_t stride = target->GetColorSurfaceStride();
    if (size != 0) {
        const int last = static_cast<int>(size) - 1;
        const std::ptrdiff_t start =
            -static_cast<std::ptrdiff_t>(((stepX >> 31) & last) * stepX + ((stepY >> 31) & last) * stepY);
        const std::uint32_t* rowStart = src + start;
        for (unsigned row = 0; row < size; ++row) {
            const std::uint32_t* p = rowStart;
            for (unsigned col = 0; col < size; ++col) {
                bits[col] = *p | 0xff000000u;
                p += stepX;
            }
            bits = reinterpret_cast<std::uint32_t*>(reinterpret_cast<std::uint8_t*>(bits) + stride);
            rowStart += stepY;
        }
    }
    target->Unlock(static_cast<cIGZBuffer::eLockFlags>(kMiniMapLockReadOnly));
}

// The image-op table indexed by zoomShift + 2 (0x100ad12e0).
using ImageOp = void (*)(std::uint32_t*, long, const std::uint32_t*, long, unsigned, unsigned);
ImageOp ImageOpForShift(int shift) {
    switch (shift) {
        case -2: return &Upsample16;
        case -1: return &Upsample4;
        case 0: return &Downsample1;
        case 1: return &Downsample4;
        case 2: return &Downsample16;
        case 3: return &Downsample64;   // port: 512-cell cities on a 64-pixel map
        case 4: return &Downsample256;  // port: 1024-cell cities on one
        default: return nullptr;
    }
}

// The rotation a minimap row/column pair reads from a source image with `stride` pixels per row:
// destination (column, row) reads source at base + column * stepX + row * stepY.
void RotationSteps(int rotation, int size, int stride, int& base, int& stepX, int& stepY) {
    switch (rotation) {
        case 1: base = size - 1; stepX = stride; stepY = -1; break;
        case 2: base = (size - 1) + (size - 1) * stride; stepX = -1; stepY = -stride; break;
        case 3: base = (size - 1) * stride; stepX = -stride; stepY = 1; break;
        default: base = 0; stepX = 1; stepY = stride; break;
    }
}

// Inlined in GZPaint in the original; the table is the anonymous namespace's ditherMat at 0x100a25290.
constexpr std::uint32_t kDitherMatrix[16] = {0x0000000, 0x8000000, 0x2000000, 0xa000000, 0xc000000, 0x4000000,
                                             0xe000000, 0x6000000, 0x3000000, 0xb000000, 0x1000000, 0x9000000,
                                             0xf000000, 0x7000000, 0xd000000, 0x5000000};

int Rotation(IMiniMapHost* host) {   // the city's on the simulation thread
    IMiniMapRenderer* renderer = host ? host->Renderer() : nullptr;
    IMiniMapCameraControl* cameraControl = renderer ? renderer->CameraControl() : nullptr;
    return cameraControl ? cameraControl->Rotation() : 0;
}

}  // namespace

IMiniMapHost* MiniMapHost() { return g_host; }
void SetMiniMapHost(IMiniMapHost* host) { g_host = host; }

// ---------------------------------------------------------------------------------------------------------------
// cTZMap: the picture the terrain/zone build works in (+0x1a8).
// ---------------------------------------------------------------------------------------------------------------
bool cMiniMapCity::cTZMap::Init(int width, int height) {   // 0x1005c5b3a
    if (pixels) {
        if (this->width == width && this->height == height) return true;
        delete[] pixels;
    }
    pixels = nullptr;
    this->width = width;
    this->height = height;
    pixels = new std::uint32_t[static_cast<std::size_t>(width) * static_cast<std::size_t>(height)];
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Construction / destruction / the interfaces
// ---------------------------------------------------------------------------------------------------------------
cSC4WinMiniMap::cSC4WinMiniMap(cIGZWinMgr* mgr) : cGZWin(mgr), city_(new cMiniMapCity) {   // 0x1005c4664
    city_->window = this;
    // The original leaves +0x18c (the zoom shift) alone until InitTZMap; the port defaults it to 0.
}

cSC4WinMiniMap::~cSC4WinMiniMap() {   // 0x1005c474c
    if (overlayBuffer_) {
        overlayBuffer_->Release();
        overlayBuffer_ = nullptr;
    }
    if (mapBuffer_) {
        mapBuffer_->Release();
        mapBuffer_ = nullptr;
    }
}

bool cSC4WinMiniMap::QueryInterface(std::uint32_t iid, void** out) {   // 0x1005c48c6
    if (iid == kMiniMapIID) {                                          // 0xca318385: the +0x150 view
        *out = static_cast<cISC4WinMiniMap*>(this);
        cGZWin::AddRef();
        return true;
    }
    if (iid == 0xe98b2f57 || iid == kGZIID_cIGZUnknown || iid == kGZIID_cIGZWin) {
        *out = static_cast<cIGZWin*>(this);
        cGZWin::AddRef();
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------------------------------------------
// Life cycle
// ---------------------------------------------------------------------------------------------------------------
bool cSC4WinMiniMap::Init() {   // 0x1005c4946
    if (get_init_flag()) return true;
    IMiniMapHost* host = MiniMapHost();
    cIGZBuffer* buffer = host ? host->CreateBuffer() : nullptr;
    if (mapBuffer_) {
        mapBuffer_->Release();
        mapBuffer_ = nullptr;
    }
    if (!buffer) return false;
    mapBuffer_ = buffer;
    if (!buffer->Init(static_cast<std::uint32_t>(mapSize_), static_cast<std::uint32_t>(mapSize_),
                      cGZBufferColorType{kBufferColorARGB8888, 32})) {
        mapBuffer_ = nullptr;
        buffer->Release();
        return false;
    }
    if (buffer->Lock(static_cast<cIGZBuffer::eLockFlags>(kMiniMapLockReadWrite))) {
        const std::uint32_t color = buffer->ConvertRGBValueToNative(100, 100, 0x7f);
        buffer->Fill(color, nullptr);
        buffer->Unlock(static_cast<cIGZBuffer::eLockFlags>(kMiniMapLockReadWrite));
    }
    if (!cGZWin::Init()) {
        Shutdown();
        return false;
    }
    if (cIGZMessageServer2* server = host ? host->MessageServer() : nullptr) {
        cIGZMessageTarget2* target = static_cast<cIGZMessageTarget2*>(this);
        server->AddNotification(&*city_, kMiniMapMsgTerrainChanged1);
        server->AddNotification(&*city_, kMiniMapMsgTerrainChanged2);
        server->AddNotification(&*city_, kMiniMapMsgTerrainChanged3);
        server->AddNotification(&*city_, kMiniMapMsgRectInvalid);
        server->AddNotification(target, kMiniMapMsgCameraZoomRotationDone);
        server->AddNotification(target, kMiniMapMsgCameraTargetDone);
        server->AddNotification(target, kMiniMapMsgCityInit);
        server->AddNotification(target, kMiniMapMsgCityShutdown);
        server->AddNotification(target, kMiniMapMsgReloadTunables);
    }
    WithCity([](cMiniMapCity& city) {
        std::memset(city.terrainRamp, 0, sizeof(city.terrainRamp));
        std::memset(city.waterRamp, 0, sizeof(city.waterRamp));
    });
    SetDefaultZoneColor(0xe57300);   // vslot 0x4e0
    SetZoneColor(1, 0xec00);
    SetZoneColor(2, 0xec00);
    SetZoneColor(3, 0xec00);
    SetZoneColor(4, 0x7979ff);
    SetZoneColor(5, 0x7979ff);
    SetZoneColor(6, 0x7979ff);
    SetZoneColor(7, 0xc7bc00);
    SetZoneColor(8, 0xc7bc00);
    SetZoneColor(9, 0xc7bc00);
    LoadTunableValues();
    OnCityInit();
    return true;
}

bool cSC4WinMiniMap::Shutdown() {   // 0x1005c4e66
    if (get_init_flag()) {
        if (wanted_ != 0) Want(0);
        city_->open = false;
        // Behind what waits, and also when the city is left and that is dropped: the steps' list holds the city's part by its address.
        city_->AddRef();
        platform::CityCall([held = std::shared_ptr<cMiniMapCity>(&*city_, [](cMiniMapCity* city) { city->Stop(); city->Release(); })] {});
        if (IMiniMapHost* host = MiniMapHost()) {
            if (cIGZMessageServer2* server = host->MessageServer()) {
                cIGZMessageTarget2* target = static_cast<cIGZMessageTarget2*>(this);
                server->RemoveNotification(target, kMiniMapMsgReloadTunables);
                server->RemoveNotification(target, kMiniMapMsgCityShutdown);
                server->RemoveNotification(target, kMiniMapMsgCityInit);
                server->RemoveNotification(target, kMiniMapMsgCameraZoomRotationDone);
                server->RemoveNotification(target, kMiniMapMsgCameraTargetDone);
                server->RemoveNotification(&*city_, kMiniMapMsgRectInvalid);
                server->RemoveNotification(&*city_, kMiniMapMsgTerrainChanged3);
                server->RemoveNotification(&*city_, kMiniMapMsgTerrainChanged2);
                server->RemoveNotification(&*city_, kMiniMapMsgTerrainChanged1);
            }
        }
        if (mapBuffer_) {
            mapBuffer_->Shutdown();
            mapBuffer_->Release();
            mapBuffer_ = nullptr;
        }
        cGZWin::Shutdown();
    }
    return true;
}

void cSC4WinMiniMap::LoadTunableValues() {
    WithCity([](cMiniMapCity& city) { city.LoadTunableValues(); });
}

void cMiniMapCity::LoadTunableValues() {   // 0x1005c4c5c
    IMiniMapHost* host = MiniMapHost();
    IMiniMapRamp* terrain = host ? host->FindRamp(kMiniMapTerrainRampProperty) : nullptr;
    if (terrain) {
        if (host) host->InterpolateRamp(terrainRamp, 0x100, terrain->Data(), terrain->Count());
        for (std::uint32_t& entry : terrainRamp) entry &= 0xffffff;   // alpha cleared, the shade supplies it
    }
    IMiniMapRamp* water = host ? host->FindRamp(kMiniMapWaterRampProperty) : nullptr;
    if (water && host) host->InterpolateRamp(waterRamp, 0x100, water->Data(), water->Count());
    InvalidateTZMap();   // ... = *(u16*)(this + 0x185) = 0x101
}

void cSC4WinMiniMap::OnCityInit() {   // 0x1005c4dbc
    if (cityInitialised_) return;
    IMiniMapHost* host = MiniMapHost();
    if (!host) return;
    cityInitialised_ = true;
    city_->open = true;
    WithCity([mapSize = mapSize_](cMiniMapCity& city) { city.Start(mapSize); });
    citySizeX_ = host->CitySizeX();
    citySizeZ_ = host->CitySizeZ();
    host->AddTickNotification(static_cast<cIGZMessageTarget2*>(this));
    WithCity([](cMiniMapCity& city) { city.Listen(); });
}

void cMiniMapCity::Start(int mapSize) {
    if (!open) return;
    started = true;
    InitTZMap(mapSize);
    IMiniMapHost* host = MiniMapHost();
    cityCellsX = host->CityCellCountX();
    cityCellsZ = host->CityCellCountZ();
    const long bits = static_cast<long>(cityCellsX) * static_cast<long>(cityCellsZ) * 2;
    cellFlags.resize(static_cast<std::size_t>((bits + 0x1f) >> 5));
}

void cMiniMapCity::Listen() {
    if (!open) return;
    HookOccupantMessages();
    if (platform::CityHasSteps()) MiniMapHost()->SetStepTick(this, true);
}

void cMiniMapCity::Stop() {
    UnhookOccupantMessages();
    if (IMiniMapHost* host = MiniMapHost()) host->SetStepTick(this, false);
}

void cSC4WinMiniMap::OnCityShutdown() {   // 0x1005c568a
    if (!cityInitialised_) return;
    if (wanted_ != 0) Want(0);
    city_->open = false;
    city_->UnhookOccupantMessages();
    if (IMiniMapHost* host = MiniMapHost()) {
        host->RemoveTickNotification(static_cast<cIGZMessageTarget2*>(this));
        host->SetStepTick(&*city_, false);
    }
    shown_.reset();
    city_->DropPicture();
    city_->started = cityInitialised_ = false;
    city_->cityCellsX = 0;   // the original clears the qword at +0x168 (the two cell counts)
    city_->cityCellsZ = 0;
    citySizeX_ = citySizeZ_ = 0;
}

void cMiniMapCity::HookOccupantMessages() {   // 0x1005c5acc
    platform::AssertCityOwner("the mini map's messages");
    if (occupantMessagesHooked || !started) return;
    if ((flags & 2) != 0) {
        if (IMiniMapHost* host = MiniMapHost()) {
            if (cIGZMessageServer2* server = host->MessageServer()) {
                server->AddNotification(this, kMiniMapMsgOccupantInserted);
                server->AddNotification(this, kMiniMapMsgOccupantRemoved);
            }
        }
    }
    occupantMessagesHooked = true;
}

void cMiniMapCity::UnhookOccupantMessages() {   // 0x1005c4f76
    platform::AssertCityOwner("the mini map's messages");
    if (!occupantMessagesHooked) return;
    if ((flags & 2) != 0) {
        if (IMiniMapHost* host = MiniMapHost()) {
            if (cIGZMessageServer2* server = host->MessageServer()) {
                server->RemoveNotification(this, kMiniMapMsgOccupantInserted);
                server->RemoveNotification(this, kMiniMapMsgOccupantRemoved);
            }
        }
    }
    occupantMessagesHooked = false;
}

// ---------------------------------------------------------------------------------------------------------------
// Geometry
// ---------------------------------------------------------------------------------------------------------------
void cSC4WinMiniMap::SetArea(int l, int t, int r, int b) {   // 0x1005c4fda
    cGZWin::SetArea(l, t, r, b);
    unsigned size = static_cast<unsigned>(std::min(r - l, b - t));
    unsigned power = size;
    while (size != 0) {   // largest power of two <= size
        power = size;
        size = (power - 1) & power;
    }
    mapSize_ = static_cast<int>(power);
    // Quirk kept: OnCityInit only does work while the city is not initialised, and this call only happens once
    // the terrain map exists, i.e. after OnCityInit has set the flag (0x1005c5019).
    if (cityInitialised_) OnCityInit();
}

// Port: the point is of the map as it is seen, with the drawing's rotation; the ground there is the city's, and so is the camera that goes to it.
void cSC4WinMiniMap::CenterOnMapPoint(int x, int y) {   // 0x1005c506e
    IMiniMapHost* host = MiniMapHost();
    if (!host) return;
    IMiniMapRenderer* renderer = host->Renderer();
    IMiniMapCameraControl* camera = renderer ? renderer->CameraControl() : nullptr;
    if (!camera) return;
    const int rotation = camera->Rotation();   // camera control +0x114
    const float ax = static_cast<float>(x) / static_cast<float>(GetW()) - 0.5f;
    const float by = static_cast<float>(y) / static_cast<float>(GetH()) - 0.5f;
    // Windows 0x007a72b0: map point -> world, the inverse of the view rectangle's mapping in GZPaint
    float u = ax, v = by;
    if ((rotation & 1) != 0) {
        u = -by;
        v = ax;
    }
    if ((rotation & 2) != 0) {
        u = -u;
        v = -v;
    }
    u = std::min(u + 0.5f, 1.0f);
    u = std::max(u, 0.0f);
    v = std::min(v + 0.5f, 1.0f);
    v = std::max(v, 0.0f);
    platform::CityCall([x, y, u, v, rotation, w = GetW(), h = GetH()] {
        IMiniMapHost* host = MiniMapHost();
        IMiniMapRenderer* renderer = host ? host->Renderer() : nullptr;
        IMiniMapCameraControl* camera = renderer ? renderer->CameraControl() : nullptr;
        if (!camera) return;
        cS3DVector3 position;
        position.x = host->CitySizeX() * u;
        position.z = host->CitySizeZ() * v;
        position.y = 0.0f;
        if (IMiniMapTerrain* terrain = host->Terrain()) position.y = terrain->Altitude(position.x, position.z);
        static const bool trace = std::getenv("SC4_MINIMAPDEBUG") != nullptr;   // dev switch: where a map click sends the camera
        if (trace)
            std::fprintf(stderr, "minimap: click %d,%d of %dx%d rotation %d -> target %.0f %.0f (city %.0f %.0f)\n", x, y, w, h,
                         rotation, position.x, position.z, host->CitySizeX(), host->CitySizeZ());
        camera->SetViewTargetPosition(position);
    });
}

bool cSC4WinMiniMap::GZOnMouseDownL(int x, int y, std::uint32_t) {   // 0x1005c5048
    CenterOnMapPoint(x, y);
    dragging_ = true;
    GZSetCapture();
    return true;
}

bool cSC4WinMiniMap::GZOnMouseUpL(int, int, std::uint32_t) {   // 0x1005c520e
    dragging_ = false;
    GZReleaseCapture();
    return true;
}

bool cSC4WinMiniMap::GZOnMouseMove(int x, int y, std::uint32_t) {   // 0x1005c5222
    if (dragging_) CenterOnMapPoint(x, y);
    return true;
}

bool cSC4WinMiniMap::GZOnMouseEnter(cIGZWin*) {   // 0x1005c5238
    dragging_ = false;
    return true;
}

bool cSC4WinMiniMap::GZOnMouseExit(cIGZWin*) {   // 0x1005c5248
    dragging_ = false;
    return true;
}

bool cSC4WinMiniMap::GZOnMouseDownR(int, int, std::uint32_t) { return true; }   // 0x1005c5258

void cMiniMapCity::InvalidateTZMap() {
    platform::AssertCityOwner("the mini map's picture");
    std::fill(std::begin(dirtyBlocks), std::end(dirtyBlocks), ~std::uint64_t{0});
    terrainDirty = true;
    needsUpdate = true;
}

void cMiniMapCity::InvalidateTZMapRect(const cRZRect& rect) {   // 0x1005c56ea
    int x0 = rect.left >> 4, x1 = rect.right >> 4;
    int y0 = rect.top >> 4, y1 = rect.bottom >> 4;
    const int lastBlock = CityTableSide() / 16 - 1;   // the original's 15 (256 cells); 31 in a 512-cell city, 63 in a 1024-cell one
    if (x1 > lastBlock) x1 = lastBlock;
    if (y1 > lastBlock) y1 = lastBlock;
    // The original clamps only the far edges and indexes with the near ones as they are (0x1005c56ea); a
    // negative rectangle corner would read before dirtyBlocks, so the port drops such blocks.
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) dirtyBlocks[y] |= std::uint64_t{1} << (x & 63);
    terrainDirty = true;
    needsUpdate = true;
}

void cMiniMapCity::InitTZMap(int mapSize) {   // 0x1005c5a08
    IMiniMapHost* host = MiniMapHost();
    if (!host) return;
    const int cellsX = host->CityCellCountX();
    const int cellsZ = host->CityCellCountZ();
    if (cellsX < 1 || cellsZ < 1) return;
    map.Init(mapSize, mapSize);
    zoomShift = 0;
    if (cellsX > mapSize) {
        int shift = 0;
        int value = cellsX;
        do {
            value >>= 1;
            ++shift;
        } while (value > mapSize);
        zoomShift = shift;
    } else if (cellsX < mapSize) {
        int shift = 0;
        int value = cellsX;
        do {
            value += value;
            --shift;
        } while (value < mapSize);
        zoomShift = shift;
    }
    InvalidateTZMap();
    sinceMs_ = kMiniMapTickPeriodMs;   // the next step makes the picture
}

// ---------------------------------------------------------------------------------------------------------------
// Zone colours and flags
// ---------------------------------------------------------------------------------------------------------------
template <class Call>
void cSC4WinMiniMap::WithCity(Call call) {
    if (platform::OwnsCityLock()) return call(*city_);
    platform::CityCall([city = city_, call] { call(*city); });
}

void cSC4WinMiniMap::SetDefaultZoneColorToTrans() {   // 0x1005c5842
    WithCity([](cMiniMapCity& city) { std::fill(city.zoneColors.begin(), city.zoneColors.end(), 0u); });
}

void cSC4WinMiniMap::SetDefaultZoneColor(std::uint32_t color) {   // 0x1005c58d4
    WithCity([opaque = color | 0xff000000](cMiniMapCity& city) {
        std::fill(city.zoneColors.begin(), city.zoneColors.end(), opaque);
        city.zoneColors[0] = 0;   // zone 0 ("none") stays transparent
    });
}

void cSC4WinMiniMap::SetZoneColor(std::uint32_t index, std::uint32_t color) {   // 0x1005c5956
    if (index >= kMiniMapZoneColorCount) return;
    WithCity([index, color](cMiniMapCity& city) { city.zoneColors[index] = color == 0 ? 0u : (color | 0xff000000); });
}

std::uint32_t cSC4WinMiniMap::SetFlags(std::uint32_t mask, std::uint32_t value) {   // 0x1005c599a
    flags_ = (~mask & flags_) ^ value;
    WithCity([mask, value](cMiniMapCity& city) { city.SetFlags(mask, value); });
    if (wanted_ != 0) Want(wanted_);   // a picture on its way has the zones of before
    composes_ = true;
    return flags_;
}

void cMiniMapCity::SetFlags(std::uint32_t mask, std::uint32_t value) {
    const std::uint32_t next = (~mask & flags) ^ value;
    // The original stops the network messages here until its next picture, and misses a road of that time (Windows 0x007a7770, 0x007a8640).
    // Port: with the steps they stop only while no network is drawn, and what is known of the cells is then read anew.
    const bool steps = platform::CityHasSteps();
    if (!steps || ((flags ^ next) & 2) != 0) UnhookOccupantMessages();
    flags = next;
    if (steps && !occupantMessagesHooked) {
        std::fill(cellFlags.begin(), cellFlags.end(), 0u);
        HookOccupantMessages();
    }
    InvalidateTZMap();
}

void cSC4WinMiniMap::Want(int mapSize, bool paint) {
    pictures_.Cancel();
    wanted_ = mapSize;
    platform::CityCall([city = city_, mapSize, ask = pictures_.Now()] { city->Want(mapSize, ask); }, paint);
}

void cMiniMapCity::Want(int mapSize, const platform::CityToken::Ask& ask) {
    platform::AssertCityOwner("the mini map's picture");
    wanted = mapSize;
    ask_ = ask;
    needsUpdate = true;
    sinceMs_ = kMiniMapTickPeriodMs;
}

void cSC4WinMiniMap::SetOverlay(cIGZBuffer* overlay) {   // 0x1005c57a6
    if (overlayBuffer_ != overlay) {
        if (overlay) overlay->AddRef();
        cIGZBuffer* previous = overlayBuffer_;
        overlayBuffer_ = overlay;
        if (previous) previous->Release();
    }
    composes_ = true;
}

// ---------------------------------------------------------------------------------------------------------------
// Messages
// ---------------------------------------------------------------------------------------------------------------
platform::TurnNeeds::Need cSC4WinMiniMap::Needs(cIGZMessage2* message) const {
    const std::uint32_t type = message->GetType();   // a view's two come with the copy (native::CopyViewForWindows)
    return type == kMiniMapMsgCameraZoomRotationDone || type == kMiniMapMsgCameraTargetDone ? Need::Free : Need::Now;
}

bool cSC4WinMiniMap::DoMessage(cIGZMessage2* message) {   // 0x1005c5260
    const std::uint32_t type = message->GetType();
    const platform::ShowScope shown(type != kMiniMapMsgCityInit);   // Update is the step that copies
    cIGZMessage2Standard* standard = static_cast<cIGZMessage2Standard*>(message);
    switch (type) {
        case kMiniMapMsgTick: {
            if (DropHidden()) return true;
            const float elapsed = std::bit_cast<float>(static_cast<std::uint32_t>(standard->GetData3()));
            tickAccumulator_ += elapsed;
            if (tickAccumulator_ > kMiniMapTickPeriodMs) {
                tickAccumulator_ = 0.0f;
                Update();
                if ((flags_ & 0x10) != 0) {
                    IMiniMapHost* host = MiniMapHost();
                    IMiniMapSituation* situation = host ? host->CitySituationManager() : nullptr;
                    if (situation && situation->HasActiveSituation()) repaintRequested_ = true;
                }
            }
            if (repaintRequested_) {
                InvalidateSelfAndParents();
                repaintRequested_ = false;
            }
            return true;
        }
        case kMiniMapMsgCameraZoomRotationDone: {
            // Windows 0x007a8ea0: void1 / void2 = the old / new {zoom, rotation}. A new rotation rebuilds the picture
            // (its shading follows the turned light); an unchanged zoom needs no repaint.
            const auto* before = static_cast<const std::int32_t*>(standard->GetVoid1());
            const auto* after = static_cast<const std::int32_t*>(standard->GetVoid2());
            if (before && after) {
                if (before[1] != after[1] && platform::OwnsCityLock()) city_->InvalidateTZMap();   // port: a step sees it itself
                if (before[0] == after[0]) return true;
            }
            repaintRequested_ = true;
            return true;
        }
        case kMiniMapMsgCameraTargetDone:
            repaintRequested_ = true;
            return true;
        case kMiniMapMsgReloadTunables:
            if (static_cast<std::uint32_t>(standard->GetData1()) == kMiniMapTunableGroup &&
                static_cast<std::uint32_t>(standard->GetData2()) == kMiniMapTunableInstance)
                LoadTunableValues();
            return true;
        case kMiniMapMsgCityInit:
            OnCityInit();
            Update();
            InvalidateSelfAndParents();
            return true;
        case kMiniMapMsgCityShutdown:
            OnCityShutdown();
            return true;
        default:
            return false;
    }
}

bool cMiniMapCity::QueryInterface(std::uint32_t iid, void** out) {
    if (!out || iid != 0x452294aa) return false;
    *out = static_cast<cIGZMessageTarget2*>(this);
    AddRef();
    return true;
}
std::uint32_t cMiniMapCity::Release() {
    const std::uint32_t left = --refs_;
    if (left == 0) delete this;
    return left;
}

bool cMiniMapCity::DoMessage(cIGZMessage2* message) {
    const std::uint32_t type = message->GetType();
    cIGZMessage2Standard* standard = static_cast<cIGZMessage2Standard*>(message);
    platform::AssertCityOwner("the mini map's picture");
    switch (type) {
        case kMiniMapMsgTick:   // port: SetStepTick's
            if (platform::CityLockData().stepsHere) Step(std::bit_cast<float>(static_cast<std::uint32_t>(standard->GetData3())));
            return true;
        case kMiniMapMsgTerrainChanged1:
        case kMiniMapMsgTerrainChanged2:
        case kMiniMapMsgTerrainChanged3: {
            const std::uint64_t data1 = standard->GetData1();
            const std::uint64_t data2 = standard->GetData2();
            cRZRect rect;
            rect.left = static_cast<std::int32_t>(data1 >> 16);
            rect.top = static_cast<std::int32_t>(data2 >> 16);
            rect.right = static_cast<std::int32_t>(static_cast<std::uint16_t>(data1));
            rect.bottom = static_cast<std::int32_t>(static_cast<std::uint16_t>(data2));
            InvalidateTZMapRect(rect);
            return true;
        }
        case kMiniMapMsgRectInvalid: {
            const auto* rect = static_cast<const cRZRect*>(standard->GetVoid2());
            if (rect) InvalidateTZMapRect(*rect);
            return true;
        }
        case kMiniMapMsgOccupantInserted:
        case kMiniMapMsgOccupantRemoved: {
            cIGZUnknown* object = static_cast<cIGZUnknown*>(standard->GetVoid1());
            const std::uint32_t occupantType = static_cast<std::uint32_t>(standard->GetData3());
            if (object && occupantType == kMiniMapNetworkOccupantType) {   // the message keeps it alive, and its cell does not change
                IMiniMapHost* host = MiniMapHost();
                int cellX = 0, cellZ = 0;
                if (host && host->NetworkOccupantCell(object, cellX, cellZ) &&
                    static_cast<std::uint32_t>(cellX) < static_cast<std::uint32_t>(cityCellsX) &&
                    static_cast<std::uint32_t>(cellZ) < static_cast<std::uint32_t>(cityCellsZ)) {
                    const std::uint32_t cell =
                        static_cast<std::uint32_t>(cellZ) * static_cast<std::uint32_t>(cityCellsX) +
                        static_cast<std::uint32_t>(cellX);
                    const unsigned shift = (cell * 2) & 0x1e;
                    if (cell / 16 < cellFlags.size()) {
                        std::uint32_t& word = cellFlags[cell / 16];
                        // rotate_left(0xfffffffe, shift): clear the "queried" bit of the cell's pair, keep the rest
                        word &= shift == 0 ? 0xfffffffeu
                                           : ((0xfffffffeu << shift) | (0xfffffffeu >> (32 - shift)));
                    }
                    if (type == kMiniMapMsgOccupantRemoved) {
                        InvalidateTZMapRect(cRZRect{cellX, cellZ, cellX, cellZ});
                    } else {
                        needsUpdate = true;
                    }
                }
            }
            return true;
        }
        default:
            return false;
    }
}

void cMiniMapCity::DropPicture() {
    delete[] map.pixels;
    map.pixels = nullptr;
}

std::shared_ptr<const cMiniMapCity::Picture> cMiniMapCity::Copy() const {
    return std::make_shared<const Picture>(Picture{{map.pixels, map.pixels + std::size_t(map.width) * std::size_t(map.height)}, map.width, rotation_});
}

void cMiniMapCity::Step(float elapsedMs) {
    if (wanted == 0) return DropPicture();
    if (!map.pixels || map.width != wanted) InitTZMap(wanted);   // the first one comes at once
    if (!map.pixels) return;
    const int rotation = Rotation(MiniMapHost());
    if (rotation != rotation_) InvalidateTZMap();
    sinceMs_ += elapsedMs;
    if (!needsUpdate || sinceMs_ < kMiniMapTickPeriodMs) return;
    Build(wanted, rotation);
    sinceMs_ = 0;
    platform::ToolReplyQueue().Make([ask = ask_, window = window, picture = Copy()] {
        if (ask.Lives()) window->Show(picture);
    });
}

// ---------------------------------------------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------------------------------------------
bool cSC4WinMiniMap::DropHidden() {
    for (cIGZWin* window = this; window != nullptr; window = window->GetParentWin()) {
        if (window->IsVisible()) continue;   // the minimap is hidden: drop the picture until it returns
        if (wanted_ != 0) Want(0);
        shown_.reset();
        if (platform::TickHasCity()) city_->DropPicture();   // port: else the step does
        return true;
    }
    return false;
}

void cSC4WinMiniMap::Update() {   // 0x1005c5ba4
    // Port: the map's own pixels are its copy of the city: what changed since the last one, in one go, and nothing while the map is hidden.
    const platform::ShowScope city(false);
    if (DropHidden()) return;
    if (!platform::TickHasCity()) {   // port: the steps make the picture; here only what is laid over it changes
        if (composes_ && shown_) Show(shown_);
        return;
    }
    if (!city_->map.pixels && wanted_ != 0) city_->InitTZMap(mapSize_);   // port: a dialog's frames, where no step comes
    if (!city_->map.pixels) return;
    if (!city_->needsUpdate && !composes_) return;
    IMiniMapHost* host = MiniMapHost();
    if (!host) return;
    const int rotation = Rotation(host);
    if (overlayBuffer_ == nullptr || (flags_ & 8) == 0) city_->Build(mapSize_, rotation);
    if (wanted_ != 0) shown_ = city_->Copy();
    Compose(city_->map.pixels, city_->map.width, rotation);
    city_->needsUpdate = false;
    InvalidateSelfAndParents();
    repaintRequested_ = false;
    city_->HookOccupantMessages();
}

void cSC4WinMiniMap::Show(std::shared_ptr<const cMiniMapCity::Picture> picture) {
    shown_ = std::move(picture);
    if (shown_->size < mapSize_) return;   // no window of a map is known to change its size while it is open
    Compose(shown_->pixels.data(), shown_->size, shown_->rotation);
    InvalidateSelfAndParents();
    repaintRequested_ = false;
}

void cMiniMapCity::Build(int mapSize, int rotation) {
    IMiniMapHost* host = MiniMapHost();
    const int cellsX = host->CityCellCountX();
    const int cellsZ = host->CityCellCountZ();
    rotation_ = rotation;
    if (terrainDirty) UpdateTerrainAndZoneMap(mapSize);
    if ((flags & 2) != 0) {
        // Occupant pass: paint a network colour on every cell that holds a surface-network occupant and
        // cache the answer in the per-cell flag vector.
        IMiniMapOccupantQuery* query = host->CreateSurfaceNetworkOccupantQuery();
        std::uint32_t* pixels = map.pixels;
        int index = 0;
        for (int z = 0; z < cellsZ; ++z) {
            for (int x = 0; x < cellsX; ++x, ++index) {
                const std::uint32_t cell = static_cast<std::uint32_t>(index);
                const std::size_t wordIndex = cell / 16;
                if (wordIndex >= cellFlags.size()) continue;
                const unsigned shift = (cell * 2) & 0x1e;
                const std::uint32_t queriedBit = 1u << shift;
                const std::uint32_t occupiedBit = queriedBit << 1;
                std::uint32_t& word = cellFlags[wordIndex];
                if ((word & queriedBit) == 0) {
                    cIGZUnknown* occupant = nullptr;
                    word &= ~occupiedBit;
                    if (query != nullptr && query->GetFirstOccupant(x, z, occupant)) {
                        word |= occupiedBit;
                        occupant->Release();
                    }
                    word |= queriedBit;
                }
                if ((word & occupiedBit) != 0) {
                    const int shiftDown = zoomShift + 4;
                    const int pixelX = (x << 4) >> shiftDown;
                    const int pixelY = ((z << 4) >> shiftDown) * map.width;
                    pixels[pixelY + pixelX] = kMiniMapNetworkCellColor;
                }
            }
        }
        if (query) query->Release();
    }
    needsUpdate = false;
}

void cSC4WinMiniMap::Compose(const std::uint32_t* pixels, int width, int rotation) {
    composes_ = false;
    if (overlayBuffer_ != nullptr && (flags_ & 8) != 0) {
        // The overlay replaces the picture: rotate-blit its pixels straight into the map buffer.
        if (overlayBuffer_->Lock(static_cast<cIGZBuffer::eLockFlags>(kMiniMapLockReadOnly))) {
            const auto* overlayBits = static_cast<const std::uint32_t*>(overlayBuffer_->GetColorSurfaceBits());
            const std::uint32_t overlayStride = overlayBuffer_->GetColorSurfaceStride() >> 2;
            if (mapBuffer_)
                RotateBlt(mapBuffer_, overlayBits, static_cast<int>(overlayStride), static_cast<unsigned>(mapSize_),
                          rotation);
            overlayBuffer_->Unlock(static_cast<cIGZBuffer::eLockFlags>(kMiniMapLockReadOnly));
        }
    } else {
        if (mapBuffer_) {
            if (overlayBuffer_ == nullptr) {
                RotateBlt(mapBuffer_, pixels, width, static_cast<unsigned>(mapSize_), rotation);
            } else if (overlayBuffer_->Lock(static_cast<cIGZBuffer::eLockFlags>(kMiniMapLockReadOnly))) {
                // Composite the overlay over the terrain picture into the map buffer (the original locks both
                // buffers and applies the same rotation mapping to each source).
                const auto* overlayBits = static_cast<const std::uint32_t*>(overlayBuffer_->GetColorSurfaceBits());
                const int overlayStride = static_cast<int>(overlayBuffer_->GetColorSurfaceStride() >> 2);
                if (mapBuffer_->Lock(static_cast<cIGZBuffer::eLockFlags>(kMiniMapLockReadOnly))) {
                    auto* dstBits = static_cast<std::uint32_t*>(mapBuffer_->GetColorSurfaceBits());
                    const std::uint32_t dstStride = mapBuffer_->GetColorSurfaceStride();
                    if (mapSize_ > 0) {
                        int tzBase, tzStepX, tzStepY;
                        int ovBase, ovStepX, ovStepY;
                        RotationSteps(rotation, mapSize_, width, tzBase, tzStepX, tzStepY);
                        RotationSteps(rotation, mapSize_, overlayStride, ovBase, ovStepX, ovStepY);
                        std::uint8_t* rowBytes = reinterpret_cast<std::uint8_t*>(dstBits);
                        for (int row = 0; row < mapSize_; ++row) {
                            auto* out = reinterpret_cast<std::uint32_t*>(rowBytes);
                            for (int col = 0; col < mapSize_; ++col) {
                                const std::uint32_t overlayPixel = overlayBits[ovBase + col * ovStepX + row * ovStepY];
                                const std::uint32_t terrainPixel = pixels[tzBase + col * tzStepX + row * tzStepY];
                                const std::uint32_t alpha = overlayPixel >> 24;
                                const std::uint32_t inverse = 0x100 - alpha;
                                std::uint32_t r = ((((terrainPixel & 0xff0000) * inverse + 0x800000) >> 8) +
                                                   (overlayPixel & 0xff0000)) & 0x1ff0000;
                                std::uint32_t g = ((((terrainPixel & 0xff00) * inverse + 0x8000) >> 8) +
                                                   (overlayPixel & 0xff00)) & 0x7ff00;
                                std::uint32_t b = (((terrainPixel & 0xff) * inverse + 0x80) >> 8) + (overlayPixel & 0xff);
                                if (r > 0xff0000) r = 0xff0000;
                                if (g > 0xff00) g = 0xff00;
                                if (b > 0xff) b = 0xff;
                                out[col] = r | g | b | 0xff000000u;
                            }
                            rowBytes += dstStride;
                        }
                    }
                    mapBuffer_->Unlock(static_cast<cIGZBuffer::eLockFlags>(kMiniMapLockReadOnly));
                }
                overlayBuffer_->Unlock(static_cast<cIGZBuffer::eLockFlags>(kMiniMapLockReadOnly));
            }
        }
    }
}

void cMiniMapCity::UpdateTerrainAndZoneMap(int mapSize) {   // 0x1005c637a
    IMiniMapHost* host = MiniMapHost();
    IMiniMapTerrain* terrain = host ? host->Terrain() : nullptr;
    if (!terrain) return;
    const int cellsX = terrain->CellCountX();
    const int cellsZ = terrain->CellCountZ();
    const float seaLevel = terrain->SeaLevel();
    const int rotation = Rotation(host);
    // The light direction is the rotated (-1, 1, -1) / sqrt(3); note the X coefficient is scaled by 63.75
    // while both other terms use 36.80608 (0x1005c63ff..0x1005c646d).
    float lightX = ((rotation & 1) != 0) ? 0.57735026f : -0.57735026f;
    if ((rotation & 2) != 0) lightX = -lightX;
    const float lightZ = ((rotation & 2) != 0) ? 36.80608f : -36.80608f;
    const float lightXScaled = lightX * 63.75f;
    IMiniMapZoneGrid* zoneGrid = host->ZoneGrid();
    const int blocksX = cellsX >> 4;
    const int blocksZ = cellsZ >> 4;
    for (int blockZ = 0; blockZ < blocksZ; ++blockZ) {
        for (int blockX = 0; blockX < blocksX; ++blockX) {
            if ((dirtyBlocks[blockZ] & (std::uint64_t{1} << blockX)) == 0) continue;
            const cRZRect rect{blockX << 4, blockZ << 4, (blockX << 4) | 15, (blockZ << 4) | 15};
            float altitudes[256];
            float depths[256];
            terrain->Altitudes(rect, altitudes, 16, 1);
            terrain->WaterDepths(rect, depths, 16, 1);
            std::uint32_t block[256];
            for (int row = 0; row < 16; ++row) {
                for (int col = 0; col < 16; ++col) {
                    const int index = row * 16 + col;
                    const float relative = altitudes[index] - seaLevel;
                    const float scaled = relative * 0.2f;
                    // floor(scaled) + 64, clamped to the 256-entry terrain ramp.
                    int rampIndex = static_cast<int>(std::floor(scaled)) + 0x40;
                    rampIndex = std::clamp(rampIndex, 0, 255);
                    const std::uint32_t color = terrainRamp[rampIndex];
                    // Below sea level the original uses the fixed normal (0, 1, 0) (0x1005c6689..0x1005c669b).
                    float nx = 0.0f, ny = 1.0f, nz = 0.0f;
                    if (relative >= 0.0f) {
                        cS3DVector3 normal;
                        terrain->VertexNormal((blockX << 4) + col, (blockZ << 4) + row, normal);
                        const float scaledY = normal.y * 0.4f;
                        const float length =
                            std::sqrt(normal.x * normal.x + scaledY * scaledY + normal.z * normal.z);
                        const float inverse = 1.0f / length;
                        nx = normal.x * inverse;
                        ny = scaledY * inverse;
                        nz = normal.z * inverse;
                    }
                    const float shade = nx * lightXScaled + ny * 36.80608f + nz * lightZ;
                    const int shadeIndex = RoundToInt(std::fabs(shade) + shade + 127.75f);
                    std::uint32_t shaded = (((color & 0xff00ff) * shadeIndex + 0x800080) & 0xff00ff00) |
                                           (((color & 0xff00) * shadeIndex + 0x8000) & 0xff0000);
                    shaded >>= 8;
                    const float depth = depths[index];
                    int waterIndex = std::isfinite(depth) ? static_cast<int>(std::floor(depth)) : 0;
                    waterIndex = std::clamp(waterIndex, 0, 255);
                    const std::uint32_t water = waterRamp[waterIndex];
                    const std::uint32_t alpha = water >> 24;
                    if (alpha != 0) {
                        // Windows 0x007a7ff0: the water colour (not premultiplied, nSC4UI::InterpolateRampToPalette)
                        // blended over the shaded ground by its alpha, two channels at a time
                        const std::uint32_t rb = ((shaded & 0xff00ff) * 0x100 + ((water & 0xff00ff) - (shaded & 0xff00ff)) * alpha +
                                                  0x800080) & 0xff00ff00u;
                        const std::uint32_t g = ((shaded & 0xff00) * 0x100 + ((water & 0xff00) - (shaded & 0xff00)) * alpha + 0x8000) &
                                                0xff0000u;
                        shaded = (rb | g) >> 8;
                    }
                    block[index] = shaded;
                }
            }
            if ((flags & 1) != 0 && zoneGrid) {
                // The zone pass walks columns in the outer loop (0x1005c68bc): block element index is
                // row * 16 + col with the zone read at (x = blockX*16 + col, z = blockZ*16 + row).
                for (int col = 0; col < 16; ++col) {
                    for (int row = 0; row < 16; ++row) {
                        const int zone = zoneGrid->ZoneAt((blockX << 4) + col, (blockZ << 4) + row);
                        if (zone < 0 || zone >= kMiniMapZoneColorCount) continue;
                        std::uint32_t& pixel = block[row * 16 + col];
                        const std::uint32_t zoneColor = zoneColors[static_cast<std::size_t>(zone)];
                        if (pixel < 0x1000000 && zoneColor != 0) pixel = zoneColor;
                    }
                }
            }
            const int shift = zoomShift + 4;
            if (ImageOp op = ImageOpForShift(zoomShift)) {
                const unsigned size = static_cast<unsigned>(0x100 >> (shift & 31));
                std::uint32_t* dst = map.pixels + ((blockZ * 256) >> shift) * map.width + ((blockX * 256) >> shift);
                op(dst, static_cast<long>(mapSize) << 2, block, 0x40, size, size);
            }
        }
    }
    terrainDirty = false;
    std::memset(dirtyBlocks, 0, sizeof(dirtyBlocks));
}

bool cSC4WinMiniMap::GZPaint() {   // 0x1005c6a38
    if (cityInitialised_ && platform::CityHasSteps()) {
        if (wanted_ != mapSize_) Want(mapSize_, true);   // port: the next step's
    } else if (cityInitialised_ && city_->map.pixels == nullptr) {
        const platform::PaintScope city(false);
        city_->InitTZMap(mapSize_);
        Update();
    }
    auto* context = static_cast<gz::cIGZDrawContext*>(GetDrawContext());
    if (!context) return true;
    gz::cGZBufferSurfaceDesc desc;
    const bool locked = context->Lock(desc, false);
    if (locked) {
        if (mapBuffer_) {
            if (desc.format == 7) {
                // The target is ARGB4444: write the map into the locked target surface with the dither table.
                if (mapBuffer_->Lock(static_cast<cIGZBuffer::eLockFlags>(kMiniMapLockReadOnly))) {
                    const auto* src = static_cast<const std::uint32_t*>(mapBuffer_->GetColorSurfaceBits());
                    const std::uint32_t srcStride = mapBuffer_->GetColorSurfaceStride();
                    const int width = accumulatedArea_.right - accumulatedArea_.left;
                    const int height = accumulatedArea_.bottom - accumulatedArea_.top;
                    if (width > 0 && height > 0) {
                        auto* dstRow = reinterpret_cast<std::uint8_t*>(desc.pixels) +
                                       static_cast<std::ptrdiff_t>(accumulatedArea_.top) * desc.pitch +
                                       static_cast<std::ptrdiff_t>(accumulatedArea_.left) * 2;
                        for (int row = 0; row < height; ++row) {
                            // Windows 0x007a6fb0: the matrix row counts down with the rows, the column with the pixels
                            const unsigned ditherY = static_cast<unsigned>(height - row) & 3u;
                            auto* out = reinterpret_cast<std::uint16_t*>(dstRow);
                            for (int i = 0; i < width; ++i) {
                                const std::uint32_t pixel = src[i];
                                const std::uint32_t dither =
                                    kDitherMatrix[ditherY * 4u + (static_cast<unsigned>(width - i) & 3u)];
                                const std::uint32_t r = ((((pixel >> 16) & 0xff) * 0xf1f1f1u + dither) >> 20) & 0xfu;
                                const std::uint32_t g = ((((pixel >> 8) & 0xff) * 0xf1f1f1u + dither) >> 24) & 0xf0u;
                                const std::uint32_t b = (((pixel & 0xff) * 0xf1f1f1u + dither) >> 28) & 0xfu;
                                out[i] = static_cast<std::uint16_t>(0xf000u | (r << 8) | g | b);
                            }
                            dstRow += desc.pitch;
                            src = reinterpret_cast<const std::uint32_t*>(
                                reinterpret_cast<const std::uint8_t*>(src) + srcStride);
                        }
                    }
                    mapBuffer_->Unlock(static_cast<cIGZBuffer::eLockFlags>(kMiniMapLockReadOnly));
                }
            } else if (mapBuffer_->Lock(static_cast<cIGZBuffer::eLockFlags>(kMiniMapLockWriteOnly))) {
                // The target is a wider format: blit the map over the draw area. The original calls the draw
                // buffer's Blt (0xf8) with the draw area as the clip; the port's draw context performs the
                // same blit into the buffer it is attached to.
                const cRZRect* area = mapBuffer_->GetBufferArea();
                const int left = drawArea_.left, top = drawArea_.top;
                const cRZRect destination{left, top, left + mapSize_, top + mapSize_};
                if (area) context->Blt(mapBuffer_, *area, destination);
                mapBuffer_->Unlock(static_cast<cIGZBuffer::eLockFlags>(kMiniMapLockWriteOnly));
            }
        }
        context->Unlock();
    }

    IMiniMapHost* host = MiniMapHost();
    IMiniMapRenderer* renderer = host ? host->Renderer() : nullptr;
    IMiniMapCameraControl* cameraControl = renderer ? renderer->CameraControl() : nullptr;
    const int rotation = cameraControl ? cameraControl->Rotation() : 0;

    if ((flags_ & 4) != 0) {
        // The camera's view rectangle: project the four screen corners of the 3D view onto the ground,
        // normalise them by the city size, rotate with the camera and scale to map pixels.
        IMiniMapView3D* view3d = host ? host->View3DWindow() : nullptr;
        s3d::cS3DCamera* camera = renderer ? renderer->Camera() : nullptr;
        if (view3d && camera) {
            const int viewW = view3d->Width();
            const int viewH = view3d->Height();
            const cS3DVector2 screen[4] = {{0.0f, 0.0f},
                                           {static_cast<float>(viewW - 1), 0.0f},
                                           {static_cast<float>(viewW - 1), static_cast<float>(viewH - 1)},
                                           {0.0f, static_cast<float>(viewH - 1)}};
            cS3DVector3 origins[4], directions[4], corners[4];
            for (int i = 0; i < 4; ++i) camera->GetEyeRay(screen[i], origins[i], directions[i]);
            for (int i = 0; i < 4; ++i)
                renderer->PickTerrainAlways(&origins[i].x, &directions[i].x, &corners[i].x, true);
            const float sizeX = citySizeX_ - 1.0f;   // the original normalises by size - 1 (0x100a251e0)
            const float sizeZ = citySizeZ_ - 1.0f;
            const float last = static_cast<float>(mapSize_ - 1);
            float px[4], py[4];
            for (int i = 0; i < 4; ++i) {
                const float ax = corners[i].x / sizeX - 0.5f;
                const float by = corners[i].z / sizeZ - 0.5f;
                // Windows 0x007a7cb0..0x007a7d09: world -> map point (the situation marker below maps the same way)
                float u = ax, v = by;
                if ((rotation & 1) != 0) {
                    u = by;
                    v = -ax;
                }
                if ((rotation & 2) != 0) {
                    u = -u;
                    v = -v;
                }
                // The original truncates the scaled coordinate with the add-12582912 floor trick (0x1005c6f3d).
                px[i] = static_cast<float>(static_cast<int>(std::floor((u + 0.5f) * last)) + drawArea_.left);
                py[i] = static_cast<float>(static_cast<int>(std::floor((v + 0.5f) * last)) + drawArea_.top);
            }
            static const bool trace = std::getenv("SC4_MINIMAPDEBUG") != nullptr;
            if (trace)
                std::fprintf(stderr, "minimap: view rectangle center %.1f,%.1f of map %d (rotation %d)\n",
                             (px[0] + px[1] + px[2] + px[3]) / 4.0f - drawArea_.left, (py[0] + py[1] + py[2] + py[3]) / 4.0f - drawArea_.top,
                             mapSize_, rotation);
            if (drawBuffer_ && host) {
                const std::uint32_t white = drawBuffer_->MakeNativeColor(0xff, 0xff, 0xff);
                for (int i = 1; i <= 4; ++i) {
                    const int next = i & 3;
                    host->DrawLineAntialiased(drawBuffer_, static_cast<int>(px[i - 1]), static_cast<int>(py[i - 1]),
                                              static_cast<int>(px[next]), static_cast<int>(py[next]), white);
                }
            }
        }
    }
    if ((flags_ & 0x10) != 0) {
        // The active city-situation target: a blinking 3x3 marker at its position on the map.
        IMiniMapSituation* situation = host ? host->CitySituationManager() : nullptr;
        float position[3] = {0.0f, 0.0f, 0.0f};
        if (situation && situation->CurrentTargetPosition(position)) {
            const float sizeX = citySizeX_;
            const float sizeZ = citySizeZ_;
            float x = position[0], z = position[2];
            if ((rotation & 1) != 0) {
                const float oldX = x;
                x = z;
                z = sizeZ - oldX;
            }
            if ((rotation & 2) != 0) {
                x = sizeX - x;
                z = sizeZ - z;
            }
            const float windowW = static_cast<float>(area_.right - area_.left);
            const float windowH = static_cast<float>(area_.bottom - area_.top);
            float mapX = 0.0f, mapY = 0.0f;
            if (sizeX != 0.0f) mapX = windowW * x / sizeX;
            if (sizeZ != 0.0f) mapY = windowH * z / sizeZ;
            const bool wasOff = !markerBlink_;
            markerBlink_ = !markerBlink_;
            context->SetColor(wasOff ? 0xffc00000u : 0xffff4040u);
            const float points[4] = {mapX - 1.0f, mapY - 1.0f, mapX + 1.0f, mapY + 1.0f};
            context->Draw(gz::eDrawingOp::FillRect, points, 2);
        }
    }
    return true;
}

}  // namespace sc4
