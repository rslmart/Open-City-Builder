#include "platform/SimClock.h"
#include "app/NativeLighting.h"

#include <cmath>
#include <cstdio>
#include <ctime>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#include "app/NativeBoot.h"
#include "app/NativeCity.h"
#include "sc4/App.h"
#include "app/NativeUi.h"
#include "platform/CityLock.h"
#include "rz/cRZMessage2Standard.h"
#include "gz/Buffer.h"
#include "gz/cGZPersistResourceManager.h"
#include "sc4/CommonIIDs.h"
#include "sc4/Exemplar.h"
#include "sc4/LightingManager.h"
#include "sc4/NetworkOccupant.h"
#include "sc4/cSC424HourClock.h"
#include "sc4/cSC4City.h"
#include "sc4/Render3D.h"
#include "sc4/RenderProperties.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/ServiceLocator.h"
#include "sc4/Simulator.h"
#include "sc4/ViewUtilities.h"
#include "sc4/cSTETerrain.h"
#include "app/NativeCityClasses.h"


namespace native {
int NativeCurrentSeasonMonth();   // app/NativeDisasters.cpp
namespace {
using namespace sc4;

sc4::cSTETerrain* g_terrain = nullptr;
sc4::cSC43DRender* g_render = nullptr;
sc4::cSC4Simulator* g_simulator = nullptr;
sc4::cSC4LightingManager* g_manager = nullptr;
bool g_inited = false;
bool g_relight = false;
float g_lastHour = -1.0f;
std::uint32_t g_litSlot = 0;   // the clock's visual slot that the light follows (simulation thread)
sc4::cSC424HourClock* g_clock = nullptr;

// cSC424HourClock::PostMessageServerMessage (i386 0x00122002): a posted standard message with the clock as void1 and as the
// message object, the two values in data2 and data3 (the prop developer, the city view, the vehicles and the controllers read them).
class ClockHost final : public sc4::IClockHost {
public:
    void PostMessage(std::uint32_t type, std::uint32_t data2, std::uint32_t data3) override {
        if (!SL::spMS2) return;
        sc4::cSC4City* city = HostCity();
        cIGZUnknown* clock = city ? city->GetComponent(sc4::CityComponent::Clock24Hour) : nullptr;
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(type);
        message->SetVoid1(clock);
        message->SetIGZUnknown(clock);
        message->SetData2(data2);
        message->SetData3(data3);
        SL::spMS2->MessagePost(message, false);
        message->Release();
    }
    // cSC424HourClock::ReadSimulatorTunableValues (Windows 0x00445220): the simulator tuning exemplar
    // {0x6534284a, 0xe7e2c2db, 0xe9590e52}; the time magnification 0x897e709f (PC only: retail 135, the port's default
    // 100), night start 0x09b73421 and end 0x09b73422 (retail 20 and 1). Absent properties keep the values passed in.
    // The exemplar is kept for the process, as the simulator host keeps the same one (app/NativeSimulatorHost.cpp).
    bool ReadTunables(Tunables& t) override {
        if (!tuning_ && SL::spRM) {
            void* resource = nullptr;
            if (SL::spRM->GetResource(cGZPersistResourceKey{0x6534284a, 0xe7e2c2db, 0xe9590e52}, 0xa52160f5, &resource, 0, nullptr) &&
                resource)
                tuning_ = static_cast<cISCResExemplar*>(resource)->AsISCPropertyHolder();
        }
        if (!tuning_) return false;
        cSCPropertyHelp::GetPropertyValue(tuning_, 0x897e709f, t.timeMagnification);
        cSCPropertyHelp::GetPropertyValue(tuning_, 0x09b73421, t.nightStartHour);
        cSCPropertyHelp::GetPropertyValue(tuning_, 0x09b73422, t.nightEndHour);
        if (std::getenv("SC4_DEBUG"))
            std::fprintf(stderr, "clock: tunables magnification %g night %u-%u\n", t.timeMagnification, t.nightStartHour, t.nightEndHour);
        return true;
    }

private:
    cISCPropertyHolder* tuning_ = nullptr;
} g_clockHost;

// The hour the sun is at: the clock's visual time (hours, fractional), else the simulator's hour and minute counters.
float SunHour() {
    if (g_clock) return g_clock->GetVisualTimePercentage() * 24.0f;
    if (g_simulator) return static_cast<float>(g_simulator->Counter(3) % 24) + static_cast<float>(g_simulator->Counter(2) % 60) / 60.0f;
    return 12.0f;
}

class ColorMap final : public ILightingColorMap {
public:
    explicit ColorMap(cGZBuffer* buffer) {
        w_ = buffer->Width();
        h_ = buffer->Height();
        pixels_.resize(static_cast<std::size_t>(w_) * h_);
        const auto* bits = static_cast<const std::uint8_t*>(buffer->GetColorSurfaceBits());
        const std::uint32_t stride = buffer->GetColorSurfaceStride();
        for (std::uint32_t y = 0; y < h_; ++y) {
            const std::uint8_t* row = bits + static_cast<std::size_t>(y) * stride;
            for (std::uint32_t x = 0; x < w_; ++x, row += 4)   // memory is B, G, R, A; the manager reads red from the low byte
                pixels_[static_cast<std::size_t>(y) * w_ + x] = row[2] | (row[1] << 8) | (row[0] << 16) | (row[3] << 24);
        }
    }
    std::uint32_t Width() const override { return w_; }
    std::uint32_t Height() const override { return h_; }
    std::int32_t Stride() const override { return static_cast<std::int32_t>(w_); }
    const std::uint32_t* Pixels() const override { return pixels_.data(); }
    std::size_t PixelCount() const override { return pixels_.size(); }
    // cImageARGB8::SampleColorLerp @ 0x10077b15a: bilinear in x only, x = floor(u * w), y = floor(v * h).
    cS3DVector3 SampleColorLerp(float u, float v) const override {
        if (pixels_.empty()) return cS3DVector3{1, 1, 1};
        const float fx = u * static_cast<float>(w_);
        int x0 = static_cast<int>(std::floor(fx)), x1 = static_cast<int>(std::ceil(fx));
        int y = static_cast<int>(std::floor(v * static_cast<float>(h_)));
        const float frac = fx - std::floor(fx);
        const int maxX = static_cast<int>(w_) - 1, maxY = static_cast<int>(h_) - 1;
        x0 = x0 < 0 ? 0 : (x0 > maxX ? maxX : x0);
        x1 = x1 < 0 ? 0 : (x1 > maxX ? maxX : x1);
        y = y < 0 ? 0 : (y > maxY ? maxY : y);
        const std::uint32_t* row = pixels_.data() + static_cast<std::size_t>(y) * w_;
        auto channel = [&](int shift) {
            const float a = static_cast<float>((row[x0] >> shift) & 0xffu) * 0.003921569f;
            const float b = static_cast<float>((row[x1] >> shift) & 0xffu) * 0.003921569f;
            return a + frac * (b - a);
        };
        return cS3DVector3{channel(0), channel(8), channel(16)};
    }
    void Release() override { delete this; }
private:
    std::uint32_t w_ = 0, h_ = 0;
    std::vector<std::uint32_t> pixels_;
};

class TerrainAdapter final : public ILightingTerrain {
public:
    void AddRef() override {}
    void Release() override {}
    bool IsInitialized() override { return g_terrain && g_terrain->IsInitialized(); }
    float CellSize() override { return kTerrainCellWidth; }
    int CellCountX() override { return g_terrain ? static_cast<int>(g_terrain->CellCountX()) : 0; }
    int CellCountZ() override { return g_terrain ? static_cast<int>(g_terrain->CellCountZ()) : 0; }
    void GetAltitudes(const SC4RectInt& rect, float* out, std::ptrdiff_t rowStride, std::ptrdiff_t colStride) override {
        if (g_terrain) g_terrain->GetAltitudes(Rect(rect), out, rowStride, colStride);
    }
    void TerrainNormal(float x, float z, cS3DVector3& out) override {
        TerrainVector3 n{};
        if (g_terrain) g_terrain->GetLerpedNormal(x, z, n);
        out = cS3DVector3{n.x, n.y, n.z};
    }
    std::uint64_t NormalRevision() const override { return g_terrain ? g_terrain->NormalRevision() : 0; }
    void DoLighting(const SC4RectInt& rect) override { if (g_terrain) g_terrain->DoLighting(Rect(rect)); }
    void RedisplayTerrain(bool a, bool b, const SC4RectInt& rect, std::uint32_t flags) override {
        if (g_terrain) g_terrain->RedisplayTerrain(a, b, Rect(rect), static_cast<std::int32_t>(flags));
    }
private:
    static TerrainRect Rect(const SC4RectInt& r) { return TerrainRect{r.left, r.top, r.right, r.bottom}; }
};

class Host final : public ILightingHost {
public:
    cISCPropertyHolder* LightingProperties() override {
        void* resource = nullptr;
        const cGZPersistResourceKey key{kLightingExemplarType, kLightingExemplarGroup, kLightingExemplarInstance};
        if (!SL::spRM || !SL::spRM->GetResource(key, kLightingExemplarFilter, &resource, 0, nullptr) || !resource) return nullptr;
        auto* exemplar = static_cast<cISCResExemplar*>(resource);
        cISCPropertyHolder* holder = exemplar->AsISCPropertyHolder();
        if (holder) holder->AddRef();
        exemplar->Release();
        return holder;
    }
    cIGZMessageServer2* MessageServer() override { return SL::spMS2; }
    ILightingTerrain* TerrainMap() override { return &terrain_; }
    ILightingTerrain* Terrain() override { return &terrain_; }
    SC4ViewUtilities* ViewUtilities() override { return g_render ? g_render->GetViewUtilities() : nullptr; }
    // SL::spRenderProperties: the application's render property set (published by SL::OnAppInit1), so the graphic options reach lighting
    cSC4RenderProperties* RenderProperties() override { return dynamic_cast<cSC4RenderProperties*>(SL::spRenderProperties); }
    // SetTimeOfDay 0x007d9df0 asks SL::spWeatherSim (GetCurrentSeasonMonth 0x00725680) and takes one off itself.
    int CurrentSeasonMonth() override { return NativeCurrentSeasonMonth(); }
    void ForceFullRedraw() override { g_relight = true; }
    ILightingColorMap* CreateColorMap(std::uint32_t resourceKey) override {
        PngDecoder decode = DecodeFunction();
        std::vector<std::uint8_t> bytes;
        if (!decode || !LoadResourceBytes(0x856ddbac, 0xa9179251, resourceKey, bytes)) return nullptr;
        cGZBuffer* buffer = decode(bytes);
        if (!buffer) return nullptr;
        auto* map = new ColorMap(buffer);
        buffer->Release();
        return map;
    }
    // GZCOM_Interface<cISC4NetworkOccupant>(owner) and its HasNetworkFlag (i386 vslot 0x20, all the bits): a bridge piece (0x40000) is
    // lit without the terrain's shadow (GetModelLight i386 0x00516fa6).
    bool OccupantHasNetworkFlag(cISC4Occupant* occupant, std::uint32_t flags) override {
        auto* network = occupant->AsNetworkOccupant();   // asked for every model drawn
        const bool has = network && network->HasNetworkFlag(flags);
        static const bool debug = std::getenv("SC4_DEBUG") != nullptr;
        static bool reported = false;
        if (debug && has && !reported) {
            reported = true;
            std::printf("lighting: network piece %08x with flags %08x lit without the terrain shadow\n", network->GetType(), flags);
        }
        return has;
    }
private:
    TerrainAdapter terrain_;
};

Host& TheHost() { static Host host; return host; }

}  // namespace

IS4LightingManager* CreateNativeLightingManager() {
    sc4::SetLightingManagerHost(&TheHost());
    g_manager = new sc4::cSC4LightingManager(&TheHost());
    g_manager->AddRef();
    return CreateLightingManagerView(g_manager);
}

namespace {
// Byte 0 of the application's preferences (cISC4App::GetPreferences, i386 vslot 0x98) holds the visual time mode.
std::uint8_t* DayNightPreference() {
    cSC4App* app = native::BootApplication();
    return app ? app->GetPreferences() : nullptr;
}
}  // namespace

// DoDayNightMenu (i386 0x0051e298): SL::sp24HourClock EnableDayNightTransitionNotifications(1), the button's SetVisualTimeMode, then
// GetVisualTimeMode goes into preference byte 0 (also when the button was none of the three).
void SetCityDayNightMode(int mode) {
    if (!g_clock) return;
    g_clock->EnableDayNightTransitionNotifications(true);
    if (mode >= 0) g_clock->SetVisualTimeMode(static_cast<sc4::cSC424HourClock::VisualTimeMode>(mode));
    if (std::uint8_t* preference = DayNightPreference()) *preference = static_cast<std::uint8_t>(g_clock->GetVisualTimeMode());
}

// DoPostCityInit (i386 0x0052bac8): the clock takes the visual time mode kept in preference byte 0.
void ApplyDayNightPreference() {
    if (!g_clock) return;
    const std::uint8_t* preference = DayNightPreference();
    g_clock->EnableDayNightTransitionNotifications(true);
    g_clock->SetVisualTimeMode(static_cast<sc4::cSC424HourClock::VisualTimeMode>(preference ? *preference : 0));
    if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "clock: visual time mode %d from the preferences\n", int(g_clock->GetVisualTimeMode()));
}

