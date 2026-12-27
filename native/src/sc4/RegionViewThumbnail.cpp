// The city's region view thumbnail (see RegionViewThumbnail.h).
#include "platform/CityLock.h"
#include "platform/PerfLog.h"
#include "platform/SimProfile.h"
#include "sc4/RegionViewThumbnail.h"
#include "sc4/CellKey.h"

#include <optional>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

#include "gz/Buffer.h"
#include "gz/GimexFactory.h"
#include "gz/cIGZMessage2.h"
#include "rz/cRZFile.h"
#include "rz/cRZMessage2Standard.h"
#include "rz/cRZString.h"
#include "render/gd/ViewEffects.h"
#include "sc4/AutoHelpers.h"
#include "sc4/CameraControl.h"
#include "sc4/DrawContext.h"
#include "sc4/ISC4App.h"
#include "sc4/LightingManager.h"
#include "sc4/ModernCamera.h"
#include "sc4/OccupantFilters2.h"
#include "sc4/PackedRenderState.h"
#include "sc4/Render3D.h"
#include "sc4/RenderProperties.h"
#include "sc4/SLBuffer.h"
#include "sc4/SaveGame.h"
#include "sc4/View3DWin.h"
#include "sc4/ViewUtilities.h"
#include "sc4/WinAnimationRecorder.h"
#include "sc4/WinMapView.h"
#include "sc4/cSC4City.h"
#include "sc4/cSTETerrain.h"
#include "sc4/cSTETerrainView3D.h"

