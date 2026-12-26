#include "platform/CityLock.h"
#include "sc4/NetworkManager.h"

#include "sc4/Lot.h"
#include "sc4/NetworkOccupant.h"
#include "sc4/Exemplar.h"
#include "sc4/NetworkOccupantWithPreBuiltModel.h"
#include "sc4/NetworkTool.h"   // eNetworkType enumerators, kNetworkTypeCount, kFlagForNetworkType
#include "platform/Unwired.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>

namespace sc4 {

static_assert(kNetworkToolCount == static_cast<std::size_t>(kNetworkTypeCount),
              "the tool array is indexed by cISC4NetworkManager::eNetworkType");

namespace {
INetworkManagerHost* g_host = nullptr;

// kResolverTypeForClass @ 0x100a194fc: the tool each destroy class goes through.
constexpr eNetworkType kNetworkDestroyResolverTypes[3] = {kNetworkRoad, kNetworkPipe, kNetworkSubway};

// The two tiny topology tables every network walk in the class uses
// (nSC4Networks::kNextX @ 0x100a19550 and kNextZ @ 0x100a19560, read with scripts/macho_read.py).
[[maybe_unused]] constexpr int kNextX[4] = {-1, 0, 1, 0};
[[maybe_unused]] constexpr int kNextZ[4] = {0, -1, 0, 1};

// cISC4NetworkOccupant query helper: on success *out is the interface pointer with one reference, as
// QueryInterface hands it back (the original stores it without a cast and releases it explicitly).
NetworkOccupantViewProvider g_viewProvider = nullptr;

bool QueryNetworkOccupant(cISC4Occupant* occupant, INetworkManagerOccupant** out) {
    *out = nullptr;
    if (occupant == nullptr) return false;
    if (g_viewProvider != nullptr) {
        *out = g_viewProvider(occupant);
        return *out != nullptr;
    }
    void* raw = nullptr;
    if (!occupant->QueryInterface(kGZIID_cISC4NetworkOccupant, &raw) || raw == nullptr) return false;
    *out = static_cast<INetworkManagerOccupant*>(raw);
    return true;
}

// The DoMessage callback the occupant manager's IterateOccupants call runs (0x100170886). It is a nested class
// in the original (cSC4NetworkManager::DoMessage::cRefreshBridgeModels::Go); the port keeps the shape.
struct cRefreshBridgeModels {
    static bool Go(cISC4Occupant* occupant, void* context);
};

}  // namespace

// cSC4NetworkTool::kNetworkTypeNames @ 0x100a7a8a0: the thirteen type names, the same strings the "Shadow
// edge remapping" section matches case-insensitively (the binary stores pointers 0x1009f08d6..0x1009f0929).
const char* const kNetworkTypeNameTable[kNetworkToolCount] = {
    "Road", "Rail", "Highway", "Street", "Pipe", "PowerLine", "Avenue",
    "Subway", "LightRail", "Monorail", "OneWayRoad", "DirtRoad", "GroundHighway",
};

INetworkManagerHost* NetworkManagerHost() { return g_host; }
void SetNetworkManagerHost(INetworkManagerHost* host) { g_host = host; }
void SetNetworkOccupantViewProvider(NetworkOccupantViewProvider provider) { g_viewProvider = provider; }

// ============================================================================================================
// construction / destruction
// ============================================================================================================

// 0x10016dffe. The three vptrs go in at +0/+8/+0x10, the counters and the region rectangle are reset, all
// containers are default-constructed and Reload reads the remap resource. Note +0x1c/+0x1d are cleared
// separately from +0x1e (the inited flag then the path/region flags).
cSC4NetworkManager::cSC4NetworkManager() {
    refCount_ = 0;
    inited_ = false;
    ukPathMapping_ = false;
    extendRegion_ = false;
    regionMinX_ = 0x7fffffff;
    regionMinZ_ = 0x7fffffff;
    regionMaxX_ = -1;
    regionMaxZ_ = -1;
    Reload();
}

// The destructor body (0x10016e486). Shutdown releases the tracked occupants, the retrofit list and the
// tools; the loop below then releases any tool Shutdown did not see (when the object was never Init'ed) in
// the original's descending order +0x168..+0x108. The containers free their own storage.
cSC4NetworkManager::~cSC4NetworkManager() {
    Shutdown();
    for (int type = kNetworkTypeCount - 1; type >= 0; --type) {
        INetworkManagerTool* tool = networkTools_[type];
        if (tool != nullptr) {
            networkTools_[type] = nullptr;
            tool->Release();
        }
    }
    // Quirk kept: the construction crews in +0xf0 keep their references (the original only frees the vector
    // storage in the destructor; only message 0x26d31ec2 releases the crews).
}

// ============================================================================================================
// COM identity
// ============================================================================================================

// 0x100170e1e: iid 1 and 0xa9764c8c answer the primary object, 0xe4fda3d4 the cIGZSerializable sub-object
// (+0x10) and 0x452294aa the cIGZMessageTarget2 one (+8). It re-enters AddRef through vslot 8.
bool cSC4NetworkManager::QueryInterface(std::uint32_t iid, void** out) {
    if (out == nullptr) return false;
    if (iid == 1 || iid == kGZIID_cISC4NetworkManager) {
        *out = static_cast<cISC4NetworkManager*>(this);
    } else if (iid == kGZIID_cIGZSerializable) {
        *out = static_cast<cIGZSerializable*>(this);
    } else if (iid == kGZIID_cIGZMessageTarget2) {
        *out = static_cast<cIGZMessageTarget2*>(this);
    } else {
        return false;
    }
    AddRef();
    return true;
}

// 0x10016f38a: the counter starts at 0 in the constructor.
std::uint32_t cSC4NetworkManager::AddRef() { return ++refCount_; }

// 0x100170e7e: only a count above one survives; otherwise the object calls its deleting destructor (vslot
// 0xc8 = 200) and returns 0.
std::uint32_t cSC4NetworkManager::Release() {
    if (refCount_ > 1) return --refCount_;
    delete this;
    return 0;
}

std::uint32_t cSC4NetworkManager::GetGZCLSID() const { return kGZCLSID_cSC4NetworkManager; }

// ============================================================================================================
// remap tables (Reload and its four ini callbacks)
// ============================================================================================================

// 0x10016e1ec. Clears the four tables and reads them from the {0, 0x8a5971c5, 0x8a5993b9} ini resource. The
// resource open and the file object are behind the host seam (SC4GetResourceAsFile); the ini is deleted at the
// end, which releases the file (cRZIniFile owns one reference).
void cSC4NetworkManager::Reload() {
    textureRemaps_.clear();
    shadowTextureRemaps_.clear();
    shadowRemapByEdges_.clear();
    pathRemaps_.clear();
    if (g_host == nullptr) return;
    cRZIniFile* ini = g_host->OpenNetworkIni();
    if (ini == nullptr) return;
    ini->EnumEntries(cRZString("Texture remapping"), &cSC4NetworkManager::AddTextureRemapEntryCallback, this);
    ini->EnumEntries(cRZString("Shadow remapping"), &cSC4NetworkManager::AddShadowRemapEntryCallback, this);
    ini->EnumEntries(cRZString("Shadow edge remapping"),
                     &cSC4NetworkManager::AddShadowRemapByEdgesEntryCallback, this);
    ini->EnumEntries(cRZString("UK path remapping"), &cSC4NetworkManager::AddPathRemapEntryCallback, this);
    delete ini;
}

// 0x10016ec7e. Straight append (the original's push_back; the vector's slow path is libc++).
void cSC4NetworkManager::AddTextureMapping(std::uint32_t matchValue, std::uint32_t matchMask,
                                           std::uint32_t addValue, std::uint32_t transformMask,
                                           std::uint8_t alphaDelta, bool continues,
                                           std::uint32_t subtractMask) {
    TextureRemapEntry entry;
    entry.matchValue = matchValue;
    entry.matchMask = matchMask;
    entry.addValue = addValue;
    entry.transformMask = transformMask;
    entry.subtractMask = subtractMask;
    entry.alphaDelta = alphaDelta;
    entry.continues = continues;
    entry.padding = 0;   // the original copies two uninitialised stack bytes here (never read)
    textureRemaps_.push_back(entry);
}

// 0x10016edc8: the same record in the "Shadow remapping" vector (+0x88). The two functions are separate in the
// binary even though the body is identical.
void cSC4NetworkManager::AddShadowMapping(std::uint32_t matchValue, std::uint32_t matchMask,
                                          std::uint32_t addValue, std::uint32_t transformMask,
                                          std::uint8_t alphaDelta, bool continues, std::uint32_t subtractMask) {
    TextureRemapEntry entry;
    entry.matchValue = matchValue;
    entry.matchMask = matchMask;
    entry.addValue = addValue;
    entry.transformMask = transformMask;
    entry.subtractMask = subtractMask;
    entry.alphaDelta = alphaDelta;
    entry.continues = continues;
    entry.padding = 0;
    shadowTextureRemaps_.push_back(entry);
}

// 0x10016ee80. "value" is "match, mask, add, transform, alphaLow2, alphaBit7, continue, subtract" in hex/decimal.
// The original scans with " %lx , %lx , %lx , %lx , %d , %d , %d , %lx" into two-slot stack words; the port
// scans into unsigned long and narrows (the sscanf %lx mismatch is why the original's words overlap).
void cSC4NetworkManager::AddTextureRemapEntryCallback(const cRZString& key, const cRZString& value,
                                                     void* context) {
    (void)key;
    auto* self = static_cast<cSC4NetworkManager*>(context);
    unsigned long a = 0, b = 0, c = 0, d = 0, last = 0;
    int alphaLow = 0, alphaBit7 = 0, continues = 0;
    const int fields = std::sscanf(value.ToChar(), " %lx , %lx , %lx , %lx , %d , %d , %d , %lx", &a, &b,
                                   &c, &d, &alphaLow, &alphaBit7, &continues, &last);
    if (fields < 4) return;
    const auto threshold = static_cast<std::uint8_t>(((alphaBit7 != 0) << 7) | (alphaLow & 3));
    self->AddTextureMapping(static_cast<std::uint32_t>(a), static_cast<std::uint32_t>(b),
                            static_cast<std::uint32_t>(c), static_cast<std::uint32_t>(d), threshold,
                            continues != 0, static_cast<std::uint32_t>(last));
}

// 0x10016ef53: the identical parser feeding the shadow vector.
void cSC4NetworkManager::AddShadowRemapEntryCallback(const cRZString& key, const cRZString& value,
                                                    void* context) {
    (void)key;
    auto* self = static_cast<cSC4NetworkManager*>(context);
    unsigned long a = 0, b = 0, c = 0, d = 0, last = 0;
    int alphaLow = 0, alphaBit7 = 0, continues = 0;
    const int fields = std::sscanf(value.ToChar(), " %lx , %lx , %lx , %lx , %d , %d , %d , %lx", &a, &b,
                                   &c, &d, &alphaLow, &alphaBit7, &continues, &last);
    if (fields < 4) return;
    const auto threshold = static_cast<std::uint8_t>(((alphaBit7 != 0) << 7) | (alphaLow & 3));
    self->AddShadowMapping(static_cast<std::uint32_t>(a), static_cast<std::uint32_t>(b),
                           static_cast<std::uint32_t>(c), static_cast<std::uint32_t>(d), threshold,
                           continues != 0, static_cast<std::uint32_t>(last));
}

// 0x10016f026. "name, piece, add, transform, alphaLow2, alphaBit7": the name selects the network type by
// case-insensitive comparison with kNetworkTypeNames; unknown names are dropped. Duplicates are allowed (the
// original inserts through __insert_multi).
void cSC4NetworkManager::AddShadowRemapByEdgesEntryCallback(const cRZString& key, const cRZString& value,
                                                           void* context) {
    (void)key;
    auto* self = static_cast<cSC4NetworkManager*>(context);
    char name[65] = {};
    unsigned long piece = 0, add = 0, transform = 0;
    int alphaLow = 0, alphaBit7 = 0;
    const int fields = std::sscanf(value.ToChar(), " %64[^, ] , %lx , %lx , %lx , %d , %d", name, &piece,
                                   &add, &transform, &alphaLow, &alphaBit7);
    if (fields < 4) return;
    for (std::uint32_t type = 0; type < kNetworkTypeCount; ++type) {
        if (::strcasecmp(name, kNetworkTypeNameTable[type]) != 0) continue;
        ShadowRemapByEdgesEntry entry;
        entry.networkType = type;
        entry.addValue = static_cast<std::uint32_t>(add);
        entry.transformMask = static_cast<std::uint32_t>(transform);
        entry.alphaDelta = static_cast<std::uint8_t>(((alphaBit7 != 0) << 7) | (alphaLow & 3));
        self->shadowRemapByEdges_.emplace(static_cast<std::uint32_t>(piece), entry);
        return;
    }
}

// 0x10016f138: "match, mask, add, transform".
void cSC4NetworkManager::AddPathRemapEntryCallback(const cRZString& key, const cRZString& value,
                                                   void* context) {
    (void)key;
    auto* self = static_cast<cSC4NetworkManager*>(context);
    unsigned long a = 0, b = 0, c = 0, d = 0;
    if (std::sscanf(value.ToChar(), " %lx , %lx , %lx , %lx", &a, &b, &c, &d) < 4) return;
    PathRemapEntry entry;
    entry.matchValue = static_cast<std::uint32_t>(a);
    entry.matchMask = static_cast<std::uint32_t>(b);
    entry.addValue = static_cast<std::uint32_t>(c);
    entry.transformMask = static_cast<std::uint32_t>(d);
    self->pathRemaps_.push_back(entry);
}

// 0x10016ec20. Preview texture remap: the first matching entry transforms the texture; the alpha delta is
// added (bit 7 clear) or subtracted through (delta + 8) (bit 7 set), then masked with 0x83 (quirk: not 0x7f).
// A matching entry ends the scan unless its continue byte is set (the ini's "continue: if '1', continue processing
// rules after this one"); then the scan goes on with the new values (Windows 0x00610ad0, Mac i386 0x001108ea).
std::uint32_t cSC4NetworkManager::MapPreviewTexture(std::uint32_t texture, std::uint8_t& alpha) {
    for (const TextureRemapEntry& entry : textureRemaps_) {
        if ((entry.matchMask & texture) != entry.matchValue) continue;
        const signed char delta = static_cast<signed char>(entry.alphaDelta);
        std::uint8_t newAlpha;
        if (delta < 0) {
            newAlpha = static_cast<std::uint8_t>((delta + 8) - alpha);
        } else {
            newAlpha = static_cast<std::uint8_t>(delta + alpha);
        }
        texture = ((entry.transformMask & texture) + entry.addValue) - (texture & entry.subtractMask);
        alpha = static_cast<std::uint8_t>(newAlpha & 0x83);
        if (!entry.continues) return texture;
    }
    return texture;
}

// 0x10016ece4. Shadow remap. An entry with a non-zero add word is applied directly; a zero one looks the
// fourth argument up in the "by edges" multimap and uses the first entry whose network type flag equals
// (network & 0x304). Either way the *vector* entry's alpha delta then adjusts the alpha, and the scan ends unless
// its continue byte is set (Windows 0x00611d50). Note the map entry replaces the alpha before the vector delta is applied (original behaviour).
std::uint32_t cSC4NetworkManager::MapShadowTexture(std::uint32_t texture, std::uint8_t& alpha,
                                                   std::uint32_t network, std::uint32_t piece) {
    platform::AssertNotPreparing("cSC4NetworkManager::MapShadowTexture");
    for (const TextureRemapEntry& entry : shadowTextureRemaps_) {
        if ((entry.matchMask & texture) != entry.matchValue) continue;
        if (entry.addValue == 0) {
            const auto range = shadowRemapByEdges_.equal_range(piece);
            bool applied = false;
            for (auto it = range.first; it != range.second; ++it) {
                if (kFlagForNetworkType[it->second.networkType] == (network & 0x304)) {
                    texture = (texture & it->second.transformMask) + it->second.addValue;
                    alpha = it->second.alphaDelta;
                    applied = true;
                    break;
                }
            }
            if (!applied) continue;
        } else {
            texture = ((entry.transformMask & texture) + entry.addValue) - (texture & entry.subtractMask);
        }
        const signed char delta = static_cast<signed char>(entry.alphaDelta);
        const std::uint8_t newAlpha =
            delta < 0 ? static_cast<std::uint8_t>((delta + 8) - alpha) : static_cast<std::uint8_t>(delta + alpha);
        alpha = static_cast<std::uint8_t>(newAlpha & 0x83);
        if (!entry.continues) return texture;
    }
    return texture;
}

// 0x10016ee44. UK path mapping is only applied when the language flag Init stores in +0x1d is set.
std::uint32_t cSC4NetworkManager::MapPath(std::uint32_t path) {
    if (!ukPathMapping_) return path;
    for (const PathRemapEntry& entry : pathRemaps_) {
        if ((entry.matchMask & path) == entry.matchValue) {
            return (path & entry.transformMask) + entry.addValue;
        }
    }
    return path;
}

// ============================================================================================================
// the thirteen network tools
// ============================================================================================================

// 0x100170b.. (the repeated block in Init): keep one AddRef'd tool per type.
void cSC4NetworkManager::SetNetworkTool(eNetworkType type, INetworkManagerTool* tool) {
    const auto index = static_cast<std::size_t>(type);
    if (index >= static_cast<std::size_t>(kNetworkTypeCount)) return;
    if (networkTools_[index] == tool) return;
    if (tool != nullptr) tool->AddRef();
    INetworkManagerTool* previous = networkTools_[index];
    networkTools_[index] = tool;
    if (previous != nullptr) previous->Release();
}

void cSC4NetworkManager::GetDiagnostics(std::size_t remapSizes[4], bool& ukPathMapping, std::size_t& tracked) const {
    remapSizes[0] = textureRemaps_.size();
    remapSizes[1] = shadowTextureRemaps_.size();
    remapSizes[2] = shadowRemapByEdges_.size();
    remapSizes[3] = pathRemaps_.size();
    ukPathMapping = ukPathMapping_;
    tracked = trackedOccupants_.size();
}

// 0x10016e6c8. create == false hands out the borrowed tool Init made (the caller AddRefs it);
// create == true allocates a fresh one and does *not* store it. Out-of-range types answer null.
INetworkManagerTool* cSC4NetworkManager::GetNetworkTool(eNetworkType type, bool create) {
    platform::AssertNotPreparing("cSC4NetworkManager::GetNetworkTool");
    if (static_cast<std::uint32_t>(type) >= static_cast<std::uint32_t>(kNetworkTypeCount)) return nullptr;
    if (!create) return networkTools_[static_cast<std::size_t>(type)];
    if (g_host == nullptr) return nullptr;
    // The original switch: 0x638-byte cSC4NetworkTool(new, 0/1/2/3/6/8/9/10/11/12), 0x698 cSC4PipeTool,
    // 0x6e8 cSC4PowerLineTool, 0x698 cSC4SubwayTool. Those classes are behind the host factory.
    return g_host->CreateNetworkTool(type);
}

// ============================================================================================================
// occupants that ask to be tracked / the removal queue
// ============================================================================================================

// 0x10016e8d8. Two modes.
//  * run immediately (queue inactive): for each of the three class masks, gather the occupants whose
//    cISC4NetworkOccupant::GetNetworkFlags (+0x60) intersects the mask and let that group's tool
//    (resolver types 0, 4, 7 = road, pipe, subway) destroy them through vslot 0x190.
//  * queue (queue active): AddRef every occupant and push it into +0xb8 (QueueRemovals drains it later).
void cSC4NetworkManager::DestroyNetworkOccupants(const ilist<cISC4Occupant*>& occupants) {
    platform::AssertCityOwner("cSC4NetworkManager::DestroyNetworkOccupants");
    if (!removalQueueActive_) {
        for (int group = 0; group < 3; ++group) {
            std::vector<INetworkManagerOccupant*> filtered;
            for (cISC4Occupant* occupant : occupants) {
                INetworkManagerOccupant* networkOccupant = nullptr;
                if (!QueryNetworkOccupant(occupant, &networkOccupant)) continue;
                if ((networkOccupant->GetNetworkFlags() & kNetworkDestroyClassMasks[group]) != 0) {
                    filtered.push_back(networkOccupant);
                    networkOccupant->AddRef();   // the QI reference is handed to the tool; take one more
                }
                networkOccupant->Release();
            }
            if (filtered.empty()) continue;
            INetworkManagerTool* tool = GetNetworkTool(kNetworkDestroyResolverTypes[group], false);
            if (tool == nullptr) continue;   // the original calls through null here (quirk, guarded)
            tool->AddRef();
            tool->Init();
            tool->DestroyOccupantsAndResolve(filtered);
            tool->Shutdown();
            tool->Release();
        }
        return;
    }
    for (cISC4Occupant* occupant : occupants) {
        if (occupant == nullptr) continue;
        occupant->AddRef();
        removalQueue_.push_back(occupant);
    }
}

// 0x10016eaee. Turns the queue on/off; turning it off drains it: sort by pointer, release the duplicates
// (every queued entry owns one reference), let DestroyNetworkOccupants run the tools and hand the list to the
// occupant manager so it releases the entries' references and the occupants leave the city.
void cSC4NetworkManager::QueueRemovals(bool queue) {
    if (removalQueueActive_ == queue) return;
    removalQueueActive_ = queue;
    if (queue) return;
    if (removalQueue_.empty()) return;
    std::sort(removalQueue_.begin(), removalQueue_.end(), [](cISC4Occupant* a, cISC4Occupant* b) {
        return reinterpret_cast<std::uintptr_t>(a) < reinterpret_cast<std::uintptr_t>(b);
    });
    ilist<cISC4Occupant*> unique;
    cISC4Occupant* previous = nullptr;
    for (cISC4Occupant* occupant : removalQueue_) {
        if (occupant == previous) {
            if (occupant != nullptr) occupant->Release();   // duplicate queue entries hold one reference each
        } else {
            unique.push_back(occupant);
            previous = occupant;
        }
    }
    removalQueue_.clear();
    DestroyNetworkOccupants(unique);
    if (g_host != nullptr) {
        if (INetworkManagerOccupantManager* manager = g_host->OccupantManager()) manager->ReleaseOccupantList(unique);
    }
    unique.clear();
}

// i386 0x00112768. Pieces of old saves (version < 8) were queued by their Init: each one still flagged has its whole intersection
// collected; the intersection's origin piece names the old piece (its path override) and its rotation. An old piece found in
// kOldIntxPieceToNewIntxPiece gives every piece of the intersection its new id: the new base + its offset from the
// intersection's corner in the origin's frame (x * 0x100 + z * 0x10), the pre-built model of that id when one exists, no path
// override, the new quad, and the retrofit flag cleared; each piece posts 0x99ef1145.
void cSC4NetworkManager::Retrofit() {
    platform::AssertCityOwner("cSC4NetworkManager::Retrofit");
    struct Pair { std::uint32_t oldPiece, newPiece; };
    static constexpr Pair kOldIntxPieceToNewIntxPiece[11] = {   // i386 0x008448a0 (the 11th pair is the zero terminator)
        {0x02010000, 0x0c000000}, {0x02010100, 0x0c001000}, {0x02010200, 0x0c002000}, {0x02010300, 0x0c003000},
        {0x02011000, 0x0c004000}, {0x02011100, 0x0c005000}, {0x02011200, 0x0c006000}, {0x02012000, 0x0c008000},
        {0x02012100, 0x0c009000}, {0x02012200, 0x0c00a000}, {0x02012300, 0x0c00b000}};
    // (anonymous namespace)::ReverseTransformPoint (i386 0x00110386): undo a piece's flip and rotation on a cell offset.
    const auto reverse = [](long& x, long& z, std::uint8_t rotation) {
        if (rotation & 0x80) x = -x;
        if (rotation & 2) { x = -x; z = -z; }
        if (rotation & 1) { const long t = x; x = z; z = -t; }
    };
    if (std::getenv("SC4_NETDEBUG")) std::fprintf(stderr, "network manager: retrofit message, %zu queued\n", retrofitList_.size());
    if (retrofitList_.empty()) return;
    INetworkManagerHost* host = NetworkManagerHost();
    for (cISC4Occupant* queued : retrofitList_) {
        auto* piece = dynamic_cast<cSC4NetworkOccupant*>(queued);
        if (!host || !piece || !piece->CheckForRetrofit()) continue;               // vslot 0x18
        ilist<cISC4Occupant*> pieces;
        CollectIntersectionPieces(piece, pieces, piece);                           // this vslot 0x30
        int ox = 0, oz = 0;
        cSC4NetworkOccupant* origin = piece->GetComplexPieceOrigin(ox, oz) ? host->FirstNetworkOccupantAt(ox, oz, 0x1f4f) : nullptr;
        if (origin) {
            const std::uint32_t oldPiece = origin->GetPathIDOverride();             // vslot 0xd0
            const std::uint8_t rotation = origin->GetRotationAndFlip();              // vslot 0x68
            std::uint32_t newBase = 0;
            for (const Pair& pair : kOldIntxPieceToNewIntxPiece)
                if (pair.oldPiece == oldPiece) { newBase = pair.newPiece; break; }
            if (newBase != 0) {
                long minX = 0, minZ = 0;
                for (cISC4Occupant* entry : pieces) {
                    std::uint32_t x = 0, z = 0;
                    static_cast<cSC4NetworkOccupant*>(entry)->GetOccupiedCell(x, z);
                    long dx = static_cast<long>(x) - ox, dz = static_cast<long>(z) - oz;
                    reverse(dx, dz, rotation);
                    minX = minX <= dx ? minX : dx;
                    minZ = dz < minZ ? dz : minZ;
                }
                for (cISC4Occupant* entry : pieces) {
                    auto* p = static_cast<cSC4NetworkOccupant*>(entry);
                    std::uint32_t x = 0, z = 0;
                    p->GetOccupiedCell(x, z);
                    long dx = static_cast<long>(x) - ox, dz = static_cast<long>(z) - oz;
                    reverse(dx, dz, rotation);
                    const std::uint32_t id = static_cast<std::uint32_t>((dx - minX) * 0x100 + static_cast<long>(newBase) + (dz - minZ) * 0x10);
                    if (auto* prebuilt = dynamic_cast<cSC4NetworkOccupantWithPreBuiltModel*>(p)) {   // QI 0x49c1a034
                        if (cISCResExemplar* exemplar = host->PrebuiltModelExemplar(0xa8434037u, id)) {
                            const float offset[3] = {0.0f, 0.0f, 0.0f};
                            prebuilt->AddModel(exemplar, offset, static_cast<std::uint8_t>(rotation & 3));
                            exemplar->Release();
                        }
                    }
                    p->SetPathIDOverride(0);                                       // vslot 0xcc
                    p->SetQuadDraw(id, rotation);                                  // vslot 0x78
                    p->ClearNetworkFlag(0x2000000);
                    p->ClearNetworkFlag(0x4000000);
                    p->SetNetworkFlag(0x8000000);
                    p->SetRetrofitFlag(false);                                     // vslot 0x1c
                    p->PostOccupantMessage(0x99ef1145, 0);                         // cISC4Occupant vslot 0x3c
                    if (std::getenv("SC4_NETDEBUG"))
                        std::fprintf(stderr, "network manager: retrofit %u,%u old %08x -> piece %08x rotation %02x\n", x, z, oldPiece, id, rotation);
                }
            }
            origin->Release();
        }
        for (cISC4Occupant* entry : pieces) entry->Release();
    }
    if (std::getenv("SC4_NETDEBUG")) std::fprintf(stderr, "network manager: retrofit pass over %zu queued pieces\n", retrofitList_.size());
    for (cISC4Occupant* queued : retrofitList_) if (queued) queued->Release();   // the list's references (AddToRetrofitList)
    retrofitList_.clear();
}

// 0x1001700d8. When the view rotation changes, every network occupant in the city is asked to rebuild its
// rotation-dependent state (occupant manager vslot 0x120 = GetOccupantsByBBox with a null rectangle, type
// 0xc772bf98, unlimited; then cISC4NetworkOccupant vslot 0x170 on each). The list entries carry one reference:
// the QI reference is released after the call and the list reference is released by the loop itself; the
// original then clears the list (the nodes have already lost their references — a double clear is avoided
// because GetOccupantsByBBox itself does not take references beyond the list's).
void cSC4NetworkManager::DoViewRotationChange(int oldRotation, int newRotation) {
    if (oldRotation == newRotation) return;
    // Port (built-in mod "simthread"): the mark (kNetworkFlagLightingDirty) has no reader and a load drops it, but the walk over all
    // roads holds up the new view, 54 ms in a 512 city. Off, lockstep and tutorial cities (another mode) are marked as before.
    if (platform::CitySimThreadMode() == platform::SimThreadMode::Normal) return;
    if (g_host == nullptr) return;
    INetworkManagerOccupantManager* manager = g_host->OccupantManager();
    if (manager == nullptr) return;
    ilist<cISC4Occupant*> occupants;
    manager->GetOccupantsByBBox(occupants, nullptr, nullptr, kNetworkOccupantType, 0xffffffffu);
    for (cISC4Occupant* occupant : occupants) {
        if (occupant == nullptr) continue;
        INetworkManagerOccupant* networkOccupant = nullptr;
        if (QueryNetworkOccupant(occupant, &networkOccupant)) {
            networkOccupant->MarkLightingUpdateNeeded();
            networkOccupant->Release();
        }
        occupant->Release();
    }
    occupants.clear();
}

// 0x100171c50. Takes one reference and prepends (the original links the node right after the sentinel; list
// order is not observable to any recovered caller).
void cSC4NetworkManager::AddToRetrofitList(cISC4Occupant* occupant) {
    if (occupant == nullptr) return;
    occupant->AddRef();
    retrofitList_.push_front(occupant);
    static const bool trace = std::getenv("SC4_NETDEBUG") != nullptr;
    if (trace && retrofitList_.size() % 50 == 1) std::fprintf(stderr, "network manager: %zu pieces queued for retrofit\n", retrofitList_.size());
}

// ============================================================================================================
// construction crews
// ============================================================================================================

// 0x10016f1dc
void cSC4NetworkManager::RegisterConstructionCrew(INetworkManagerCrew* crew) {
    if (crew == nullptr) return;
    constructionCrews_.push_back(crew);
    crew->AddRef();
}

// 0x10016f226: remove the first match and drop its reference. A crew that is not registered is ignored.
void cSC4NetworkManager::UnregisterConstructionCrew(INetworkManagerCrew* crew) {
    const auto it = std::find(constructionCrews_.begin(), constructionCrews_.end(), crew);
    if (it == constructionCrews_.end()) return;
    constructionCrews_.erase(it);
    if (crew != nullptr) crew->Release();
}

// ============================================================================================================
// pipe / subway forwarders and the occupant filters (all unrecovered neighbours behind the host seam)
// ============================================================================================================

// 0x10016f2a8: cSC4SubwayOccupantFilter::IsOccupantSubwayStation @ 0x100192d40.
bool cSC4NetworkManager::IsOccupantSubwayStation(cISC4Occupant* occupant) {
    return g_host != nullptr && g_host->IsOccupantSubwayStation(occupant);
}

// 0x10016f2b6: cSC4PipeTool::FindPipeOccupant @ 0x1001932f0.
void cSC4NetworkManager::FindPipeOccupant(int x, int z, cSC4PipeOccupant*& out) {
    platform::AssertNotPreparing("cSC4NetworkManager::FindPipeOccupant");
    out = nullptr;
    if (g_host != nullptr) g_host->FindPipeOccupant(x, z, out);
}

// 0x10016f2c8: cSC4PipeTool::FindPipeConnectionOccupant @ 0x100193402.
void cSC4NetworkManager::FindPipeConnectionOccupant(int x, int z, cSC4PipeConnectionOccupant*& out) {
    out = nullptr;
    if (g_host != nullptr) g_host->FindPipeConnectionOccupant(x, z, out);
}

// 0x10016f2da / 0x10016f332: new(0x18) cSC4WaterOccupantFilter (vtable 0x100a7b338) / cSC4SubwayOccupantFilter
// (vtable 0x100a7af58), each with one reference.
cISC4OccupantFilter* cSC4NetworkManager::GetWaterOccupantFilter() {
    return g_host != nullptr ? g_host->CreateOccupantFilter(false) : nullptr;
}

cISC4OccupantFilter* cSC4NetworkManager::GetSubwayOccupantFilter() {
    return g_host != nullptr ? g_host->CreateOccupantFilter(true) : nullptr;
}

// 0x100171c3c: the English type name straight out of the shared table (no bounds check in the original).
const char* cSC4NetworkManager::GetEnglishNetworkName(eNetworkType type) {
    return kNetworkTypeNameTable[static_cast<std::uint32_t>(type)];
}

// ============================================================================================================
// persistence
// ============================================================================================================

// 0x100171cb2. u16 version 1, u32 count, then each occupant through SC4ReadGZSerializable(0xa821ef94, false);
// every read occupant is appended to the tracked-occupant vector (+0x30) with the reference the read returned.
// Returns !stream.GetError().
bool cSC4NetworkManager::Read(cIGZIStream& stream) {
    if (stream.GetError()) return false;
    std::uint16_t version = 0;
    if (!stream.GetUint16(version) || version != 1) return false;
    std::uint32_t count = 0;
    if (!stream.GetUint32(count)) return false;
    if (g_host == nullptr) return false;
    for (std::uint32_t i = count; i != 0; --i) {
        void* raw = nullptr;
        if (!g_host->ReadGZSerializable(stream, kGZIID_cISC4NetworkOccupant, &raw)) return false;
        trackedOccupants_.push_back(static_cast<INetworkManagerOccupant*>(raw));
    }
    return !stream.GetError();
}

// 0x100171d8c. u16 version 1, u32 count, then every tracked occupant.
bool cSC4NetworkManager::Write(cIGZOStream& stream) const {
    stream.SetUint16(1);
    stream.SetUint32(static_cast<std::uint32_t>(trackedOccupants_.size()));
    if (g_host == nullptr) return false;
    for (INetworkManagerOccupant* occupant : trackedOccupants_) {
        if (!g_host->WriteGZSerializable(stream, static_cast<const cIGZUnknown*>(occupant))) return false;
    }
    return !stream.GetError();
}

// ============================================================================================================
// Init / Shutdown
// ============================================================================================================

// 0x100170928. Quirk: everything after the language query (the eleven message registrations *and* the
// creation of the thirteen tools) only happens when the message server exists.
bool cSC4NetworkManager::Init() {
    if (inited_) return true;
    inited_ = true;
    ukPathMapping_ = !(g_host != nullptr && g_host->LanguageFlag());
    if (g_host == nullptr) return true;
    cIGZMessageServer2* messages = g_host->MessageServer();
    if (messages == nullptr) return true;
    for (std::uint32_t id : kNetworkManagerMessages) {
        messages->AddNotification(static_cast<cIGZMessageTarget2*>(this), id);
    }
    extendRegion_ = false;
    for (std::uint32_t type = 0; type < static_cast<std::uint32_t>(kNetworkTypeCount); ++type) {
        SetNetworkTool(static_cast<eNetworkType>(type), g_host->CreateNetworkTool(static_cast<eNetworkType>(type)));
    }
    return true;
}

// 0x100170ee6. Releases the tracked occupants, the retrofit list and the thirteen tools (ascending from
// +0x108; the destructor uses the descending order), then unregisters the messages (the original unregisters
// 0x26d31ec1 before 0x26d31ec2 here, the reverse of Init; kept).
bool cSC4NetworkManager::Shutdown() {
    if (!inited_) return true;
    inited_ = false;
    for (INetworkManagerOccupant* occupant : trackedOccupants_) {
        if (occupant != nullptr) occupant->Release();
    }
    trackedOccupants_.clear();
    for (cISC4Occupant* occupant : retrofitList_) {
        if (occupant != nullptr) occupant->Release();
    }
    retrofitList_.clear();
    for (int type = 0; type < static_cast<int>(kNetworkTypeCount); ++type) {
        INetworkManagerTool* tool = networkTools_[type];
        if (tool != nullptr) {
            networkTools_[type] = nullptr;
            tool->Release();
        }
    }
    if (g_host != nullptr) {
        if (cIGZMessageServer2* messages = g_host->MessageServer()) {
            static constexpr std::uint32_t kShutdownOrder[11] = {
                0xa6b79602, 0x278e6003, 0xea3b0af1, 0x6a3b0afd, 0x6ab97795, 0x26d31ec1,
                0x26d31ec2, 0x99ef1142, 0x99ef1143, 0xc9da96e8, 0xc9da96e9,
            };
            for (std::uint32_t id : kShutdownOrder) {
                messages->RemoveNotification(static_cast<cIGZMessageTarget2*>(this), id);
            }
        }
    }
    return true;
}

// ============================================================================================================
// messages
// ============================================================================================================

// 0x100170886: the "refresh bridge models" iteration callback (occupant manager slot 0x2c/IterateOccupants).
// A network occupant carrying flag 0x40000 that is visible (cISC4Occupant flag 4) is told its model changed.
// The original never releases the QueryInterface reference (leak quirk, kept).
bool cRefreshBridgeModels::Go(cISC4Occupant* occupant, void* context) {
    (void)context;
    if (occupant == nullptr) return true;
    INetworkManagerOccupant* networkOccupant = nullptr;
    if (!QueryNetworkOccupant(occupant, &networkOccupant) || networkOccupant == nullptr) return true;
    if (networkOccupant->HasNetworkFlag(0x40000) && occupant->IsFlagSet(kOccupantFlagVisible)) occupant->PostOccupantMessage(0x99ef1145, 0);
    networkOccupant->Release();   // i386 0x00111b8c releases the QueryInterface reference
    return true;
}

// 0x10016f3b4 (i386 0x00112dbe), every branch of the original:
//   0x99ef1142 / 0x99ef1143  track the network occupants that answer IsManagedGlobally (+0x28); the tracked
//                            vector owns the QI reference and drops it on removal (removal swaps the entry
//                            with the last one, exactly like the original).
//   0xa6b79602               two payload points whose second int is the view rotation; a change runs
//                            DoViewRotationChange (the original passes the message as `this`, which the callee
//                            never reads).
//   0xc9da96e8 / 0xc9da96e9  lights off / on: every tracked occupant that supports lighting (+0x1f0) gets
//                            SetLit(false/true, +0x1e8).
//   0x26d31ec1               Retrofit(), then — when the 24-hour clock answers "night" (+0xe0) — SetLit(true).
//   0x26d31ec2               clear the construction crews (+0xf0, each crew's vslot 0x28 = Shutdown, which must
//                            unregister itself) and release the thirteen tools in ascending order.
//   0x6ab97795               occupant manager IterateOccupants(Go, ..., type 0xc772bf98).
//   0xea3b0af1               reset the region rectangle and arm the extend flag (+0x1e).
//   0x278e6003               terrain heights changed: DoTerrainChanged.
//   0x6a3b0afd               the terrain edit ended: UpdateBuriedPiecesInRegion.
bool cSC4NetworkManager::DoMessage(cIGZMessage2* message) {
    if (message == nullptr) return true;
    const std::uint32_t type = message->GetType();
    switch (type) {
    case 0x99ef1142:      // occupant inserted
    case 0x99ef1143: {    // occupant removed
        // The original takes payload 1 through cIGZMessage2Standard ([10] +0x50) with a plain downcast (no
        // QueryInterface; a null payload crashes it too).
        auto* standard = static_cast<cIGZMessage2Standard*>(message);
        auto* occupant = static_cast<cISC4Occupant*>(standard->GetVoid1());
        if (occupant == nullptr) break;
        INetworkManagerOccupant* networkOccupant = nullptr;
        if (!QueryNetworkOccupant(occupant, &networkOccupant)) break;
        if (networkOccupant->IsManagedGlobally()) {
            if (type == 0x99ef1142) {
                trackedOccupants_.push_back(networkOccupant);   // owns the QI reference
                break;
            }
            const auto it = std::find(trackedOccupants_.begin(), trackedOccupants_.end(), networkOccupant);
            if (it != trackedOccupants_.end()) {
                (*it)->Release();
                *it = trackedOccupants_.back();
                trackedOccupants_.pop_back();
            }
        }
        networkOccupant->Release();
        break;
    }
    case 0xa6b79602: {   // view rotation changed
        auto* standard = static_cast<cIGZMessage2Standard*>(message);
        const auto* first = static_cast<const std::int32_t*>(standard->GetVoid1());
        const auto* second = static_cast<const std::int32_t*>(standard->GetVoid2());
        if (first != nullptr && second != nullptr && first[1] != second[1]) {
            DoViewRotationChange(first[1], second[1]);
        }
        break;
    }
    case 0xc9da96e8:   // lights off
    case 0xc9da96e9: { // lights on
        const bool lit = type == 0xc9da96e9;
        for (INetworkManagerOccupant* occupant : trackedOccupants_) {
            if (occupant != nullptr && occupant->SupportsLighting()) occupant->SetLit(lit);
        }
        break;
    }
    case 0x26d31ec1: {
        Retrofit();
        if (g_host != nullptr && g_host->IsNight()) {
            for (INetworkManagerOccupant* occupant : trackedOccupants_) {
                if (occupant != nullptr && occupant->SupportsLighting()) occupant->SetLit(true);
            }
        }
        break;
    }
    case 0x26d31ec2: {
        // Quirk kept: the crew is only shutdown; it has to unregister itself or this loop never ends.
        while (!constructionCrews_.empty()) {
            INetworkManagerCrew* crew = constructionCrews_.front();
            if (crew == nullptr) {
                constructionCrews_.erase(constructionCrews_.begin());
                continue;
            }
            crew->Shutdown();
        }
        for (std::uint32_t index = 0; index < static_cast<std::uint32_t>(kNetworkTypeCount); ++index) {
            INetworkManagerTool* tool = networkTools_[index];
            if (tool != nullptr) {
                networkTools_[index] = nullptr;
                tool->Release();
            }
        }
        break;
    }
    case 0x6ab97795: {
        if (g_host != nullptr) {
            if (INetworkManagerOccupantManager* manager = g_host->OccupantManager()) {
                manager->IterateOccupants(&cRefreshBridgeModels::Go, nullptr, kNetworkOccupantType);
            }
        }
        break;
    }
    case 0x278e6003:   // terrain heights changed: data1 = x0 << 16 | x1, data2 = z0 << 16 | z1, data4 = the reason
        DoTerrainChanged(message);
        break;
    case 0x6a3b0afd:   // the terrain edit ended: the buried pieces of the gathered rectangle follow the terrain
        UpdateBuriedPiecesInRegion();
        break;
    case 0xea3b0af1: {
        extendRegion_ = true;
        regionMinX_ = 0x7fffffff;
        regionMinZ_ = 0x7fffffff;
        regionMaxX_ = -1;
        regionMaxZ_ = -1;
        break;
    }
    default:
        break;
    }
    return true;
}

// i386 0x00112dbe, the 0x278e6003 branch. The changed cells (grown by one cell toward the origin, clipped to the city) join the
// rectangle the next 0x6a3b0afd handles (while 0xea3b0af1 armed the extend flag) or are handled at once. Unless the reason is 5,
// every network piece in the cells whose height at the four cell corners is no longer 0 .. 0.01 above the terrain is destroyed;
// reason 4 keeps all of them, every reason but 3 keeps the buried pieces (pipes, subways) and reason 6 keeps those with network
// flag 0x80000.
void cSC4NetworkManager::DoTerrainChanged(cIGZMessage2* message) {
    const auto data1 = static_cast<std::uint32_t>(static_cast<cIGZMessage2Standard*>(message)->GetData1());
    const auto data2 = static_cast<std::uint32_t>(static_cast<cIGZMessage2Standard*>(message)->GetData2());
    std::int32_t cellsX = 0, cellsZ = 0;
    if (g_host != nullptr) g_host->CityCellCounts(cellsX, cellsZ);
    std::int32_t minCell[2] = {static_cast<std::int32_t>((data1 >> 16) - 1), static_cast<std::int32_t>((data2 >> 16) - 1)};
    std::int32_t maxCell[2] = {static_cast<std::int32_t>(data1 & 0xffff), static_cast<std::int32_t>(data2 & 0xffff)};
    if (minCell[0] < 0) minCell[0] = 0;
    if (minCell[1] < 0) minCell[1] = 0;
    if (cellsX - 1 < maxCell[0]) maxCell[0] = cellsX - 1;
    if (cellsZ - 1 < maxCell[1]) maxCell[1] = cellsZ - 1;
    if (!extendRegion_) {
        regionMinX_ = minCell[0];
        regionMinZ_ = minCell[1];
        regionMaxX_ = maxCell[0];
        regionMaxZ_ = maxCell[1];
    } else {
        regionMinX_ = std::min(regionMinX_, minCell[0]);
        regionMaxX_ = std::max(regionMaxX_, maxCell[0]);
        regionMinZ_ = std::min(regionMinZ_, minCell[1]);
        regionMaxZ_ = std::max(regionMaxZ_, maxCell[1]);
    }
    const auto reason = static_cast<std::uint32_t>(static_cast<cIGZMessage2Standard*>(message)->GetData4());
    INetworkManagerOccupantManager* manager = g_host != nullptr ? g_host->OccupantManager() : nullptr;
    if (reason != 5 && manager != nullptr) {
        ilist<cISC4Occupant*> found;
        ilist<cISC4Occupant*> removed;
        manager->GetNetworkOccupantsByCells(found, minCell, maxCell, 0x1fff);
        for (cISC4Occupant* occupant : found) {
            auto* piece = dynamic_cast<cSC4NetworkOccupant*>(occupant);
            bool keep = piece == nullptr || reason == 4 ||
                        (reason != 3 && (piece->IsOfType(kNetworkPipe) || piece->IsOfType(kNetworkSubway)));
            if (!keep) {
                std::uint32_t x = 0, z = 0;
                piece->GetOccupiedCell(x, z);                                    // vslot 0xec
                const float x0 = static_cast<float>(static_cast<std::int32_t>(x) << 4);
                const float z0 = static_cast<float>(static_cast<std::int32_t>(z) << 4);
                const float corners[4][2] = {{x0, z0}, {x0 + 16.0f, z0}, {x0, z0 + 16.0f}, {x0 + 16.0f, z0 + 16.0f}};
                keep = true;
                for (const auto& corner : corners) {
                    const float above = piece->GetAltitude(corner[0], corner[1]) - g_host->TerrainAltitude(corner[0], corner[1]);
                    if (!(0.0f <= above && static_cast<double>(above) <= 0.01)) {   // [0x00a70e80] = 0.01
                        keep = false;
                        break;
                    }
                }
                if (!keep && reason == 6 && piece->HasNetworkFlag(0x80000)) keep = true;   // vslot 0x20
            }
            if (keep) occupant->Release();
            else removed.push_back(occupant);
        }
        DestroyNetworkOccupants(removed);                                        // vslot 0x18
        manager->ReleaseOccupantList(removed);
    }
    if (!extendRegion_) UpdateBuriedPiecesInRegion();
}

// i386 0x00112dbe from LAB_0011357b (also the whole 0x6a3b0afd branch): the pipes and subways in the gathered rectangle go to
// their tools' UpdateUndergroundOccupantTerrainHeights (each tool Init / Shutdown around the call), then the rectangle is reset.
void cSC4NetworkManager::UpdateBuriedPiecesInRegion() {
    if (regionMaxX_ < regionMinX_ || regionMaxZ_ < regionMinZ_) {
        extendRegion_ = false;
        return;
    }
    std::vector<std::vector<SC4PointU>> cells(kNetworkTypeCount);
    INetworkManagerOccupantManager* manager = g_host != nullptr ? g_host->OccupantManager() : nullptr;
    if (manager != nullptr) {
        ilist<cISC4Occupant*> found;
        const std::int32_t minCell[2] = {regionMinX_, regionMinZ_};
        const std::int32_t maxCell[2] = {regionMaxX_, regionMaxZ_};
        manager->GetNetworkOccupantsByCells(found, minCell, maxCell, 0x90);   // the pipe and subway flags
        std::list<cSC4NetworkOccupant*> pipes, subways;
        for (cISC4Occupant* occupant : found) {
            auto* piece = dynamic_cast<cSC4NetworkOccupant*>(occupant);
            for (std::uint32_t type = 0; piece != nullptr && type < static_cast<std::uint32_t>(kNetworkTypeCount); ++type) {
                if (!piece->IsOfType(type)) continue;                             // vslot 0x58
                SC4PointU cell;
                piece->GetOccupiedCell(cell.x, cell.z);
                cells[type].push_back(cell);
                if (type == kNetworkPipe) {
                    piece->AddRef();
                    pipes.push_back(piece);
                } else if (type == kNetworkSubway) {
                    piece->AddRef();
                    subways.push_back(piece);
                }
            }
            occupant->Release();
        }
        const auto update = [this, &cells](std::list<cSC4NetworkOccupant*>& pieces, eNetworkType type) {
            if (pieces.empty()) return;
            INetworkManagerTool* tool = GetNetworkTool(type, false);
            if (tool == nullptr) {
                for (cSC4NetworkOccupant* piece : pieces) piece->Release();
                pieces.clear();
                return;
            }
            tool->Init();
            tool->UpdateUndergroundOccupantTerrainHeights(cells[static_cast<std::size_t>(type)], pieces, type);
            tool->Shutdown();
        };
        update(pipes, kNetworkPipe);
        update(subways, kNetworkSubway);
    }
    regionMinZ_ = 0x7fffffff;
    regionMinX_ = 0x7fffffff;
    regionMaxX_ = -1;
    regionMaxZ_ = -1;
    extendRegion_ = false;
}

// The base answer: no buried pieces, the references go.
void INetworkManagerTool::UpdateUndergroundOccupantTerrainHeights(const std::vector<SC4PointT<std::uint32_t>>& cells,
                                                                  std::list<cSC4NetworkOccupant*>& pieces, eNetworkType type) {
    (void)cells;
    (void)type;
    for (cSC4NetworkOccupant* piece : pieces) piece->Release();
    pieces.clear();
}

// ============================================================================================================
// PARTIAL entry points (kept compiling and documented; see the header and the pending ledger)
// ============================================================================================================

// 0x100171064 — PARTIAL. Needs cSC4NetworkTool::GetCellInfo (0x1001b4bc0) plus the network tool's cell-info
// write (vslot 0x250) and the occupant removal path (occupant vslot 0x108/0x60, occupant manager +0xa8). Only
// the first test — the occupant answers cISC4Occupant::CanRemove(1) — is understood.
bool cSC4NetworkManager::RemoveOrReplaceOccupant(INetworkManagerTool* tool, cISC4Occupant* occupant,
                                                 bool& replaced) {
    platform::AssertCityOwner("cSC4NetworkManager::RemoveOrReplaceOccupant");
    // i386 0x00111c2e: a city network piece (occupant flag 1) leaves through the occupant manager; one flagged 0x100000 (a
    // piece of an intersection) gets a plain piece back from the tool's record of its cell. The tool does the work.
    return tool && occupant && tool->RemoveOrReplaceOccupant(occupant, replaced);
}

// 0x1001711c2 / 0x1001712aa — PARTIAL. The walk needs cSC4NetworkORFilter (0x1002eee4c) and the network
// occupant's intersection-owner accessor (vslot 0x180) and same-intersection test (vslot 0x210), whose meanings
// are only inferred from the call sites. Its cell accessor (vslot 0x1d8 = GetCell(x, z)) *is* identified, but
// without the other two the visited-set recursion cannot be reproduced honestly.
// i386 0x00111f6e: the pieces of the intersection `occupant` belongs to (root: the piece whose structure counts, itself when
// null), each with one reference, unless the list holds it already.
void cSC4NetworkManager::GetAllIntersectionPieces(INetworkManagerOccupant* occupant, ilist<cISC4Occupant*>& out,
                                                  INetworkManagerOccupantManager* manager,
                                                  INetworkManagerOccupant* root) {
    (void)manager;   // the occupant manager comes from the host here
    auto* piece = occupant ? dynamic_cast<cSC4NetworkOccupant*>(occupant->AsOccupant()) : nullptr;
    auto* rootPiece = root ? dynamic_cast<cSC4NetworkOccupant*>(root->AsOccupant()) : piece;
    if (!piece || !rootPiece) return;
    if (std::find(out.begin(), out.end(), static_cast<cISC4Occupant*>(piece)) == out.end()) CollectIntersectionPieces(piece, out, rootPiece);
}

// i386 0x00111da4.
void cSC4NetworkManager::GetAllIntersectionPieces2(INetworkManagerOccupant* occupant, ilist<cISC4Occupant*>& out,
                                                   INetworkManagerOccupantManager* manager,
                                                   INetworkManagerOccupant* root,
                                                   cISC4OccupantFilter* filter) {
    (void)manager;
    (void)filter;   // the surface-network OR filter (0x1f4f) the walk uses
    auto* piece = occupant ? dynamic_cast<cSC4NetworkOccupant*>(occupant->AsOccupant()) : nullptr;
    auto* rootPiece = root ? dynamic_cast<cSC4NetworkOccupant*>(root->AsOccupant()) : piece;
    if (piece && rootPiece) CollectIntersectionPieces(piece, out, rootPiece);
}

// The piece joins the list (one reference); each neighbor cell's surface piece (0x1f4f) that is part of a complex piece (0x100000),
// not listed yet and of the same structure as the root is walked in turn.
void cSC4NetworkManager::CollectIntersectionPieces(cSC4NetworkOccupant* piece, ilist<cISC4Occupant*>& out, cSC4NetworkOccupant* root) {
    static constexpr int kNextX[4] = {-1, 0, 1, 0}, kNextZ[4] = {0, -1, 0, 1};
    piece->AddRef();
    out.push_back(piece);
    INetworkManagerHost* host = NetworkManagerHost();
    if (!host) return;
    std::uint32_t x = 0, z = 0;
    piece->GetOccupiedCell(x, z);
    for (int e = 0; e < 4; ++e) {
        cSC4NetworkOccupant* next = host->FirstNetworkOccupantAt(static_cast<int>(x) + kNextX[e], static_cast<int>(z) + kNextZ[e], 0x1f4f);
        if (!next) continue;
        if (next->HasNetworkFlag(0x100000) && std::find(out.begin(), out.end(), static_cast<cISC4Occupant*>(next)) == out.end() &&
            next->IsPartOfTheSameStructure(*root))
            CollectIntersectionPieces(next, out, root);
        next->Release();
    }
}

// i386 0x0011204e. A lot's network connection node: the type's tool places piece 0x100 on the cell (not usable yet), the piece is
// found again through the occupant manager, set to the height of the lot's building over the network (when the cell's lot has
// one), given the lot object's path override and rotation, marked as a lot node (0x200000, 0x8000000; 0x2000000 / 0x4000000 off),
// left unusable, and keeps the node's two edge masks.
bool cSC4NetworkManager::CreateConnectionNode(cISC4Occupant*& out, eNetworkType type, const SC4PointT<int>& cell,
                                               std::uint32_t edgesA, std::uint32_t edgesB, std::uint32_t pathOverride,
                                               std::uint8_t rotation) {
    out = nullptr;
    INetworkManagerHost* host = NetworkManagerHost();
    INetworkManagerTool* tool = GetNetworkTool(type, false);                     // vslot 0x14
    if (!host || !tool) return false;
    tool->Init();                                                                // tool vslot 0xc
    tool->PlaceNetworkOccupantById(cell.x, cell.z, 0x100, false, type);          // tool vslot 0x20
    tool->Shutdown();                                                            // tool vslot 0x10
    const auto index = static_cast<std::size_t>(type);
    cSC4NetworkOccupant* node = index < kNetworkTypeCount ? host->FirstNetworkOccupantAt(cell.x, cell.z, kFlagForNetworkType[index]) : nullptr;
    if (std::getenv("SC4_NETDEBUG"))
        std::fprintf(stderr, "network manager: connection node type %u at %d,%d edges %08x/%08x path %08x rotation %u -> %s\n", static_cast<unsigned>(index),
                     cell.x, cell.z, edgesA, edgesB, pathOverride, rotation, node ? "made" : "NOT FOUND");
    if (!node) return false;
    float altitude = 0.0f;
    if (host->LotBuildingAltitude(cell.x, cell.z, altitude)) {
        const float height = tool->GetNetworkHeightForTerrainHeight(altitude);   // tool vslot 0x130
        const float heights[4] = {height, height, height, height};
        node->SetVertexHeights(heights);                                         // vslot 0x90
    }
    if (pathOverride != 0) {
        node->SetConnectionPathIDOverride(pathOverride);                         // vslot 0x40
        node->SetQuadDraw(node->PieceId(), rotation);                            // vslots 0x78 / 0x5c
    }
    node->SetNetworkFlag(0x200000);
    node->SetNetworkFlag(0x8000000);
    node->ClearNetworkFlag(0x2000000);
    node->ClearNetworkFlag(0x4000000);
    node->SetUsable(false);                                                      // vslot 0x50
    node->SetConnectionNodeEdgeTypes(edgesA, edgesB);                            // vslot 0x38
    out = node;                                                                  // the lookup's reference goes to the caller
    return true;
}

// i386 0x0011237c. Each node of the lot reaches out of the lot on every edge its second mask opens and that is not connected yet:
// when the cell beyond holds a piece of a compatible family (the surface networks 0x1f4f, or rail / monorail family 0xb0), the
// walk follows that line while it stays inside the lot, and the node's type draws a line from the node to where it ended. Edges
// 0 and 1 (west, north) always look; edges 2 and 3 only when the next cell leaves the lot.
void cSC4NetworkManager::AutoconnectLotNodes(cSC4Lot* lot, const ilist<cISC4Occupant*>& occupants) {
    static constexpr std::int32_t kNextX[4] = {-1, 0, 1, 0};                     // nSC4Networks::kNextX
    static constexpr std::int32_t kNextZ[4] = {0, -1, 0, 1};                     // nSC4Networks::kNextZ
    INetworkManagerHost* host = NetworkManagerHost();
    if (!host || !lot) return;
    std::int32_t rect[4] = {};
    lot->GetBoundingRect(rect);                                                  // lot vslot 0x38
    const auto inside = [&](int x, int z) { return rect[0] <= x && rect[1] <= z && x <= rect[2] && z <= rect[3]; };
    for (cISC4Occupant* occupant : occupants) {
        auto* node = dynamic_cast<cSC4NetworkOccupant*>(occupant);
        if (!node) continue;
        std::uint32_t type = 0;
        while (type < kNetworkTypeCount && !node->HasNetworkFlag(kFlagForNetworkType[type])) ++type;   // vslot 0x20
        if (type >= kNetworkTypeCount) continue;
        const std::uint32_t mask = (kFlagForNetworkType[type] & 0x1f4f) ? 0x1f4fu : 0xb0u;
        std::uint32_t x = 0, z = 0;
        node->GetOccupiedCell(x, z);                                             // vslot 0xec
        std::uint32_t edgesA = 0, edgesB = 0;
        node->GetConnectionNodeEdgeTypes(edgesA, edgesB);                        // vslot 0x34
        const std::uint32_t open = edgesB & 0x7070707u;
        const std::uint32_t openEdges = ((open + 0x7070707u) & 0x8080808u) * 0x1020408u >> 27;   // a bit per edge byte that is set
        const std::uint32_t active = node->GetActiveEdges();                     // vslot 0xa0
        for (int edge = 0; edge < 4; ++edge) {
            if ((~(active & 0xff) & openEdges & (1u << edge)) == 0) continue;
            int nx = static_cast<int>(x) + kNextX[edge], nz = static_cast<int>(z) + kNextZ[edge];
            if (edge >= 2 && inside(nx, nz)) continue;
            cSC4NetworkOccupant* found = host->FirstNetworkOccupantAt(nx, nz, mask);   // occupant manager vslot 0x84
            if (!found) continue;
            while (inside(nx, nz)) {
                found->Release();
                found = host->FirstNetworkOccupantAt(nx + kNextX[edge], nz + kNextZ[edge], mask);
                if (!found) break;
                nx += kNextX[edge];
                nz += kNextZ[edge];
            }
            if (found) found->Release();
            if (INetworkManagerTool* tool = GetNetworkTool(static_cast<eNetworkType>(type), false)) {
                tool->AddRef();
                tool->Init();                                                    // tool vslot 0xc
                tool->PlaceNetworkOccupants(static_cast<int>(x), static_cast<int>(z), nx, nz, true);   // vslot 0x1c (0, 0, 1, -1)
                tool->Shutdown();                                                // tool vslot 0x10
                tool->Release();
            }
        }
    }
}

}  // namespace sc4