int NativeVisualTimeMode() { return g_clock ? static_cast<int>(g_clock->GetVisualTimeMode()) : 0; }

// The city's 24-hour clock is made by the city's class factory with this host (its messages reach the message server).
void InstallClockHost() { SetCityClassClockHost(&g_clockHost); }

void SetLightingClock(sc4::cSC424HourClock* clock) {
    g_clock = clock;
    if (clock && std::getenv("SC4_DEBUG")) std::fprintf(stderr, "clock: game %u:%02u visual %u:%02u mode %d paused %d\n", clock->GetHour(), clock->GetMinute(), clock->GetVisualHour(), clock->GetVisualMinute(), int(clock->GetVisualTimeMode()), clock->IsPaused());
}

cSC4LightingManager* LightingManager() { return g_inited ? g_manager : nullptr; }

void InitCityLighting(sc4::cSTETerrain* terrain, sc4::cSC43DRender* render, sc4::cSC4Simulator* simulator) {
    g_terrain = terrain;
    g_render = render;
    g_simulator = simulator;
    if (!g_manager || !terrain || g_inited) return;
    g_inited = true;
    g_manager->Init();
    if (!g_clock) {   // the city carries no clock component natively: run the recovered 24-hour clock ourselves, starting at the HUD's 10:00
        static sc4::cSC424HourClock ownClock(&g_clockHost);
        ownClock.Init();
        ownClock.SetHour(10);
        ownClock.SetMinute(0);
        ownClock.SetVisualTimeMode(sc4::cSC424HourClock::kVisualNoon);   // pin then release: the visual time takes the game time at once
        ownClock.SetVisualTimeMode(sc4::cSC424HourClock::kVisualReal);
        g_clock = &ownClock;
    }
    {   // the terrain-changed message (posted to the city, so it would arrive after the models are made): the manager needs the terrain's size and heights now
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(sc4::kLightingMessageTerrainChanged);
        g_manager->DoMessage(message);
        message->Release();
    }
    SL::spLightingManager = static_cast<cIGZUnknown*>(static_cast<sc4::cISC4LightingManager*>(g_manager));   // the renderer publishes it (cSC43DRender::Init)
    std::fprintf(stderr, "[Runtime Wire] Sub-system SL::spLightingManager successfully bound to Memory Address %p\n", static_cast<void*>(g_manager));
    float hour = 12.0f;
    if (const char* env = std::getenv("SC4_TIMEOFDAY")) hour = static_cast<float>(std::atof(env));
    else hour = SunHour();
    g_manager->SetTimeOfDay(hour);
    g_lastHour = hour;
    g_litSlot = g_clock->VisualSlot();
    TerrainRect all{0, 0, static_cast<std::int32_t>(terrain->CellCountX()), static_cast<std::int32_t>(terrain->CellCountZ())};
    terrain->DoLighting(all);
    if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "lighting: manager ready, time %.1f night=%d\n", g_manager->GetTimeOfDay(), g_manager->IsNight());
}

