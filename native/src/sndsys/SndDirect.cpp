// The platform layer and its DirectSound driver (SNDPLATFORM / SNDDRV / SNDDX, i386 0x0058ddcc..0x0058e43c,
// 0x0058ec96..0x00590852): output caps and options, the streaming DirectSound buffer the software mixer fills, the
// service thread (SNDDRV_wintimer) and the effect bus setup.
//
// The DirectSound objects are the port's IDirectSound_Mac / IDirectSoundBuffer_Mac (audio/DirectSoundMac), the same
// classes the Mac build's library talked to. The library keeps their pointers in _sndds (+0 the device, +4 the primary
// buffer, +8.. the streaming buffers, one per output when the outputs are separate) and in two 3D-probe slots; the port
// stores a handle there (an index into a host table, never 0) and calls the C++ methods for the original's vtable slots
// (+8 Release, +0xc CreateSoundBuffer, +0x10 GetCaps / GetCurrentPosition, +0x24 GetStatus, +0x2c Lock, +0x30 Play,
// +0x34 SetCurrentPosition, +0x38 SetFormat, +0x4c Unlock, +0x50 Restore).
//
// _sndds fields: +0x18 hardware mixing reported (skip the latency check), +0x19 EAX reverb found, +0x1c the frames written
// so far, +0x20 the frames played, +0x24 the play cursor (frames), +0x28 the last one, +0x2c the write cursor, +0x30 the
// latency, +0x34 its maximum, +0x38, +0x3c the buffer bytes, +0x40 the lowest headroom seen, +0x44 the steady count, +0x48
// frames left in the current 100 Hz tick, +0x4c ticks so far, +0x50 frames those ticks covered, +0x54 the buffer frames.
#include "sndsys/SndSys.h"

#include <atomic>
#include <bit>
#include <chrono>
#include <mutex>
#include <cstdlib>
#include <thread>
#include <vector>

#include "audio/DirectSoundMac.h"
#include "platform/Unwired.h"