namespace sc4 {
namespace {
constexpr std::uint32_t kThumbnailImageType = 0x8a2482b9, kThumbnailGroup = 0x4a2482bb;
// kDefaultBitmapFileExtension (i386 0x00ab9020 -> ".png")
constexpr const char* kDefaultBitmapFileExtension = ".png";
// The stock pictures {0x856ddbac, 0x6a1eed2c, id} per city size (i386 0x00845940 / 0x00845934).
constexpr std::uint32_t kStockPictureType = 0x856ddbac, kStockPictureGroup = 0x6a1eed2c;
constexpr std::uint32_t kARGBInstanceIds[3] = {0x6a231946, 0xea23195d, 0x0a2312d9};
constexpr std::uint32_t kMaskInstanceIds[3] = {0x6a231947, 0xea23195e, 0x0a2312d8};
// The 4-point jitter's sub-pixel offsets (i386 0x00845960, x / y pairs).
constexpr float kJitterOffsets[4][2] = {{1.0f / 6, 1.0f / 3}, {1.0f / 3, -1.0f / 6}, {-1.0f / 6, -1.0f / 3}, {-1.0f / 3, 1.0f / 6}};
// SC4RenderRegionBorderMasks: the ring colors (sBorderColors, i386 0x00ab9024; the second set by its guarded initializer)
// and the two triangles of a cell (sFlippedIndices i386 0x008458f4, sNormalIndices 0x00845900).
constexpr std::uint32_t kBorderColors[2] = {0xffffffff, 0xffffff00};
constexpr std::uint16_t kFlippedIndices[6] = {0, 2, 1, 1, 2, 3};
constexpr std::uint16_t kNormalIndices[6] = {0, 2, 3, 0, 3, 1};
constexpr std::uint32_t kViewManagerBaseView = 0, kViewManagerThumbnailLayer = 0xf3;
constexpr std::uint32_t kRenderPropertyThumbnail = 0x1c;   // SL::spRenderProperties SetBoolValue(0x1c, ...)

cIGZBuffer::eLockFlags Flags(std::uint32_t flags) { return static_cast<cIGZBuffer::eLockFlags>(flags); }

struct ColorVertex {   // the draw context's vertex format 1 (V3F_C4UB): a cS3DVector4 with the color in w
    float x, y, z;
    std::uint32_t color;
};

void SendThumbnailMessage(IRegionViewThumbnailHost& host, cRZMessage2Standard*& message, std::uint32_t type) {
    message = new cRZMessage2Standard();
    message->AddRef();
    message->SetType(type);
    if (cIGZMessageServer2* server = host.MessageServer2()) server->MessageSend(message);
}

void Pump(IRegionViewThumbnailHost& host) {   // SL::spSC4 vslot 0x14 RunMessageServer2Pump(0x14, 100, 0xffffffff)
    if (cISC4App* app = host.App()) app->RunMessageServer2Pump(0x14, 100, 0xffffffff);
}

void PushView(IRegionViewThumbnailHost& host, std::uint32_t view) {
    if (cISC4ViewManager* manager = host.ViewManager()) manager->PushView(view);
}
void PopView(IRegionViewThumbnailHost& host, std::uint32_t view) {
    if (cISC4ViewManager* manager = host.ViewManager()) manager->PopView(view);
}

// Port (SC4_PERFLOG): where the pictures' time goes. Without the log no clock is read.
double Now() { return platform::PerfLogOn() ? platform::PerfNowMs() : 0.0; }
std::uint32_t Draws(IRegionViewThumbnailHost& host) { return platform::PerfLogOn() ? host.DrawCalls() : 0; }
struct PictureMarks {
    double at = Now();
    void Part(const char* name) {
        if (!platform::PerfLogOn()) return;
        const double now = Now();
        platform::PerfNote("region pictures: %s %.1f ms", name, now - at);
        at = now;
    }
};

// Port (SC4_PERFLOG, for comparing the two ways): SC4_REGPIC_FOUR=1 draws every version four times, SC4_REGPIC_CARDPLACES=1 does so at the card's places.
bool Compares(const char* name) { return platform::PerfLogOn() && std::getenv(name); }

// Port: while one stands and is `on`, the view is drawn into four samples to a pixel. The renderer's store keeps out: it has one to a pixel.
struct FourSamples {
    explicit FourSamples(IRegionViewThumbnailHost& to)
        : host(to), store(to.Renderer()->GetBackingStoreEnabled()),
          on(platform::CitySimBeside() && !gd::CurrentViewEffectSettings().Any() && to.BeginFourSamples(places)) {
        if (on) host.Renderer()->SetBackingStoreEnabled(false);
    }
    ~FourSamples() {
        if (!on) return;
        host.EndFourSamples();
        host.Renderer()->SetBackingStoreEnabled(store);
    }
    FourSamples(const FourSamples&) = delete;
    IRegionViewThumbnailHost& host;
    float places[4][2] = {};
    const bool store, on;
};

// Port: a picture that is no average has an average's alpha too, 0 (RegionViewImages.h).
bool ClearAlpha(cIGZBuffer* picture) {
    if (!picture->Lock(Flags(0x8040))) return false;
    auto* row = static_cast<std::uint8_t*>(picture->GetColorSurfaceBits());
    for (std::uint32_t y = 0; y < picture->Height(); ++y, row += picture->GetColorSurfaceStride())
        for (std::uint32_t x = 0; x < picture->Width(); ++x) reinterpret_cast<std::uint32_t*>(row)[x] &= 0xffffff;
    picture->Unlock(Flags(0x8040));
    return true;
}

void ReleaseAll(cIGZBuffer* (&buffers)[4]) {
    for (int i = 3; i >= 0; --i)
        if (buffers[i]) buffers[i]->Release();
}
}  // namespace

// i386 0x0002425c
cIGZBuffer* SC4TakeSnapshot(IRegionViewThumbnailHost& host, long x, long y, unsigned long width, unsigned long height) {
    IWinAnimationColorBuffer* colorBuffer = host.DriverColorBuffer();
    if (!colorBuffer) return nullptr;
    cIGZBuffer* snapshot = colorBuffer->CopyColorBuffer(static_cast<int>(x), static_cast<int>(y), static_cast<int>(width),
                                                        static_cast<int>(height), nullptr);
    colorBuffer->Release();
    return snapshot;
}

// i386 0x00156df0
void SC4RenderRegionBorderMasks(IRegionViewThumbnailHost& host) {
    cISC43DRender* renderer = host.Renderer();
    cSC4City* city = host.City();
    cSTETerrain* terrain = host.Terrain();
    SC4DrawContext* context = renderer ? renderer->GetDrawContext() : nullptr;
    gd::cIGZGDriver* driver = context ? context->Driver() : nullptr;
    if (!city || !terrain || !driver) return;
    const int cellsX = city->CellCountX(), cellsZ = city->CellCountZ();
    const float cellWidthX = city->CellWidthX(), cellWidthZ = city->CellWidthZ();
    cSC4PackedRenderState state;
    state.PackRenderState(true, false, true, false, true, 0, true, 3, 1, 1, -1, -1.0f, -1, -1);
    // the frame's color goes blue, then a far quad blacks out every pixel nothing was drawn on
    driver->ColorMask(true);
    driver->ClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    driver->Clear(0x4000);
    context->SetDefaultRenderStateUnilaterally();
    context->SetRenderState(state);
    const cS3DMatrix4 identity;
    context->SetModelTransform(identity);
    ColorVertex vertices[4] = {};
    context->SetVertexBuffer(1, 4, vertices);
    context->SetModelViewTransformChanged();
    driver->MatrixMode(1);
    driver->LoadIdentity();
    driver->MatrixMode(0);
    driver->LoadIdentity();
    driver->Disable(gd::state::Blend);
    constexpr float kFarDepth = 0.9775994f;
    vertices[0] = {-1.0f, -1.0f, kFarDepth, 0};
    vertices[1] = {1.0f, -1.0f, kFarDepth, 0};
    vertices[2] = {-1.0f, 1.0f, kFarDepth, 0};
    vertices[3] = {1.0f, 1.0f, kFarDepth, 0};
    context->DrawPrims(1, 0, 4);
    // the two outermost rings of cells, on the terrain or the water surface, whichever is higher (both as whole meters)
    renderer->Set3DCameraView();
    context->SetDefaultRenderStateUnilaterally();
    context->ResetModelViewTransform();
    context->SetDepthOffset(0xc);
    const int seaLevel = static_cast<int>(terrain->GetSeaLevel());
    auto height = [&](int x, int z) {
        const int altitude = static_cast<int>(terrain->GetAltitudeAtVertex(x, z));
        return static_cast<float>(seaLevel < altitude ? altitude : seaLevel);
    };
    for (int x = 0; x <= cellsX - 1; ++x) {
        for (int z = 0; z <= cellsZ - 1; ++z) {
            const int toFarEdge = std::min(cellsZ - 1 - z, cellsX - 1 - x);
            const int ring = std::min(toFarEdge, std::min(z, x));
            if (ring >= 2) continue;
            const std::uint32_t color = kBorderColors[ring];
            vertices[0] = {static_cast<float>(x) * cellWidthX, height(x, z), static_cast<float>(z) * cellWidthZ, color};
            vertices[1] = {static_cast<float>(x) * cellWidthX, height(x, z + 1), static_cast<float>(z + 1) * cellWidthZ, color};
            vertices[2] = {static_cast<float>(x + 1) * cellWidthX, height(x + 1, z), static_cast<float>(z) * cellWidthZ, color};
            vertices[3] = {static_cast<float>(x + 1) * cellWidthX, height(x + 1, z + 1), static_cast<float>(z + 1) * cellWidthZ, color};
            const bool flipped = terrain->IsTriangulationFlipped(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z));
            context->DrawPrimsIndexed(0, 6, flipped ? kFlippedIndices : kNormalIndices);
        }
    }
    renderer->SetUICameraView();
}