void ShutdownCityLighting() {
    g_terrain = nullptr;
    g_render = nullptr;
    g_simulator = nullptr;
    g_clock = nullptr;   // the city's own: it goes with it, and the next city's figures are copied before that one has its clock
    g_inited = false;
    if (g_manager && SL::spLightingManager == static_cast<cIGZUnknown*>(static_cast<sc4::cISC4LightingManager*>(g_manager))) SL::spLightingManager = nullptr;
    if (g_manager) {
        g_manager->Shutdown();   // as the renderer's teardown does: the notifications, the terrain map and the four colour maps go
        g_manager->Release();
        g_manager = nullptr;
    }
}

// GOG 0x007e6e40: the clock's visual hour (vslot 0x30) plus its visual minute (vslot 0x3c) over 60 to the renderer's lighting
// manager (vslot 0x18 SetTimeOfDay); when the light moved, one full redraw of the renderer (vslot 0x50). The terrain relights
// itself from the lighting-changed message (0xc9da96ea) SetTimeOfDay sends.
static void LightByClock() {
    if (!g_render || !g_inited || !g_manager || !g_clock) return;
    float hour = static_cast<float>(g_clock->GetVisualHour()) + static_cast<float>(g_clock->GetVisualMinute()) / 60.0f;
    if (const char* env = std::getenv("SC4_TIMEOFDAY")) hour = static_cast<float>(std::atof(env));   // dev: a fixed time of day
    g_lastHour = hour;
    const bool changed = g_manager->SetTimeOfDay(hour);
    static const bool debug = std::getenv("SC4_DEBUG") != nullptr;
    if (debug) std::printf("ambient light: time of day %.2f%s\n", hour, changed ? ", relit" : "");
    if (changed) g_render->ForceFullRedraw();
}

