// The snapshot taker's and album's host (sc4/WinSnapshot.h): the open city's facts, the frame's pixels, the user's Albums
// folder, the UI art and strings; and the picture view's host (sc4/WinBMPView.h): its image factory.
#include "app/NativeAudio.h"
#include "app/NativeSnapshot.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "app/NativeCheats.h"
#include "app/NativeCity.h"
#include "app/NativeCitySystems.h"
#include "app/NativeCityView.h"
#include "app/NativeUi.h"
#include "app/NativeWinMgr.h"
#include "gz/Buffer.h"
#include "gz/CheatCodeManager.h"
#include "gz/GimexFactory.h"
#include "gz/GimexReaderWriter.h"
#include "gz/RZServices.h"
#include "gz/WinCtrlFactory.h"
#include "gz/WinCtrlMgr.h"
#include "gz/WinFont.h"
#include "gz/cGZDate.h"
#include "platform/CityLock.h"
#include "rz/LanguageManager.h"
#include "rz/cRZVersion.h"
#include "sc4/AutoHelpers.h"
#include "sc4/App.h"
#include "sc4/CameraControl.h"
#include "sc4/Region.h"
#include "sc4/RegionViewImages.h"
#include "sc4/ServiceLocator.h"
#include "sc4/WinLocationSaver.h"
#include "sc4/BudgetSimulator.h"
#include "sc4/ResidentialSimulator.h"
#include "sc4/SC4Utilities.h"
#include "sc4/Simulator.h"
#include "sc4/View3DWin.h"
#include "sc4/ViewUtilities.h"
#include "sc4/WinAnimationRecorder.h"
#include "sc4/WinSnapshot.h"
#include "sc4/Render3D.h"
#include "sc4/cSC4City.h"