// i386 0x00156cf2
bool SC4WriteCityRegionViewThumbnailBitmapFile(cIGZPersistDBSegment* segment, const cIGZString& path, std::uint32_t instance) {
    const std::uint32_t length = cRZFile::GetLength(path);
    if (length > 4999999) return false;
    cRZFile file(path);
    if (!file.Open(1, 2, 1)) return false;
    std::vector<std::uint8_t> bytes(length);
    bool written = false;
    if (file.Read(bytes.data(), length)) {
        const cGZPersistResourceKey key{kThumbnailImageType, kThumbnailGroup, instance};
        written = segment->WriteRecord(key, bytes.data(), length);
    }
    file.Close();
    return written;
}

// i386 0x0015754e
bool SC4WriteCityRegionViewThumbnails(cIGZPersistDBSegment* segment, cIGZBuffer* image, cIGZBuffer* mask, cIGZBuffer* image2,
                                      cIGZBuffer* mask2) {
    cRZString temp;
    const cRZString extension(kDefaultBitmapFileExtension);
    if (!cRZFile::MakeTempPathName(temp, &extension)) return false;
    auto nameRecord = [&](std::uint32_t instance) {
        cRZString name("Temp");
        name.AppendString(extension);
        return SC4WriteStringRecord(segment, kThumbnailGroup, instance, name);
    };
    cGZGimexFactory factory;
    double encoding = 0.0;
    auto save = [&](cIGZBuffer* buffer) {
        const double from = Now();
        const bool saved = factory.SaveToFile(temp, buffer, 100);
        encoding += Now() - from;
        return saved;
    };
    bool ok = false;
    if (save(image) && SC4WriteCityRegionViewThumbnailBitmapFile(segment, temp, 0)) ok = nameRecord(1);
    cIGZBuffer* const more[3] = {mask, image2, mask2};
    for (std::uint32_t i = 0; i < 3; ++i) {
        if (!more[i] || !ok) continue;
        if (save(more[i]) && !SC4WriteCityRegionViewThumbnailBitmapFile(segment, temp, 2 + 2 * i)) {
            ok = false;
            continue;
        }
        ok = nameRecord(3 + 2 * i);
    }
    cRZFile::Remove(temp);
    if (platform::PerfLogOn()) platform::PerfNote("region pictures: PNG encoding %.1f ms", encoding);
    return ok;
}