// The view hears the visual minute in the main thread's turn, but the light is the city's: with the simulation thread it follows the
// clock where that ticks (TickLighting), by the same steps.
static bool LightFollowsClock() { return platform::CitySimThreadMode() == platform::SimThreadMode::Normal; }

void UpdateAmbientLightLevel() {
    if (!LightFollowsClock()) LightByClock();
}

void TickLighting() {
    if (!g_inited || !g_manager || !g_terrain) return;
    platform::AssertCityOwner("TickLighting");
    const auto follow = [] {
        if (!LightFollowsClock() || !g_clock || g_clock->VisualSlot() == g_litSlot) return;
        g_litSlot = g_clock->VisualSlot();
        LightByClock();
    };
    follow();   // the day and night buttons
    static std::time_t lastCheck = 0;
    const std::time_t now = platform::CalendarNow();
    if (now == lastCheck) return;
    lastCheck = now;
    // the game clock advances with real time at its magnification; its visual-minute message reaches the city view, whose
    // UpdateAmbientLightLevel sets the time of day (above)
    if (g_clock) g_clock->OnIdle(0);
    follow();
    if (!g_clock && !std::getenv("SC4_TIMEOFDAY")) {   // no clock: the simulator's hour and minute counters
        const float hour = SunHour();
        if (hour != g_lastHour) {
            g_lastHour = hour;
            if (g_manager->SetTimeOfDay(hour)) g_relight = true;
        }
    }
    if (g_relight) {
        g_relight = false;
        g_terrain->RedisplayTerrain(false, false, TerrainRect{0, 0, static_cast<std::int32_t>(g_terrain->CellCountX()), static_cast<std::int32_t>(g_terrain->CellCountZ())}, 0);
        // the lighting manager's ForceFullRedraw is the renderer's (cSC43DRender vslot 0xa0): the static view kept in the backing
        // store was lit for the old time of day
        if (g_render) g_render->ForceFullRedraw();
    }
}