namespace native {
namespace {
using namespace sc4;

FrameReader g_readFrame = nullptr;

bool Trace() {
    static const bool on = std::getenv("SC4_SNAPSHOTDEBUG") != nullptr;
    return on;
}

// The frame's pixels inside the main-window rect (left, top, w, h) into `out` (made ARGB8888 w x h when null), scaled to the
// frame's pixel size; outside the frame reads black. Null when no frame can be read. `perUnit`: the rect's pixels to one of the window's.
cIGZBuffer* CopyFrameRect(int left, int top, int w, int h, cIGZBuffer* out, float perUnit = 1.0f) {
    if (!g_readFrame || w <= 0 || h <= 0) return nullptr;
    std::vector<std::uint8_t> frame;
    std::uint32_t frameW = 0, frameH = 0;
    if (!g_readFrame(frame, frameW, frameH) || frameW == 0 || frameH == 0) return nullptr;
    WinMgr* manager = ActiveWinMgr();
    cIGZWin* main = manager ? manager->GetMainWindow() : nullptr;
    const FrameAxis across = SC4FrameAxis(main ? main->GetW() : 0, perUnit, int(frameW));
    const FrameAxis down = SC4FrameAxis(main ? main->GetH() : 0, perUnit, int(frameH));
    cIGZBuffer* picture = out;
    if (!picture) {
        auto* made = new cGZBuffer();
        made->AddRef();
        made->Init(w, h, cGZBufferColorType{kBufferColorARGB8888, 32});
        picture = made;
    }
    if (!picture->Lock(static_cast<cIGZBuffer::eLockFlags>(0x8040))) {
        if (!out) picture->Release();
        return nullptr;
    }
    auto* bits = static_cast<std::uint8_t*>(picture->GetColorSurfaceBits());
    const std::uint32_t stride = picture->GetColorSurfaceStride();
    const cRZRect* area = picture->GetBufferArea();
    const int width = std::min(w, area->right - area->left), height = std::min(h, area->bottom - area->top);
    for (int row = 0; bits && row < height; ++row) {
        const int fy = static_cast<int>((top + row) * down.scale) + down.shift;
        for (int col = 0; col < width; ++col) {
            const int fx = static_cast<int>((left + col) * across.scale) + across.shift;
            std::uint8_t* pixel = bits + row * stride + col * 4;
            if (fx < 0 || fy < 0 || fx >= int(frameW) || fy >= int(frameH)) {
                std::memset(pixel, 0, 4);
                continue;
            }
            std::memcpy(pixel, &frame[(std::size_t(fy) * frameW + fx) * 4], 4);
        }
    }
    picture->Unlock(static_cast<cIGZBuffer::eLockFlags>(0x8040));
    return picture;
}

// The GZ driver's color-buffer extension (QI / Punt 0xe69bfe2a, nSGLDX7::IGDDriverColorBuffer): the GL driver hands this out,
// cSC43DRender keeps it in mpDriverSnapshotExtension for TakeSnapshot.
class DriverColorBuffer final : public IWinAnimationColorBuffer {
public:
    explicit DriverColorBuffer(bool cameraPixels) : cameraPixels_(cameraPixels) {}
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (!out || (iid != 0xe69bfe2a && iid != 1)) return false;
        *out = this;
        return true;
    }
    std::uint32_t AddRef() override { return 1; }    // one static object
    std::uint32_t Release() override { return 1; }
    cIGZBuffer* CopyColorBuffer(int x, int y, int width, int height, cIGZBuffer* destination) override {
        cIGZBuffer* picture = CopyFrameRect(x, y, width, height, destination, cameraPixels_ ? cSC4CameraControl::DevicePixelScale() : 1.0f);
        if (Trace()) std::fprintf(stderr, "snapshot: driver color buffer %dx%d at %d,%d -> %s\n", width, height, x, y, picture ? "copied" : "none");
        return picture;
    }
private:
    const bool cameraPixels_;
};

template <class T> T* Component(CityComponent c) {
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(c) : nullptr;
    if (!object) return nullptr;
    if (T* direct = dynamic_cast<T*>(object)) return direct;
    void* raw = nullptr;
    if (!object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    T* out = dynamic_cast<T*>(serializable);
    serializable->Release();
    return out;
}

cIGZLanguageUtility* Language() {
    cIGZLanguageManager* manager = RZ::LM();
    return manager ? manager->GetLanguageUtility(0) : nullptr;
}

// The language manager's date (slot 0x28) for a date: month, day, and the year counted from the simulation's start
// (reduced below 10000 as the original does).
void DateText(const cIGZDate& date, cIGZString& out, cIGZLanguageUtility::DateFormat format) {
    cGZDate start;
    cSC4Simulator::GetSimStartDateStatic(start);
    int year = static_cast<int>(date.Year()) - static_cast<int>(start.Year());
    while (year > 10000) year -= 10000;
    if (cIGZLanguageUtility* language = Language())
        language->MakeDateString(date.Month(), date.DayOfMonth(), static_cast<std::uint32_t>(year), out, format);
}

cGZGimexFactory* NewImageFactory() {
    auto* factory = new cGZGimexFactory();
    factory->AddRef();
    factory->makeReader = [] { return static_cast<cIGZGimexReader*>(new cGZGimexReader()); };
    factory->makeWriter = [] { return static_cast<cIGZGimexWriter*>(new cGZGimexWriter()); };
    factory->makeBuffer = [] {   // CreateBuffer hands out one counted reference, as the COM class does
        auto* buffer = new cGZBuffer();
        buffer->AddRef();
        return static_cast<cIGZBuffer*>(buffer);
    };
    return factory;
}

struct Host final : ISnapshotHost {
    cIGZWin* MainWindow() override { WinMgr* manager = ActiveWinMgr(); return manager ? manager->GetMainWindow() : nullptr; }

    bool CreateWindowFromScript(const cGZPersistResourceKey& key, cIGZWin* parent, std::uint32_t id, std::uint32_t iid, void** out) override {
        *out = nullptr;
        cIGZWin* window = native::CreateWindowFromScript(key, parent, id);
        if (Trace()) std::fprintf(stderr, "snapshot: window %08x of script %08x -> %s\n", id, key.instance, window ? "made" : "FAILED");
        if (!window) return false;
        const bool ok = window->QueryInterface(iid, out) && *out;
        window->Release();
        return ok;
    }

    // The frame's pixels (the GL driver's read-back, top-down BGRA) inside the view's rectangle, as an A8R8G8B8 buffer.
    cIGZBuffer* CaptureView(cIGZWin* view, int x, int y, int w, int h) override {
        if (!view) return nullptr;
        int left = 0, top = 0;
        view->WindowToScreenCoordinates(left, top);
        cIGZBuffer* picture = CopyFrameRect(left + x, top + y, w, h, nullptr);
        if (picture && Trace()) std::fprintf(stderr, "snapshot: captured %dx%d at %d,%d\n", w, h, left + x, top + y);
        return picture;
    }

    void CityInfo(SnapshotCityInfo& out) override {
        out = SnapshotCityInfo{};
        cSC4City* city = HostCity();
        if (!city) {
            // without a city: the region's name (cISC4App slot 0x88 -> region slot 0x20 -> name)
            cISC4Region* region = SL::spSC4 ? SL::spSC4->GetRegion() : nullptr;
            if (cIGZString* name = region ? region->GetName() : nullptr) out.city = cRZString(*name);
            return;
        }
        out.hasCity = true;
        city->GetCityName(out.city);
        city->GetMayorName(out.mayor);
        out.number = city->GetCitySerialNumber();
        if (cSC4Simulator* simulator = CitySimulatorObject()) {
            const cGZDate& date = simulator->GetSimDate();
            out.hasSimulator = true;
            out.simDay = static_cast<int>(date.DayNumber());
            DateText(date, out.dateText, cIGZLanguageUtility::kDateNumeric);
            DateText(date, out.fileDate, cIGZLanguageUtility::kDateAbbreviated);
        }
        if (auto* residential = Component<cSC4ResidentialSimulator>(CityComponent::ResidentialSimulator)) {
            out.hasPopulation = true;
            out.population = residential->GetPopulation();
        }
        if (auto* budget = Component<cSC4BudgetSimulator>(CityComponent::BudgetSimulator)) {
            out.hasFunds = true;
            out.funds = budget->GetTotalFunds();
        }
        // cGZCheatCodeManager slot 0x34 GetListOfAllCheatStrings(null, count 0): the number of registered cheats
        if (cGZCheatCodeManager* cheats = GameCheatCodeManager()) {
            std::uint32_t none = 0;
            out.hasCheats = true;
            out.cheats = static_cast<int>(cheats->GetListOfAllCheatStrings(nullptr, none));
        }
        cSC43DRender* renderer = CityRenderer();
        if (SC4ViewUtilities* view = renderer ? renderer->GetViewUtilities() : nullptr) {
            int zoom = 0, rotation = 0;
            view->GetZoomAndRotation(zoom, rotation);
            out.hasView = true;
            out.zoom = static_cast<std::uint32_t>(zoom);
            out.rotation = static_cast<std::uint32_t>(rotation);
            if (cSC4View3DWin* window = CityView3DWin()) {
                float at[3] = {0, 0, 0};
                window->PickTerrain(window->GetW() / 2, window->GetH() / 2, at, false);
                out.centerX = static_cast<std::uint32_t>(static_cast<int>(at[0] * 0.0625f));
                out.centerZ = static_cast<std::uint32_t>(static_cast<int>(at[2] * 0.0625f));
            }
        }
    }

    void UserName(cRZString& out) override {
        cRZVersion version;
        version.GetUserNameA(out, nullptr);
    }
    void AlbumsDirectory(cRZString& out) override {
        if (SL::spSC4) SL::spSC4->GetAlbumDirectory(out);
        std::string path(out.Data(), out.Strlen());
        if (!path.empty() && path.back() != '/') out.AppendChars("/", 1);
    }
    void LoadString(std::uint32_t group, std::uint32_t instance, cRZString& out) override { LoadLocalizedString(group, instance, out); }
    void MoneyString(std::int64_t amount, cRZString& out) override { SC4MakeMoneyString(amount, out); }
    void SimDateText(int simDay, cRZString& out) override {
        const cGZDate date(static_cast<std::uint32_t>(simDay));
        DateText(date, out, cIGZLanguageUtility::kDateNumeric);
    }
    cIGZBuffer* LoadImage(std::uint32_t group, std::uint32_t instance) override {
        return LoadBitmapResource(group, instance);   // one counted reference, the album's
    }
    std::uint32_t Color(std::uint32_t id) override {
        gz::cIGZWinCtrlMgr* controls = gz::WinCtrlMgr();
        return controls ? controls->DefaultColor(static_cast<int>(id)) : 0;
    }
    gz::IWinFont* Font() override {
        gz::IWinFontSource* fonts = gz::WinFontSource();
        if (!fonts) return nullptr;
        if (gz::IWinFont* font = fonts->Font(0xcad46524)) return font;
        return fonts->Font(gz::kWinDefaultFontStyle);   // stands in for "Arial MT" 14
    }
    void PlayEvent(std::uint32_t id) override { PostSoundSystemEvent(1, id); }
    // cSC4AutoGamePause(false, false, true, true) around the album (i386 cSC4WinSnapshotAlbum::DoModalWin 0x002bd5b0)
    void PauseGame(bool on) override { sc4::SC4GamePause(on, false, false, true, true); }
    void RestoreWindowLocation(cIGZWin* window) override {   // SL::spWinLocationSaver: restore, kept on screen
        if (auto* saver = static_cast<cSLWinLocationSaver*>(SL::spWinLocationSaver)) saver->RestoreWindowLocation(window, true);
    }
    void SaveWindowLocation(cIGZWin* window) override {
        if (auto* saver = static_cast<cSLWinLocationSaver*>(SL::spWinLocationSaver)) saver->SaveWindowLocation(window);
    }
    void Notify(const cRZString& title, const cRZString& text) override {
        std::fprintf(stderr, "snapshot: %s: %s\n", title.ToChar(), text.ToChar());
    }
    cGZGimexFactory* ImageFactory() override { return NewImageFactory(); }
};

// The picture view's host: its image factory (with the port's codecs); it paints through its draw context.
struct BMPViewHost final : IWinBMPViewHost {
    cIGZBuffer* DrawBuffer(cGZWin&) override { return nullptr; }
    cGZGimexFactory* CreateGimexFactory() override { return NewImageFactory(); }
    // The fit-to-view scaling (Windows 0x007c1500 / 0x007c10f0): the picture fills a width x height A8R8G8B8 buffer whatever its
    // aspect. A separable cubic filter, widened by the reduction, with 16 sub-pixel phases of 2.14 fixed-point weights; the rows are
    // filtered first, then the columns, each pass rounding and clamping the channels to bytes. Pixels past an edge repeat the edge.
    cIGZBuffer* DownscaleImageToFit(cIGZBuffer* image, int width, int height) override {
        if (!image || width <= 0 || height <= 0) return nullptr;
        const int sw = static_cast<int>(image->Width()), sh = static_cast<int>(image->Height());
        if (sw <= 0 || sh <= 0 || image->GetColorType().type != kBufferColorARGB8888) return nullptr;
        if (!image->Lock(static_cast<cIGZBuffer::eLockFlags>(0x8040))) return nullptr;
        const auto* source = static_cast<const std::uint8_t*>(image->GetColorSurfaceBits());
        const std::uint32_t sourceStride = image->GetColorSurfaceStride();
        auto* out = new cGZBuffer();
        out->AddRef();
        out->Init(width, height, cGZBufferColorType{kBufferColorARGB8888, 32});
        auto* bits = static_cast<std::uint8_t*>(out->GetColorSurfaceBits());
        const std::uint32_t stride = out->GetColorSurfaceStride();

        const float ratioX = static_cast<float>(width) / static_cast<float>(sw), ratioY = static_cast<float>(height) / static_cast<float>(sh);
        const float scaleX = std::min(1.0f, ratioX), scaleY = std::min(1.0f, ratioY);
        const int tapsX = (static_cast<int>(std::ceil(4.0f / scaleX)) + 1) & ~1, tapsY = (static_cast<int>(std::ceil(4.0f / scaleY)) + 1) & ~1;
        const std::vector<std::int32_t> weightsX = FilterWeights(tapsX, scaleX), weightsY = FilterWeights(tapsY, scaleY);
        const int stepX = static_cast<int>(65536.0f / ratioX), stepY = static_cast<int>(65536.0f / ratioY);   // 16.16 source pixels
        const int startX = (stepX >> 1) - (tapsX << 15) + 0x8000;
        const int startY = (stepY >> 1) - (tapsX << 15) + 0x8000;   // the original centers the columns with the row filter's width too

        // every source row filtered to the new width once (the original filters a destination row's source rows again each time)
        std::vector<std::uint8_t> rows(std::size_t(width) * std::size_t(sh) * 4);
        for (int y = 0; y < sh; ++y) {
            const std::uint8_t* row = source + std::size_t(y) * sourceStride;
            int at = startX;
            for (int x = 0; x < width; ++x, at += stepX) {
                const std::int32_t* weights = &weightsX[std::size_t((at >> 12) & 15) * std::size_t(tapsX)];
                std::int32_t sum[4] = {0x2000, 0x2000, 0x2000, 0x2000};
                for (int k = 0; k < tapsX; ++k) {
                    const std::uint8_t* pixel = row + std::size_t(std::clamp((at >> 16) + k, 0, sw - 1)) * 4;
                    for (int c = 0; c < 4; ++c) sum[c] += pixel[c] * weights[k];
                }
                for (int c = 0; c < 4; ++c) rows[(std::size_t(y) * width + x) * 4 + c] = static_cast<std::uint8_t>(std::clamp(sum[c] >> 14, 0, 255));
            }
        }
        image->Unlock(static_cast<cIGZBuffer::eLockFlags>(0x8040));
        int at = startY;
        for (int y = 0; y < height; ++y, at += stepY) {
            const std::int32_t* weights = &weightsY[std::size_t((at >> 12) & 15) * std::size_t(tapsY)];
            // the first row reads on from row -tapsY, so a start past row 0 leaves its window that much further down
            const int first = (at >> 16) + (y == 0 ? std::max(0, at >> 16) : 0);
            for (int x = 0; x < width; ++x) {
                std::int32_t sum[4] = {0x2000, 0x2000, 0x2000, 0x2000};
                for (int k = 0; k < tapsY; ++k) {
                    const std::uint8_t* pixel = &rows[(std::size_t(std::clamp(first + k, 0, sh - 1)) * width + x) * 4];
                    for (int c = 0; c < 4; ++c) sum[c] += pixel[c] * weights[k];
                }
                for (int c = 0; c < 4; ++c) bits[std::size_t(y) * stride + std::size_t(x) * 4 + c] = static_cast<std::uint8_t>(std::clamp(sum[c] >> 14, 0, 255));
            }
        }
        return out;
    }

private:
    // Windows 0x007bf7b0: the cubic with a = -0.5.
    static double Cubic(double x) {
        x = std::fabs(x);
        if (x < 1.0) return (1.5 * x - 2.5) * x * x + 1.0;
        if (x < 2.0) return ((-0.5 * x + 2.5) * x - 4.0) * x + 2.0;
        return 0.0;
    }
    // Windows 0x007c0b80 (0x007aa860, 0x007bff20): `taps` weights for each of the 16 phases, normalized to 0x4000 and truncated. The
    // truncation error is then spread over the weights with its own sign, as the original does, so a phase sums to a little under 0x4000.
    static std::vector<std::int32_t> FilterWeights(int taps, float scale) {
        std::vector<std::int32_t> weights;
        weights.reserve(std::size_t(taps) * 16);
        std::vector<float> phase(static_cast<std::size_t>(taps));
        float start = -(static_cast<float>(taps / 2 - 1) * scale);
        for (int p = 0; p < 16; ++p, start -= scale / 16.0f) {
            float sum = 0.0f, x = start;
            for (float& w : phase) {
                w = static_cast<float>(Cubic(x));
                sum += w;
                x += scale;
            }
            const float unit = 16384.0f / sum;
            int error = -0x4000, left = taps;
            for (float& w : phase) {
                w *= unit;
                error += static_cast<int>(w);
            }
            for (const float w : phase) {
                const int share = (error < 0 ? error - left + 1 : error + left - 1) / left;
                weights.push_back(static_cast<int>(w) + share);
                error -= share;
                --left;
            }
        }
        return weights;
    }
};

}  // namespace

void SetSnapshotFrameReader(FrameReader reader) { g_readFrame = reader; }
bool NativeReadFrame(std::vector<std::uint8_t>& bgra, std::uint32_t& width, std::uint32_t& height) {
    platform::AssertMainSide("NativeReadFrame");
    return g_readFrame && g_readFrame(bgra, width, height);
}

void* SnapshotColorBufferExtension(bool cameraPixels) {
    static DriverColorBuffer window(false), camera(true);
    return static_cast<IWinAnimationColorBuffer*>(cameraPixels ? &camera : &window);
}

void InstallSnapshotHost() {
    static Host host;
    static BMPViewHost view;
    sc4::SetSnapshotHost(&host);
    sc4::SetWinBMPViewHost(&view);
}

bool CreateSnapshotTaker(cIGZWin* parent, std::uint32_t size) {
    if (!parent) return false;
    return sc4::cSC4WinSnapshotTaker::CreateWinSnapshotTaker(parent, size);
}

void ShowRegionSnapshotAlbum(cIGZWin* parent) {
    sc4::cSC4WinSnapshotAlbum* album = sc4::cSC4WinSnapshotTaker::ShowSnapshotAlbum(true, true, parent, nullptr);
    if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "region screen: album %s\n", album ? "shown" : "not made");
    if (!album) return;
    album->GoToAlbumForCurrentCity(false);
    album->DoModalWin();
    album->Release();
}

void ShowSnapshotAlbum(cIGZWin* parent) {
    cIGZWin* main = parent ? parent->GetMainWindow() : nullptr;
    sc4::cSC4WinSnapshotAlbum* album = sc4::cSC4WinSnapshotTaker::ShowSnapshotAlbum(true, true, main, nullptr);
    if (!album) return;
    album->DoModalWin();
    album->Release();
    if (cIGZWinMgr* manager = parent->GetWindowManager()) manager->GZSetFocus(parent);
}

}  // namespace native