// Port: `from` at twice the size (nearest pixel), one reference; `times` doublings. nullptr when a buffer cannot be made.
cIGZBuffer* Twice(cIGZBuffer* from, int times = 1) {
    const cRZRect* area = from->GetBufferArea();
    const std::uint32_t width = std::uint32_t(area->right - area->left), height = std::uint32_t(area->bottom - area->top);
    auto* out = new cGZBuffer();
    out->AddRef();
    if (!out->Init(width * 2, height * 2, from->GetColorType())) {
        out->Release();
        return nullptr;
    }
    for (std::uint32_t y = 0; y < height * 2; ++y)
        for (std::uint32_t x = 0; x < width * 2; ++x) out->SetPixel(x, y, from->GetPixel(x / 2, y / 2));
    if (times <= 1) return out;
    cIGZBuffer* more = Twice(out, times - 1);
    out->Release();
    return more;
}

// i386 0x001578a4
bool SC4WriteDefaultCityRegionViewThumbnail(cIGZPersistDBSegment* segment, int citySizeType) {
    // Port (phase 14): size code 3 (the 512-cell city) has no stock picture: the large one at twice the size; four times for a
    // 1024-cell city (the city being saved: CityTableSide).
    const bool huge = citySizeType == cSC4City::kSizeHuge;
    const int stock = huge ? cSC4City::kSizeLarge : std::clamp(citySizeType, 0, 2);
    cSLBuffer image(cGZPersistResourceKey{kStockPictureType, kStockPictureGroup, kARGBInstanceIds[stock]}, kBufferColorARGB8888, false);
    cSLBuffer mask(cGZPersistResourceKey{kStockPictureType, kStockPictureGroup, kMaskInstanceIds[stock]}, kBufferColorARGB8888, false);
    if (!image.GetBuffer() || !mask.GetBuffer()) return false;
    if (!huge) return SC4WriteCityRegionViewThumbnails(segment, image.GetBuffer(), mask.GetBuffer(), nullptr, nullptr);
    const int times = CityTableSide() > 512 ? 2 : 1;
    cIGZBuffer* bigImage = Twice(image.GetBuffer(), times);
    cIGZBuffer* bigMask = Twice(mask.GetBuffer(), times);
    const bool written = bigImage && bigMask && SC4WriteCityRegionViewThumbnails(segment, bigImage, bigMask, nullptr, nullptr);
    if (bigImage) bigImage->Release();
    if (bigMask) bigMask->Release();
    return written;
}