namespace sndsys {

namespace {
constexpr Addr kServeTimeout = DataAddr(0x00c1e144);   // SNDDX_serve()::timeout
constexpr Addr kStaticSkip = DataAddr(0x00c1e140);     // SNDDRV_staticserve()::skip
constexpr Addr k3dBuffer = DataAddr(0x00ac0120);
constexpr Addr k3dProperty = DataAddr(0x00ac011c);
constexpr Addr kFxBus = DataAddr(0x00ac0124);          // the three SNDDX_fxinit arguments SNDDX_start passes

// Host objects behind the handles stored in the arena.
std::mutex gObjectLock;
std::vector<void*> gObjects{nullptr};
std::uint32_t Store(void* object) {
    std::lock_guard<std::mutex> guard(gObjectLock);
    for (std::size_t i = 1; i < gObjects.size(); ++i) {
        if (gObjects[i] == nullptr) {
            gObjects[i] = object;
            return static_cast<std::uint32_t>(i);
        }
    }
    gObjects.push_back(object);
    return static_cast<std::uint32_t>(gObjects.size() - 1);
}
void* Object(std::uint32_t handle) {
    std::lock_guard<std::mutex> guard(gObjectLock);
    return handle < gObjects.size() ? gObjects[handle] : nullptr;
}
void Forget(std::uint32_t handle) {
    std::lock_guard<std::mutex> guard(gObjectLock);
    if (handle < gObjects.size()) gObjects[handle] = nullptr;
}
IDirectSound_Mac* Device() { return static_cast<IDirectSound_Mac*>(Object(rd32(g_sndds))); }
IDirectSoundBuffer_Mac* Buffer(Addr slot) { return static_cast<IDirectSoundBuffer_Mac*>(Object(rd32(slot))); }

// Release (+8) of the object in `slot`; the slot is cleared by the caller as in the original.
void ReleaseSlot(Addr slot, bool device) {
    void* object = Object(rd32(slot));
    if (object == nullptr) return;
    Forget(rd32(slot));
    if (device) static_cast<IDirectSound_Mac*>(object)->Release();
    else static_cast<IDirectSoundBuffer_Mac*>(object)->Release();
}

// _DirectSoundCreate(GUID*, IDirectSound**, IUnknown*) @ 0x00558c6a
std::int32_t DirectSoundCreate(Addr out) {
    auto* ds = new IDirectSound_Mac();
    ds->AddRef();
    wr32(out, Store(ds));
    return 0;
}

// IDirectSound::CreateSoundBuffer (+0xc) with the arena DSBUFFERDESC {size, flags, bytes, reserved, format*}.
std::int32_t CreateBuffer(Addr desc, Addr out) {
    IDirectSound_Mac* ds = Device();
    if (!ds) return -1;
    tWAVEFORMATEX format{};
    _DSBUFFERDESC d{};
    d.size = rd32(desc);
    d.flags = rd32(desc + 4);
    d.bufferBytes = rd32(desc + 8);
    if (const Addr f = rd32(desc + 0x10)) {
        format.formatTag = rd16(f);
        format.channels = rd16(f + 2);
        format.samplesPerSec = rd32(f + 4);
        format.avgBytesPerSec = rd32(f + 8);
        format.blockAlign = rd16(f + 0xc);
        format.bitsPerSample = rd16(f + 0xe);
        format.cbSize = rd16(f + 0x10);
        d.format = &format;
    }
    IDirectSoundBuffer_Mac* buffer = nullptr;
    const std::int32_t r = ds->CreateSoundBuffer(&d, &buffer, nullptr);
    if (r == 0) wr32(out, Store(buffer));
    return r;
}

std::atomic<bool> gManualServe{false};


// The output observer (port addition): every block SNDDX_serve hands to the mixer, after the mix.
PcmObserver gObserver = nullptr;
}  // namespace

void SetManualServe(bool manual) { gManualServe = manual; }
void SetPcmObserver(PcmObserver observer) { gObserver = observer; }

// SNDDX_caps(int*, int*) @ 0x0058f056: a throwaway device for the caps (+0x2c the 3D-capable count, flags bit 0x20
// hardware mixing) and an EAX probe through a primary 3D buffer.
std::int32_t SNDDX_caps(Addr hardware, Addr eax) {
    wr32(eax, 0);
    std::int32_t r = DirectSoundCreate(g_sndds);
    if (r == 0) {
        _DSCAPS caps{};
        caps.size = 0x60;
        r = Device()->GetCaps(&caps);
        if (r == 0) {
            std::uint32_t words[24] = {};
            std::memcpy(words, &caps, sizeof caps < sizeof words ? sizeof caps : sizeof words);
            wr32(hardware, words[0x2c / 4]);
            wr8(g_sndds + 0x18, (caps.flags & 0x20) != 0 ? 1 : 0);
            Frame desc(0x24);
            wr32(desc, 0x24);
            wr32(desc + 4, 0x11);
            if (CreateBuffer(desc, g_sndds + 4) == 0) {
                SNDDRV_3dcreate(1);
                wr32(eax, static_cast<std::uint32_t>(rds8(g_sndds + 0x19)));
                SNDDX_3drelease();
            }
            r = 0;
        } else {
            r = -1;
        }
    } else {
        r = (r == -0x7787fff6) ? -0x12 : (r != -0x7787ff88 ? -1 : -10);
        wr32(g_sndds, 0);
    }
    // Quirk kept: the primary buffer the probe created (_sndds+4) is not released here.
    ReleaseSlot(g_sndds, true);
    wr32(g_sndds, 0);
    return r;
}

// SNDDRV_3dcreate(int) @ 0x0058ef0e: a small 3D buffer and its IKsPropertySet, kept when the EAX reverb property set
// answers (the port's DirectSound has no property sets, so the probe always releases it).
void SNDDRV_3dcreate(std::int32_t probe) {
    (void)probe;
    SNDDX_3drelease();
    Frame frame(0x40);
    const Addr desc = frame.at();
    const Addr format = frame.at() + 0x24;
    wr16(format, 1);
    wr16(format + 2, 1);
    wr32(format + 4, 0x2b11);
    wr32(format + 8, 0x5622);
    wr16(format + 0xc, 2);
    wr16(format + 0xe, 0x10);
    wr16(format + 0x10, 0);
    wr32(desc, 0x24);
    wr32(desc + 4, 0x8014);
    wr32(desc + 8, 0x80);
    wr32(desc + 0x10, format);
    if (CreateBuffer(desc, k3dBuffer) != 0) return;
    // QueryInterface(IID_IKsPropertySet): IDirectSoundBuffer_Mac answers only its own interfaces.
    static const GUID16 kIKsPropertySet{{0x30, 0xac, 0xef, 0x31, 0x5c, 0x51, 0xd0, 0x11, 0xa9, 0xaa, 0x00, 0xaa, 0x00, 0x61, 0xbe, 0x93}};
    void* property = nullptr;
    if (Buffer(k3dBuffer)->QueryInterface(kIKsPropertySet, &property) == 0 && property) {
        static platform::UnwiredSite site{"sndsys: SNDDRV_3dcreate EAX property set", __FILE__, __LINE__};
        platform::ReportUnwired(site);
    }
    ReleaseSlot(k3dBuffer, false);
    wr32(k3dBuffer, 0);
}

// SNDDX_3drelease() @ 0x0058eebc
void SNDDX_3drelease() {
    if (rd32(k3dProperty) != 0) wr32(k3dProperty, 0);
    if (rd32(k3dBuffer) != 0) {
        ReleaseSlot(k3dBuffer, false);
        wr32(k3dBuffer, 0);
    }
    wr8(g_sndds + 0x19, 0);
}

// SNDPLATFORM_outputcaps() @ 0x0058ddcc: the options the platform offers (written straight into _sndgs).
std::int32_t SNDPLATFORM_outputcaps() {
    Frame frame(8);
    const std::int32_t r = SNDDX_caps(frame.at() + 4, frame.at());
    if (r < 0) return r;
    const Addr g = g_sndgs;
    const std::uint8_t hardware = rd8(frame.at() + 4);
    wr8(g + 0xa, hardware);
    wr8(g + 0xc, rd8(frame.at()));
    wr8(g + 6, 0x80);
    wr16(g, 0x2b11);
    wr16(g + 2, 48000);
    wr8(g + 4, 1);
    wr8(g + 5, hardware < 5 ? 2 : 4);
    wr8(g + 0x40, 0);
    wr8(g + 0x3e, rd8(frame.at()));
    wr8(g + 0x3d, 1);
    wr8(g + 0x34, 10);
    wr8(g + 0x13, 1);
    wr16(g + 0x14, 0x24);
    if (rd8(g + 0xa) != 0) {
        wr8(g + 0x13, 3);
        wr16(g + 0x16, 0x91);
        wr16(g + 0x18, 0x92);
    }
    wr8(g + 0x4d, 1);
    wr16(g + 0x50, 0x24);
    wr8(g + 0x2e, 0x18);
    wr8(g + 0x31, 0);
    wr8(g + 0x47, 0x10);
    wr16(g + 0x2a, 0x5622);
    wr8(g + 0x48, 2);
    wr8(g + 0x41, 0x19);
    static constexpr std::uint16_t kLayouts[][2] = {
        {0x78, 0},      {0x80, 0x4000}, {0x82, 0xc000}, {0x88, 0x2aaa}, {0x8a, 0x8000}, {0x8c, 0xd555}, {0x90, 0x2000},
        {0x92, 0x6000}, {0x94, 0xa000}, {0x96, 0xe000}, {0x98, 0},      {0xa0, 0x2000}, {0xa2, 0xe000}, {0xa8, 0x2aaa},
        {0xaa, 0x8000}, {0xac, 0xd555}, {0xb0, 0x1555}, {0xb2, 0x6aaa}, {0xb4, 0x9555}, {0xb6, 0xeaaa}};
    for (const auto& l : kLayouts) wr16(g + l[0], l[1]);
    wr8(g + gs::kCpu, SNDI_detectcpu());
    return 0;
}

// SNDPLATFORM_outputset() @ 0x0058df3c: clamp the requested options to the caps; once running only the resample quality
// changes (the rest is restored from the reset copy at +0xd0).
std::int32_t SNDPLATFORM_outputset() {
    const Addr g = g_sndgs;
    _MIX_setresamplequality(rd8(g + 0x41));
    if (rd8(g + gs::kInited) != 0) {
        const std::uint8_t quality = rd8(g + 0x41);
        Memcpy(g + 0x20, g + 0xd0, 0x98);
        wr8(g + 0x41, quality);
        return 0;
    }
    const Addr hasStatic = g_snddrv + 3;
    const Addr hasStream = g_snddrv + 4;
    const Addr hasDynamic = g_snddrv + 5;
    wr8(hasStatic, 0);
    wr8(hasStream, 0);
    wr8(hasDynamic, 0);
    if (rd8(g + 0x48) < rd8(g + 4)) wr8(g + 0x48, rd8(g + 4));
    if (rd8(g + 5) < rd8(g + 0x48)) wr8(g + 0x48, rd8(g + 5));
    if (rd8(g + 0x40) == 0 && rd8(g + 0x48) > 2) wr8(g + 0x48, 2);
    if (rd16(g + 0x2a) < rd16(g)) wr16(g + 0x2a, rd16(g));
    if (rd16(g + 2) < rd16(g + 0x2a)) wr16(g + 0x2a, rd16(g + 2));
    if (rd8(g + 6) < rd8(g + 0x2e)) wr8(g + 0x2e, rd8(g + 6));
    if (rd8(g + 0xa) < rd8(g + 0x31)) wr8(g + 0x31, rd8(g + 0xa));
    if (rd8(g + 0x47) > 0x20) wr8(g + 0x47, 0x20);
    if (rd8(g + 0x3e) != 0 && rd8(g + 0xc) == 0) wr8(g + 0x3e, 0);
    if (rd8(g + 0x40) != 0 && rd8(g + 0xa) < 5) wr8(g + 0x40, 0);
    const std::uint16_t total = static_cast<std::uint16_t>(rd8(g + 0x2e) + rd8(g + 0x31));
    wr16(g + 0x170, total);
    if (total > 0x100) {
        wr8(g + 0x31, static_cast<std::uint32_t>(rd8(g + 0x31) - static_cast<std::uint8_t>(total)));
        wr16(g + 0x170, 0x100);
    }
    std::int32_t i = 0;
    std::uint16_t mode = 0;
    for (; i < static_cast<std::int32_t>(rd8(g + 0x4d)); ++i) {
        const Addr m = g + 0x50 + static_cast<Addr>(i) * 2;
        if (rd8(g + 0x31) == 0 && (rd16(m) & 0x10) != 0) {
            wr16(m, 0);
            mode = 0;
        } else {
            mode = rd16(m);
            if (mode & 0x10) {
                wr8(hasStatic, 1);
                if ((mode & 1) == 0) wr8(hasStream, (mode & 2) != 0 ? 1 : rd8(hasStream));
                else wr8(hasDynamic, 1);
            }
        }
        if (mode == 0) break;
    }
    if (i < static_cast<std::int32_t>(rd8(g + 0x4d))) {
        // A cleared mode is dropped: the later modes move down one.
        const std::uint8_t count = static_cast<std::uint8_t>(rd8(g + 0x4d) - 1);
        wr8(g + 0x4d, count);
        for (std::int32_t j = i; j < count; ++j) wr16(g + 0x50 + static_cast<Addr>(j) * 2, rd16(g + 0x52 + static_cast<Addr>(j) * 2));
    }
    if (rd8(hasStatic) == 0) wr8(g + 0x31, 0);
    wr8(g + 0x34, static_cast<std::uint32_t>(SNDI_clipint32(rd8(g + 0x34), 1, 200)));
    if (rd8(g + 0x3d) == 0 || (SNDI_detectcpu() & 2) == 0) {
        wr8(g + gs::kCpu, rd8(g + gs::kCpu) & 0xfd);
        wr8(g + 0x3d, 0);
    } else {
        wr8(g + gs::kCpu, rd8(g + gs::kCpu) | 2);
    }
    return 0;
}

// SNDPLATFORM_init() @ 0x00590744: the timbre table (0x100 entries when a hardware static mode is listed), the voice
// driver records, the stream buffers, then the device.
std::int32_t SNDPLATFORM_init() {
    wr16(g_snddrv + 0x20, 0x100);
    _SNDSYS_entercritical();
    Addr table = rd32(g_snddrv + 0x24);
    bool listed = false;
    for (std::int32_t i = 0; i < static_cast<std::int32_t>(rd8(g_sndgs + 0x4d)); ++i) {
        if ((rd16(g_sndgs + 0x50 + static_cast<Addr>(i) * 2) & 0x11) == 0x11) {
            listed = true;
            break;
        }
        table = 0;
    }
    if (listed) table = _SNDMEMI_allocz(static_cast<std::int32_t>(rd16(g_snddrv + 0x20)) << 3);
    wr32(g_snddrv + 0x24, table);
    const std::int32_t bytes = rds16(g_sndgs + 0x170) * 0x104;
    const Addr records = _SNDMEMI_allocz(bytes);
    wr32(g_snddrv + 0x1c, records);
    Memset(records, 0, static_cast<std::uint32_t>(bytes));
    if (rd8(g_snddrv + 4) != 0) {
        for (Addr i = 0; i != 8; i += 4) {
            const Addr block = _SNDMEMI_allocz(0x2020);
            wr32(g_snddrv + 8 + i, block);
            Addr aligned = block + 8;
            while (aligned & 0xf) aligned += 4;
            wr32(g_snddrv + 0x10 + i, aligned);
        }
    }
    _SNDSYS_leavecritical();
    return SNDDRV_directcreate();
}

// SNDPLATFORM_restore() @ 0x00590852
std::int32_t SNDPLATFORM_restore() {
    SNDDRV_directdestroy();
    _SNDSYS_entercritical();
    _SNDMEMI_free(rd32(g_snddrv + 0x1c));
    if (rd32(g_snddrv + 0x24) != 0) _SNDMEMI_free(rd32(g_snddrv + 0x24));
    if (rd8(g_snddrv + 4) != 0) {
        for (Addr i = 0; i != 8; i += 4) {
            if (rd32(g_snddrv + 8 + i) != 0) _SNDMEMI_free(rd32(g_snddrv + 8 + i));
        }
    }
    _SNDSYS_leavecritical();
    return 0;
}

// SNDPLATFORM_fxinit(int, int) @ 0x0058e2ca: the bus setter is SNDDRV_setfx.
std::int32_t SNDPLATFORM_fxinit(std::int32_t, std::int32_t location) {
    wr32(g_snddrv + 0x18, code::SNDDRV_setfx);
    SNDDRV_setfx(location);
    return 0;
}

// SNDDX_fxinit(int type, int a, int b) @ 0x0058f19a: the hardware (EAX) room. The arguments are kept for SNDDX_start;
// without the EAX property set (SNDDRV_3dcreate, _sndds+0x19) there is nothing to set and the answer is -1, which is
// always the case over the port's DirectSound.
std::int32_t SNDDX_fxinit(std::int32_t type, std::int32_t a, std::int32_t b) {
    wr32(kFxBus, static_cast<std::uint32_t>(type));
    wr32(kFxBus + 4, static_cast<std::uint32_t>(a));
    wr32(kFxBus + 8, static_cast<std::uint32_t>(b));
    if (rd8(g_sndds + 0x19) == 0) return -1;
    static platform::UnwiredSite site{"sndsys: SNDDX_fxinit (EAX property set rooms)", __FILE__, __LINE__};
    platform::ReportUnwired(site);
    return -1;
}

// SNDDRV_setfx(int) @ 0x0058e234: the software bus (location 4) becomes the mixer reverb: type 0 off, 1 the caller's
// parameters (+0x1e0), anything else the default room (_fxdefault).
void SNDDRV_setfx(std::int32_t location) {
    _SNDSYS_entercritical();
    if (location & 0x10) {
        SNDDX_fxinit(rds16(g_sndgs + 0x1f0), rds32(g_sndgs + 0x1f4), rds32(g_sndgs + 0x1f8));
    } else if (location & 4) {
        if (rds16(g_sndgs + 0x1dc) == 0) {
            _MIX_restorereverb();
        } else {
            const Addr room = rds16(g_sndgs + 0x1dc) == 1 ? rd32(g_sndgs + 0x1e0) : g_fxdefault;
            _MIX_initreverb(rds16(g_sndgs + 0x2a), room);
        }
    }
    _SNDSYS_leavecritical();
}

// SNDDRV_directcreate() @ 0x0058fe10 / SNDDRV_directdestroy() @ 0x0058fe54. The original registers SNDREAL_exithandler
// with atexit once; the port's teardown goes through the game's Shutdown instead.
std::int32_t SNDDRV_directcreate() {
    if (rd8(g_snddrv + 2) == 0) wr8(g_snddrv + 2, 1);
    const std::int32_t r = SNDDX_start();
    if (r > -1) SNDDRV_createwintimer();
    return r;
}
std::int32_t SNDDRV_directdestroy() {
    SNDDRV_destroywintimer();
    SNDDX_stop();
    return 0;
}

// SNDDX_start() @ 0x0058f540: the mixer, the device, the primary buffer (16-bit stereo at the output rate) and the
// looping streaming buffer (1.2 s rounded to 16 frames, doubled; one interleaved buffer, or one per output when the
// outputs are separate), cleared and playing.
std::int32_t SNDDX_start() {
    const Addr g = g_sndgs;
    Frame frame(0x80);
    const Addr opts = frame.at();            // local_48: the mixer options
    const Addr desc = frame.at() + 0x10;     // local_80
    const Addr format = frame.at() + 0x40;   // local_5a
    wr32(opts, rd16(g + 0x2a));
    wr8(opts + 4, rd8(g + 0x2e));
    wr8(opts + 5, rd8(g + 0x48));
    wr8(opts + 6, (rd8(g + 0x40) == 0 && rd8(g + 0x48) > 1) ? 1 : 0);
    wr32(opts + 8, code::SNDVOICEI_free);
    _MIX_create(opts);
    const std::uint16_t rate = rd16(g + 0x2a);
    for (Addr o : {0xd0u, 0xccu, 0xc4u, 0xc8u, 0xd8u, 0xbcu, 0xe4u}) wr32(DataAddr(0x00abe800u + o), 0);
    wr32(g_sndds + 0x20, (static_cast<std::uint32_t>(rate >> 1) / 0x19) & 0xffff0);
    std::int32_t r = DirectSoundCreate(g_sndds);
    if (r != 0) {
        wr32(g_sndds, 0);
        SNDDX_stop();
        return -1;
    }
    for (Addr i = 0; i < 0x24; i += 4) wr32(desc + i, 0);
    wr32(desc, 0x24);
    wr32(desc + 4, (rd8(g_snddrv + 3) != 0 || rd8(g + 0x40) != 0) ? 0x11 : 1);
    if (CreateBuffer(desc, g_sndds + 4) != 0) {
        SNDDX_stop();
        return -1;
    }
    wr16(format, 1);
    wr16(format + 2, 2);
    wr32(format + 4, rd16(g + 0x2a));
    wr32(format + 8, static_cast<std::uint32_t>(rd16(g + 0x2a)) << 2);
    wr16(format + 0xc, 4);
    wr16(format + 0xe, 0x10);
    wr16(format + 0x10, 0);
    {
        tWAVEFORMATEX f{1, 2, rd16(g + 0x2a), static_cast<std::uint32_t>(rd16(g + 0x2a)) << 2, 4, 0x10, 0};
        Buffer(g_sndds + 4)->SetFormat(&f);
    }
    if (rd8(g_snddrv + 3) != 0) {
        SNDDRV_3dcreate(rd8(g + 0x3e));
        SNDDX_fxinit(rds32(kFxBus), rds32(kFxBus + 4), rds32(kFxBus + 8));
    }
    for (Addr i = 0; i < 0x24; i += 4) wr32(desc + i, 0);
    wr32(desc, 0x24);
    wr32(desc + 4, 0x18000);
    const std::uint32_t bytes = (((static_cast<std::uint32_t>(rate) * 0x4b0) / 1000) & 0xffff0) * 2;
    wr32(g_sndds + 0x3c, bytes);
    wr32(g_sndds + 0x54, bytes >> 1);
    std::uint16_t channels;
    std::uint32_t perSecond;
    std::uint16_t align;
    if (rd8(g + 0x40) == 0) {
        const std::uint8_t outputs = rd8(g + 0x48);
        wr32(g_sndds + 0x3c, static_cast<std::uint32_t>(outputs) * rd32(g_sndds + 0x3c));
        channels = outputs;
        perSecond = static_cast<std::uint32_t>(rate) * outputs;
        align = static_cast<std::uint16_t>(outputs * 2);
    } else {
        wr32(desc + 4, 0x18014);
        channels = 1;
        align = 2;
        perSecond = rate;
    }
    wr32(g_sndds + 0x34, ((rd32(g_sndds + 0x54) * 8) / 10) & 0xffff0);
    wr32(g_sndds + 0x40, rd32(g_sndds + 0x54));
    wr32(g_sndds + 0x4c, 0);
    wr32(g_sndds + 0x50, 0);
    wr32(g_sndds + 0x48, 0);
    wr32(desc + 8, rd32(g_sndds + 0x3c));
    wr16(format, 1);
    wr16(format + 2, channels);
    wr32(format + 4, rate);
    wr32(format + 8, perSecond * 2);
    wr16(format + 0xc, align);
    wr16(format + 0xe, 0x10);
    wr16(format + 0x10, 0);
    wr32(desc + 0x10, format);
    if (rd8(g + 0x40) != 0) {
        static platform::UnwiredSite site{"sndsys: SNDDX_start separate 3D output buffers (the caps never offer them)", __FILE__, __LINE__};
        platform::ReportUnwired(site);
        SNDDX_stop();
        return -1;
    }
    if (CreateBuffer(desc, g_sndds + 8) != 0) {
        SNDDX_stop();
        return -1;
    }
    IDirectSoundBuffer_Mac* stream = Buffer(g_sndds + 8);
    void* p1 = nullptr;
    std::uint32_t s1 = 0;
    if (stream->Lock(0, rd32(g_sndds + 0x3c), &p1, &s1, nullptr, nullptr, 0) == 0) {
        std::memset(p1, 0, rd32(g_sndds + 0x3c));
        stream->Unlock(p1, rd32(g_sndds + 0x3c), nullptr, 0);
    }
    if (stream->Play(0, 0, 1) != 0) {
        SNDDX_stop();
        return -1;
    }
    return 0;
}

// SNDDX_stop() @ 0x0058f506
std::int32_t SNDDX_stop() {
    SNDDX_3drelease();
    if (rd32(g_sndds) != 0) {
        // Quirk kept: only the device is released; its buffers stay in the DirectSound slot table.
        ReleaseSlot(g_sndds, true);
        wr32(g_sndds, 0);
    }
    _MIX_destroy();
    return 0;
}

// SNDDX_serve() @ 0x005902d4: from the play cursor, fill the streaming buffer up to the latency ahead (in 16-frame steps,
// in up to two pieces around the wrap) with SNDDRV_mixaudio; restart a stopped buffer, restore a lost one.
void SNDDX_serve() {
    if (rd32(g_sndds) == 0) return;
    IDirectSoundBuffer_Mac* stream = Buffer(g_sndds + 8);
    if (!stream) return;
    std::uint32_t status = 0;
    stream->GetStatus(&status);
    if ((status & 2) == 0 && rds32(kServeTimeout) < 0x65) {
        if ((status & 1) == 0) {
            stream->Play(0, 0, 1);
            wr32(kServeTimeout, 0);
            return;
        }
        std::uint32_t play = 0;
        if (stream->GetCurrentPosition(&play, nullptr) != 0) return;
        std::uint32_t cursor = play >> 1;
        if (rd8(g_sndgs + 0x40) == 0) cursor = cursor / rd8(g_sndgs + 0x48);
        cursor &= 0xfffff0;
        wr32(g_sndds + 0x24, cursor);
        const std::uint32_t last = rd32(g_sndds + 0x28);
        const std::int32_t frames = rds32(g_sndds + 0x54);
        if (cursor < last) wr32(g_sndds + 0x20, rd32(g_sndds + 0x20) + ((cursor + static_cast<std::uint32_t>(frames)) - last));
        else wr32(g_sndds + 0x20, rd32(g_sndds + 0x20) + (cursor - last));
        if (cursor == rd32(g_sndds + 0x28)) wr32(kServeTimeout, rd32(kServeTimeout) + 1);
        else wr32(kServeTimeout, 0);
        const std::int32_t write = rds32(g_sndds + 0x2c);
        std::int32_t latency = rds32(g_sndds + 0x30);
        std::int32_t pieces[3] = {0, 0, 0};
        std::uint32_t end;
        for (;;) {
            end = (static_cast<std::uint32_t>(latency) + cursor) & 0xffff0;
            if (frames <= static_cast<std::int32_t>(end)) end -= static_cast<std::uint32_t>(frames);
            if (static_cast<std::int32_t>(end) < write) {
                pieces[2] = static_cast<std::int32_t>(end);
                pieces[1] = frames - write;
            } else {
                pieces[2] = 0;
                pieces[1] = static_cast<std::int32_t>(end) - write;
            }
            if (pieces[1] + pieces[2] < frames - 0x10) break;
            latency += 0x10;
        }
        wr32(g_sndds + 0x30, static_cast<std::uint32_t>(latency));
        if (rd8(g_sndds + 0x18) == 0) {
            SNDDRV_checklatency();
            cursor = rd32(g_sndds + 0x24);
        }
        wr32(g_sndds + 0x28, cursor);
        for (int piece = 1; piece != 3; ++piece) {
            const std::int32_t n = pieces[piece];
            if (n == 0) continue;
            wr32(g_sndds + 0x1c, rd32(g_sndds + 0x1c) + static_cast<std::uint32_t>(n));
            const std::uint32_t shift = rd8(g_sndgs + 0x48) & 0x1f;
            void* p1 = nullptr;
            std::uint32_t s1 = 0;
            void* p2 = nullptr;
            std::uint32_t s2 = 0;
            if (stream->Lock(rd32(g_sndds + 0x2c) << shift, static_cast<std::uint32_t>(n) << shift, &p1, &s1, &p2, &s2, 0) != 0) {
                wr32(g_sndds + 0x2c, 0);
                continue;
            }
            // The mixer writes into an arena block that stands for the locked bytes; they are copied in after the mix.
            const std::uint32_t bytes = static_cast<std::uint32_t>(n) << shift;
            const Addr block = MapBlock(bytes + 0x10);
            Frame out(0x10);
            wr32(out, block);
            SNDDRV_mixaudio(out, n);
            const std::uint8_t* pcm = Host(block, bytes);
            if (pcm) {
                const std::uint32_t first = s1 < bytes ? s1 : bytes;
                std::memcpy(p1, pcm, first);
                if (p2 && bytes > first) std::memcpy(p2, pcm + first, bytes - first < s2 ? bytes - first : s2);
                if (gObserver) gObserver(reinterpret_cast<const std::int16_t*>(pcm), bytes / 2, rd8(g_sndgs + 0x48));
            }
            UnmapBlock(block);
            stream->Unlock(p1, s1, p2, s2);
            wr32(g_sndds + 0x2c, 0);
        }
        wr32(g_sndds + 0x2c, end);
        if (rd8(g_snddrv + 4) != 0) SNDDRV_dynamicserve();
        return;
    }
    stream->Restore();
    wr32(kServeTimeout, 0);
}

// SNDDRV_checklatency() @ 0x00590096: grow the latency when the mixer fell behind the play cursor, shrink it slowly when
// it stays ahead.
void SNDDRV_checklatency() {
    std::uint32_t written = rd32(g_sndds + 0x1c);
    std::int32_t played = rds32(g_sndds + 0x20);
    if (written > 0x11000000) {
        written += 0xf0000000u;
        wr32(g_sndds + 0x1c, written);
        played -= 0x10000000;
        wr32(g_sndds + 0x20, static_cast<std::uint32_t>(played));
    }
    std::int32_t ahead = static_cast<std::int32_t>(written - static_cast<std::uint32_t>(played));
    const std::int32_t frames = rds32(g_sndds + 0x54);
    if (frames <= ahead) {
        wr32(g_sndds + 0x1c, written - static_cast<std::uint32_t>(frames));
        ahead -= frames;
    }
    if (ahead < 0) {
        if (rd32(g_sndds + 0x1c) != 0) {
            const std::int32_t grown = static_cast<std::int32_t>((static_cast<std::uint32_t>(rds32(g_sndds + 0x30) - ahead) + 0xfu) & 0xffff0u);
            wr32(g_sndds + 0x30, static_cast<std::uint32_t>(grown <= rds32(g_sndds + 0x34) ? grown : rds32(g_sndds + 0x34)));
            wr32(g_sndds + 0x44, 0);
        }
        return;
    }
    const std::int32_t steady = rds32(g_sndds + 0x44) + 1;
    wr32(g_sndds + 0x44, static_cast<std::uint32_t>(steady));
    if (ahead < rds32(g_sndds + 0x40)) wr32(g_sndds + 0x40, static_cast<std::uint32_t>(ahead));
    if (steady > 2999 && steady == (steady / 10) * 10) {
        if (rds32(g_sndds + 0x40) > 0x10) wr32(g_sndds + 0x30, (rd32(g_sndds + 0x30) - 1u) & 0xffff0u);
        wr32(g_sndds + 0x40, static_cast<std::uint32_t>(frames));
    }
}

// SNDDRV_mixaudio(void**, int) @ 0x00590196: the 100 Hz server runs every rate / 100 frames (16-frame multiples) in step
// with the mix.
void SNDDRV_mixaudio(Addr outputs, std::int32_t frames) {
    Frame frame(0x10);
    const Addr cursors = frame.at();
    const std::uint32_t speakers = rd8(g_sndgs + 0x48);
    for (std::uint32_t i = 0; i < speakers; ++i) wr32(cursors + i * 4, rd32(outputs + i * 4));
    while (frames > 0) {
        if (rds32(g_sndds + 0x48) < 1) {
            wr32(g_sndds + 0x4c, rd32(g_sndds + 0x4c) + 1);
            SNDSYSI_100hzserver();
            const std::uint32_t tick = (static_cast<std::uint32_t>(static_cast<std::int32_t>(rd16(g_sndgs + 0x2a) * rds32(g_sndds + 0x4c)) / 100 - rds32(g_sndds + 0x50))) & 0xffffff0;
            wr32(g_sndds + 0x48, tick);
            wr32(g_sndds + 0x50, tick + rd32(g_sndds + 0x50));
            if (rds32(g_sndds + 0x4c) > 30000) {
                wr32(g_sndds + 0x4c, 0);
                wr32(g_sndds + 0x50, 0);
            }
        }
        std::int32_t n = rds32(g_sndds + 0x48);
        if (n < frames) {
            frames -= n;
            wr32(g_sndds + 0x48, 0);
        } else {
            wr32(g_sndds + 0x48, static_cast<std::uint32_t>(n - frames));
            n = frames;
            frames = 0;
        }
        _MIX_audio(cursors, n);
        SNDPKTPLAYI_flushcallbackdata();
        if (rd8(g_sndgs + 0x40) == 0) {
            wr32(cursors, rd32(cursors) + (static_cast<std::uint32_t>(n) << (rd8(g_sndgs + 0x48) & 0x1f)));
        } else {
            for (std::uint32_t i = 0; i < rd8(g_sndgs + 0x48); ++i) wr32(cursors + i * 4, rd32(cursors + i * 4) + static_cast<std::uint32_t>(n) * 2);
        }
    }
    if (rd8(g_snddrv + 5) != 0) SNDDRV_staticserve();
}

// SNDPKTPLAYI_flushcallbackdata() @ 0x00596700: the packet players' queued callbacks (_sndpps); the game has none.
void SNDPKTPLAYI_flushcallbackdata() {
    if (rds32(g_sndpps) == 0) return;
    static platform::UnwiredSite site{"sndsys: packet player callbacks", __FILE__, __LINE__};
    platform::ReportUnwired(site);
    wr32(g_sndpps, 0);
}

// SNDDRV_staticserve() @ 0x0058fe68 / SNDDRV_dynamicserve() @ 0x0058fee8: hardware and streamed voices only.
void SNDDRV_staticserve() {
    const std::uint32_t skip = rd32(kStaticSkip) + 1;
    wr32(kStaticSkip, skip);
    if (skip & 3) return;
    for (std::int32_t v = rd8(g_sndgs + 0x2e); v < rds16(g_sndgs + 0x170); ++v) {
        if (rd32(static_cast<Addr>(v) * 0x104 + rd32(g_snddrv + 0x1c) + 0x100) != 0) {
            static platform::UnwiredSite site{"sndsys: SNDDRV_staticserve hardware voice", __FILE__, __LINE__};
            platform::ReportUnwired(site);
        }
    }
}
void SNDDRV_dynamicserve() {
    static platform::UnwiredSite site{"sndsys: SNDDRV_dynamicserve streamed voices", __FILE__, __LINE__};
    platform::ReportUnwired(site);
}

// SNDDRV_directserver() @ 0x005906a0
void SNDDRV_directserver() {
    SNDI_mutexlock();
    SNDDX_serve();
    SNDI_mutexunlock();
}

// The timer's two flags, _snddrv+0 (the thread is running) and +1 (keep running): bytes of the arena that the service thread
// and the game's thread both use, so they are read and written atomically in place.
static bool TimerFlag(Addr a) {
    const std::uint8_t* p = Host(a);
    return p && __atomic_load_n(p, __ATOMIC_ACQUIRE) != 0;
}
static void SetTimerFlag(Addr a, std::uint8_t v) {
    if (std::uint8_t* p = Host(a)) __atomic_store_n(p, v, __ATOMIC_RELEASE);
}

// SNDDRV_wintimer(void*) @ 0x005906b6: the service thread: the two user hooks, a serve, then sleep 2 * _sndgs+0x34 ms.
void SNDDRV_wintimer() {
    while (TimerFlag(g_snddrv + 1)) {
        if (rd32(g_sndgs + 0x228) != 0 || rd32(g_sndgs + 0x22c) != 0) {
            static platform::UnwiredSite site{"sndsys: SNDDRV_wintimer user hooks", __FILE__, __LINE__};
            platform::ReportUnwired(site);
        }
        SNDDRV_directserver();
        const std::uint32_t ms = static_cast<std::uint32_t>(static_cast<float>(rd8(g_sndgs + 0x34)) + static_cast<float>(rd8(g_sndgs + 0x34)));
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    }
    SetTimerFlag(g_snddrv, 0);
}

// SNDDRV_createwintimer() @ 0x0058ec96 / SNDDRV_destroywintimer() @ 0x0058ece0. With SetManualServe(true) (the tests) no
// thread starts and the caller serves.
void SNDDRV_createwintimer() {
    SetTimerFlag(g_snddrv, 1);
    SetTimerFlag(g_snddrv + 1, 1);
    if (gManualServe) {
        SetTimerFlag(g_snddrv, 0);
        return;
    }
    // A process that quits without restoring SNDSYS would leave the thread serving while the arena and its locks are destroyed
    // (static destructors): it is stopped first. A handler registered now runs before the destructors of the statics that
    // already exist.
    static const bool stopAtExit = (std::atexit([] { if (TimerFlag(g_snddrv + 1)) SNDDRV_destroywintimer(); }), true);
    (void)stopAtExit;
    std::thread(SNDDRV_wintimer).detach();   // pthread_create, never joined (the stop flag ends it)
}
void SNDDRV_destroywintimer() {
    SetTimerFlag(g_snddrv + 1, 0);
    while (TimerFlag(g_snddrv)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

}  // namespace sndsys