void NativeClockReport() {
    sc4::cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::Clock24Hour) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(kGZIID_PlainObject, &raw) || !raw) { std::printf("clock: no clock\n"); return; }
    auto* clock = static_cast<sc4::cSC424HourClock*>(raw);
    std::printf("clock: game %u:%02u paused %d hidden %d\n", clock->GetHour(), clock->GetMinute(), int(clock->IsPaused()), int(clock->IsHiddenPaused()));
}

void NativeSetClockHour(int hour) {
    sc4::cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::Clock24Hour) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(kGZIID_PlainObject, &raw) || !raw) { std::printf("hour: no clock\n"); return; }
    static_cast<sc4::cSC424HourClock*>(raw)->SetHour(static_cast<std::uint32_t>(hour));
    std::printf("hour: clock set to %d\n", hour);
}

bool NativeClockTime(std::uint32_t& hour, std::uint32_t& minute) {
    platform::AssertCityOwner("NativeClockTime");
    sc4::cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::Clock24Hour) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(kGZIID_PlainObject, &raw) || !raw) return false;
    const auto* clock = static_cast<sc4::cSC424HourClock*>(raw);
    hour = clock->GetHour();
    minute = clock->GetMinute();
    return true;
}

int NativeClockHour() {
    platform::AssertCityOwner("NativeClockHour");
    sc4::cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::Clock24Hour) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(kGZIID_PlainObject, &raw) || !raw) return -1;
    return static_cast<int>(static_cast<sc4::cSC424HourClock*>(raw)->GetHour());
}

}  // namespace native