// i386 0x0015856e
bool SC4WriteCityRegionViewThumbnail(cIGZPersistDBSegment* segment, IRegionViewThumbnailHost& host) {
    cSC4City* city = host.City();
    cISC4View3DWin* view = host.View();
    SC4ViewUtilities* utilities = host.ViewUtilities();
    cISC43DRender* renderer = host.Renderer();
    cSC4CameraControl* camera = renderer ? renderer->GetCameraControl() : nullptr;
    cSC4RenderProperties* properties = host.RenderProperties();
    cISC4LightingManager* lighting = host.LightingManager();
    cSTETerrainView3D* terrainView = host.TerrainView();
    // the original dereferences every one of these without a check (the city view is up whenever a city is saved)
    if (!city || !view || !utilities || !renderer || !camera || !properties || !lighting || !terrainView) {
        SC4WriteDefaultCityRegionViewThumbnail(segment, city ? city->GetCitySizeType() : 0);
        return false;
    }

    const bool closing = segment && segment == RegionPicturesOfClosingCity::into;   // port: asked before anything is sent
    cSC4ViewLevelInformation savedLevel{0};
    cSC4ViewFilterInformation savedFilter{nullptr};
    SC4GamePause(true, true, true, true, true);
    Pump(host);
    const int savedZoom = camera->Zoom();
    const int savedRotation = camera->Rotation();
    view->GetCurrentViewLevelInfo(savedLevel);
    view->GetCurrentViewFilterInfo(savedFilter);
    const cS3DVector3 savedTarget = camera->ViewTarget();
    const float savedMagnification = camera->GetCustomMagnification();
    bool savedBackgroundVisible = false;
    cIGZBuffer* savedBackground = renderer->GetBackgroundPicture(&savedBackgroundVisible);
    if (savedBackground) savedBackground->AddRef();
    const float savedTimeOfDay = lighting->GetTimeOfDay();
    const bool savedWaterGlare = terrainView->IsWaterGlareEnabled();
    terrainView->SetWaterGlareStatus(false);
    properties->SetBoolValue(kRenderPropertyThumbnail, true);
    lighting->SetTimeOfDay(12.0f);
    PushView(host, kViewManagerBaseView);

    // a 64 x 64 black background picture (not shown)
    bool backgroundSet = false;
    {
        cIGZBuffer* black = nullptr;
        if (host.CreateBuffer(&black) && black && black->Init(0x40, 0x40, cGZBufferColorType{kBufferColorARGB8888, 0x20})) {
            if (black->Lock(Flags(0x8001))) {
                black->Fill(0, nullptr);
                black->Unlock(Flags(0x8001));
            }
            renderer->SetBackgroundPicture(black, false);
            backgroundSet = true;
        }
        if (black) black->Release();
    }

    bool written = false;
    if (backgroundSet) {
        auto* filter = new cSC4RealisticOccupantFilter();
        filter->AddRef();
        cSC4ViewLevelInformation level{1};
        cSC4ViewFilterInformation filterInfo{static_cast<cISC4OccupantFilter*>(filter)};
        cRZMessage2Standard* begin = nullptr;
        cRZMessage2Standard* end = nullptr;
        SendThumbnailMessage(host, begin, kMsgRegionViewThumbnailBegin);
        std::optional<platform::SimProfileScope> lap;
        lap.emplace("save thumbnail: the whole city at the farthest zoom");
        // Port: with the built-in mod "moderncamera" on, the thumbnail is still drawn at the table's pitch (the camera is
        // worked out again by the magnification below at the latest).
        moderncamera::SetClassicHold(true);
        PictureMarks marks;
        view->SetZoomAndRotation(0, 0);
        marks.Part("models of the farthest zoom");
        Pump(host);
        marks.Part("messages after the zoom");
        view->SetCurrentViewLevelInfo(level);
        Pump(host);
        marks.Part("view level");
        view->SetCurrentViewFilterInfo(filterInfo);
        Pump(host);
        marks.Part("filter of the plain view");
        SendThumbnailMessage(host, end, kMsgRegionViewThumbnailEnd);
        end->Release();
        begin->Release();
        filter->Release();

        const cS3DVector3 center{city->SizeX() * 0.5f, 0.0f, city->SizeZ() * 0.5f};
        // Port: a 1024-cell city is twice the 512-cell city's picture (2048 pixels, wider than most windows): photographed at
        // half the magnification with the 512-cell city's rectangle and written at twice the size.
        const bool giant = city->CellCountX() > 512;
        camera->SetCustomMagnification(giant ? 0.125f : 0.25f);
        camera->SetViewTargetPosition(center);
        Pump(host);
        marks.Part("view moved to the city's middle");
        lap.emplace("save thumbnail: the pictures");
        const float pixelScale = cSC4CameraControl::DevicePixelScale();   // port: the jitter is of the camera's pixels too
        const RegionViewThumbnailArea area =
            SC4RegionViewThumbnailArea(utilities->ViewportWidth(), utilities->ViewportHeight(), pixelScale, city->GetCitySizeType());
        cIGZBuffer* images[4] = {};
        cIGZBuffer* masks[4] = {};
        cIGZBuffer* layerImages[4] = {};
        cIGZBuffer* layerMasks[4] = {};
        auto snap = [&] {
            return SC4TakeSnapshot(host, area.left, 0, static_cast<unsigned long>(area.width), static_cast<unsigned long>(area.height));
        };
        float bias[4][2];
        std::memcpy(bias, kJitterOffsets, sizeof bias);
        if (Compares("SC4_REGPIC_CARDPLACES"))
            if (const FourSamples card(host); card.on)
                for (int i = 0; i < 4; ++i) {
                    for (int axis = 0; axis < 2; ++axis) bias[i][axis] = card.places[i][axis] - 0.5f;   // (a bias moves the picture the other way)
                    platform::PerfNote("region pictures: drawn at the card's place %d: %.4f %.4f from the pixel's middle", i, bias[i][0], bias[i][1]);
                }
        // Port: a version in one drawing. False: not to be had, or it failed; then in four.
        auto snapOnce = [&](int version, cIGZBuffer*& color, cIGZBuffer*& border) {
            if (Compares("SC4_REGPIC_FOUR") || Compares("SC4_REGPIC_CARDPLACES")) return false;
            const FourSamples samples(host);
            if (!samples.on) return false;
            renderer->SetSubpixelImageBias(0.0f, 0.0f);
            const std::uint32_t before = Draws(host);
            const double start = Now();
            host.ForceFullRedraw();
            host.Draw();
            const double drawn = Now();
            const std::uint32_t draws = Draws(host) - before;
            const bool made = host.ResolveFourSamples();
            const double resolved = Now();
            if (!made || !(color = snap())) return false;
            const double taken = Now();
            SC4RenderRegionBorderMasks(host);
            const double masked = Now();
            const bool madeMask = host.ResolveFourSamples();
            const double maskResolved = Now();
            if (!madeMask || !(border = snap())) return false;
            const double end = Now();
            if (!ClearAlpha(color) || !ClearAlpha(border)) return false;
            if (platform::PerfLogOn())
                platform::PerfNote("region pictures: version %d: one drawing of four samples %.1f ms, %u draws; resolved %.1f ms, read back %.1f ms; "
                                   "masks drawn %.1f ms, resolved %.1f ms, read back %.1f ms",
                                   version, drawn - start, draws, resolved - drawn, taken - resolved, masked - taken, maskResolved - masked, end - maskResolved);
            return true;
        };
        // four jittered frames, each snapped as it is drawn and again with the border masks over it
        // Port (SC4_PERFLOG): a line per version. A picture's read back is where the card is waited for; the mask's, right after next to
        // no drawing, is about the read alone. Index 0: the first drawing, 1: the other three.
        auto snapPasses = [&](int version, cIGZBuffer* (&colors)[4], cIGZBuffer* (&borders)[4]) {
            if (snapOnce(version, colors[0], borders[0])) return true;
            if (colors[0]) std::exchange(colors[0], nullptr)->Release();
            if (borders[0]) std::exchange(borders[0], nullptr)->Release();
            double drawing[2] = {}, read[2] = {}, masking = 0.0, maskRead = 0.0;
            std::uint32_t draws[2] = {};
            for (int i = 0; i < 4; ++i) {
                renderer->SetSubpixelImageBias(bias[i][0] / pixelScale, bias[i][1] / pixelScale);
                const std::uint32_t before = Draws(host);
                const double start = Now();
                host.ForceFullRedraw();
                host.Draw();
                const double drawn = Now();
                draws[i != 0] += Draws(host) - before;
                colors[i] = snap();
                if (!colors[i]) return false;
                const double taken = Now();
                SC4RenderRegionBorderMasks(host);
                const double masked = Now();
                borders[i] = snap();
                if (!borders[i]) return false;
                drawing[i != 0] += drawn - start;
                read[i != 0] += taken - drawn;
                masking += masked - taken;
                maskRead += Now() - masked;
            }
            if (platform::PerfLogOn())
                platform::PerfNote("region pictures: version %d: first drawing %.1f ms, %u draws; the other three %.1f ms, %u draws; read back "
                                   "%.1f ms and %.1f ms; masks drawn %.1f ms, read back %.1f ms",
                                   version, drawing[0], draws[0], drawing[1], draws[1], read[0], read[1], masking, maskRead);
            return true;
        };
        bool snapped = snapPasses(1, images, masks);
        if (snapped) {
            marks.at = Now();
            PushView(host, kViewManagerThumbnailLayer);
            Pump(host);
            marks.Part("filter of the second version");
            snapped = snapPasses(2, layerImages, layerMasks);
            // Port: the normal view's filter comes back here and the player's own right after the pictures, with nothing
            // drawn between; the original walks every occupant for both, the port only for the player's.
            host.HoldModelViewUpdates(true);
            PopView(host, kViewManagerThumbnailLayer);
            host.HoldModelViewUpdates(false);
        }
        renderer->SetSubpixelImageBias(0.0f, 0.0f);
        marks.at = Now();
        if (snapped) {
            const auto whole = [&](cIGZBuffer* (&drawn)[4]) {   // port: one drawing is it already
                return drawn[1] ? SC4Make4PtAntialiasedImage(host, drawn) : std::exchange(drawn[0], nullptr);
            };
            cIGZBuffer* image = whole(images);
            cIGZBuffer* mask = whole(masks);
            cIGZBuffer* layerImage = whole(layerImages);
            cIGZBuffer* layerMask = whole(layerMasks);
            if (image && mask) {
                int top = 0;
                if (SC4MarkRegionViewThumbnailOpaque(image, top) && top != 0) {
                    const cRZRect crop{0, top, area.width, area.height};
                    auto replace = [&](cIGZBuffer*& buffer) {
                        if (cIGZBuffer* cropped = SC4CropImage(host, buffer, crop)) {
                            buffer->Release();
                            buffer = cropped;
                        }
                    };
                    replace(image);
                    replace(mask);
                    if (layerImage && layerMask) {
                        replace(layerImage);
                        replace(layerMask);
                    }
                }
                if (giant)
                    for (cIGZBuffer** buffer : {&image, &mask, &layerImage, &layerMask})
                        if (cIGZBuffer* big = *buffer ? Twice(*buffer) : nullptr) {
                            (*buffer)->Release();
                            *buffer = big;
                        }
                marks.Part("averages and crop");
                written = SC4WriteCityRegionViewThumbnails(segment, image, mask, layerImage, layerMask);
                marks.Part("PNG files and records");
                if (std::getenv("SC4_DEBUG"))
                    std::printf("thumbnail: %ux%u written %d\n", static_cast<unsigned>(image->Width()), static_cast<unsigned>(image->Height()), written ? 1 : 0);
            }
            if (layerMask) layerMask->Release();
            if (layerImage) layerImage->Release();
            if (mask) mask->Release();
            if (image) image->Release();
        }
        ReleaseAll(layerMasks);
        ReleaseAll(layerImages);
        ReleaseAll(masks);
        ReleaseAll(images);
    }
    platform::SimProfileScope restoreLap("save thumbnail: the player's view put back");
    PictureMarks putBack;
    if (!written) SC4WriteDefaultCityRegionViewThumbnail(segment, city->GetCitySizeType());

    properties->SetBoolValue(kRenderPropertyThumbnail, false);
    lighting->SetTimeOfDay(savedTimeOfDay);
    terrainView->SetWaterGlareStatus(savedWaterGlare);
    renderer->SetBackgroundPicture(savedBackground, savedBackgroundVisible);
    moderncamera::SetClassicHold(false);
    // Port: a city that closes now does not get the player's view back (walks, models of the player's zoom and a drawing).
    if (!closing) {
        camera->SetViewTargetPosition(savedTarget);
        camera->SetCustomMagnification(savedMagnification);
        view->SetCurrentViewLevelInfo(savedLevel);
        view->SetCurrentViewFilterInfo(savedFilter);
    }
    if (savedFilter.filter) savedFilter.filter->Release();
    host.EndWholeCityModelLoads();   // port: the player's zoom loads the view first, the rest of the city in slices
    // the magnification is also put back above, for what runs in between
    if (!closing) SC4RestoreThumbnailZoom(*view, *camera, savedZoom, savedRotation, savedMagnification);
    if (closing) host.HoldModelViewUpdates(true);   // the pop brings a data view back: no walk for its filter
    PopView(host, kViewManagerBaseView);
    if (closing) host.HoldModelViewUpdates(false);
    Pump(host);
    if (!closing) {
        host.CoverViewWithModels();
        host.ForceFullRedraw();
        host.Draw();
    }
    SC4GamePause(false, true, true, true, true);
    if (savedBackground) savedBackground->Release();
    putBack.Part(closing ? "what outlives the city put back" : "the player's view put back");
    return written;
}

}  // namespace sc4
