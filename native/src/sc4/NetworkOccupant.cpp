#include "sc4/NetworkOccupant.h"

#include <algorithm>
#include <bit>
#include <cfloat>
#include <cmath>
#include <utility>

#include "sc4/PathInfo.h"
#include "sc4/SCPropertyHelp.h"

namespace sc4 {

namespace {
INetworkOccupantHost* g_host = nullptr;
constexpr float kTextureU[4] = {0.0f, 0.0f, 1.0f, 1.0f};
constexpr float kTextureV[4] = {0.0f, 1.0f, 1.0f, 0.0f};
constexpr std::uint32_t kAvenueIntersections[13] = {
    67122432, 67122688, 67129856, 67130112, 67130368, 67135744, 67137792,
    67138560, 67138816, 67142912, 67145728, 67146496, 67146752};
constexpr std::uint32_t kRaisedTypeMask = 0x304;     // network types 2, 8, 9 (raised / elevated networks)

void WriteCorner(cIGZOStream& s, const SC4TileCorner& c) {
    s.SetFloat32(c.x);
    s.SetFloat32(c.y);
    s.SetFloat32(c.z);
    s.SetFloat32(c.u);
    s.SetFloat32(c.v);
    for (int i = 0; i < 4; ++i) s.SetUint8(c.color[i]);
}

void ReadCorner(cIGZIStream& s, SC4TileCorner& c) {
    s.GetFloat32(c.x);
    s.GetFloat32(c.y);
    s.GetFloat32(c.z);
    s.GetFloat32(c.u);
    s.GetFloat32(c.v);
    for (int i = 0; i < 4; ++i) s.GetUint8(c.color[i]);
}

std::uint32_t PackEdgeBits(std::uint32_t config, std::uint32_t mask) {
    std::uint32_t out = 0;
    for (int edge = 0; edge < 4; ++edge)
        if ((config >> (edge * 8)) & mask) out |= 1u << edge;
    return out;
}
}  // namespace

INetworkOccupantHost* NetworkOccupantHost() { return g_host; }
void SetNetworkOccupantHost(INetworkOccupantHost* host) { g_host = host; }

// ------------------------------------------------------------------------------ edge connection store

void cSC4EdgeConnectionStore::SetEdgeTypeConfig(std::uint8_t type, std::uint32_t config) {
    if (primaryType_ != type) {
        if (primaryConfig_ != 0) {
            if (config == 0) {
                for (std::size_t i = 0; i < extras_.size();) {
                    if (extras_[i].type == type) {
                        extras_[i] = extras_.back();
                        extras_.pop_back();
                        ++i;                 // (sic) the original advances without re-checking the moved entry
                    } else {
                        ++i;
                    }
                }
                return;
            }
            for (auto& extra : extras_) {
                if (extra.type == type) {
                    extra.config = config;
                    return;
                }
            }
            extras_.push_back({type, config});
            return;
        }
        primaryType_ = type;
    }
    primaryConfig_ = config;
}

std::uint32_t cSC4EdgeConnectionStore::GetEdgeTypeConfig(std::uint8_t type) const {
    if (primaryType_ == type) return primaryConfig_;
    for (const auto& extra : extras_)
        if (extra.type == type) return extra.config;
    return 0;
}

std::uint32_t cSC4EdgeConnectionStore::CombinedConfig() const {
    std::uint32_t config = primaryConfig_;
    for (const auto& extra : extras_) config |= extra.config;
    return config;
}

std::uint32_t cSC4EdgeConnectionStore::GetRaisedEdgeTypeConfig() const {
    std::uint32_t config = 0;
    if (primaryType_ < 32 && ((kRaisedTypeMask >> primaryType_) & 1)) config = primaryConfig_;
    for (const auto& extra : extras_)
        if (extra.type < 32 && ((kRaisedTypeMask >> extra.type) & 1)) config |= extra.config;
    return config;
}

bool cSC4EdgeConnectionStore::Write(cIGZOStream& stream) const {
    stream.SetUint16(2);
    stream.SetUint8(static_cast<std::uint8_t>(extras_.size()));
    stream.SetUint8(primaryType_);
    stream.SetUint32(primaryConfig_);
    for (const auto& extra : extras_) {
        stream.SetUint8(extra.type);
        stream.SetUint32(extra.config);
    }
    return !stream.GetError();
}

bool cSC4EdgeConnectionStore::Read(cIGZIStream& stream) {
    std::uint16_t version = 0;
    stream.GetUint16(version);
    if (version != 2) return false;
    extras_.clear();
    std::uint8_t count = 0;
    stream.GetUint8(count);
    stream.GetUint8(primaryType_);
    stream.GetUint32(primaryConfig_);
    extras_.resize(count);
    for (std::uint8_t i = 0; i < count; ++i) {
        stream.GetUint8(extras_[i].type);
        stream.GetUint32(extras_[i].config);
    }
    return !stream.GetError();
}

// ------------------------------------------------------------------------------------ the occupant

cSC4NetworkOccupant::cSC4NetworkOccupant() {
    type_ = kOccupantTypeNetwork;
}

cSC4NetworkOccupant::~cSC4NetworkOccupant() {
    if (persistRef_) persistRef_->Release();
}

std::uint32_t cSC4NetworkOccupant::FlagForNetworkType(std::uint32_t networkType) {
    return networkType < 32 ? (1u << networkType) : 0;
}

std::uint32_t cSC4NetworkOccupant::HasConnectionOnEdge(std::uint32_t config, int edge) {
    return (config & (3u << ((edge & 3) << 3))) != 0;
}

bool cSC4NetworkOccupant::Init() {
    if (cSC4Occupant::IsInitialized()) {
        if (networkFlags_ & kNetworkFlagUsable) {
            networkFlags_ &= ~kNetworkFlagUsable;
            SetNetworkFlag(kNetworkFlagUsable);
        }
        if (networkFlags_ & 0x800000) {
            networkFlags_ &= ~0x800000u;
            SetNetworkFlag(0x800000);
        }
        return true;
    }
    ClearNetworkFlag(kNetworkFlagGeometryDirty);
    modelFlags_ = 0x1a;
    if (CheckForRetrofit() && g_host) g_host->RegisterWithNetworkManager(this);
    return cSC4Occupant::Init();
}

bool cSC4NetworkOccupant::Init(const float (*corners)[3]) {
    if (!Init()) return false;
    for (int i = 0; i < 4; ++i) {
        corners_[i].x = corners[i][0];
        corners_[i].y = corners[i][1];
        corners_[i].z = corners[i][2];
    }
    LookChanged();
    ComputeBoundingBox(&bounds_[0], &bounds_[3]);
    return true;
}

void cSC4NetworkOccupant::PostChanged() {
    if (g_host) g_host->PostMessage(kMessageOccupantChanged, this, 1);
}

void cSC4NetworkOccupant::ReleasePathInfo() {   // 0x10019f722
    if (persistRef_) {
        persistRef_->Release();
        persistRef_ = nullptr;
    }
}

// ------------------------------------------------------------------------------------- path info

namespace {
INetworkOccupantPathHost* g_pathHost = nullptr;

// The occupant the path info calls receive (the original passes `this`).
class BasePathOccupant final : public IPathNetworkOccupant {
public:
    explicit BasePathOccupant(cSC4NetworkOccupant& occupant) : o_(occupant) {}
    std::uint32_t PieceId() const override { return o_.PieceId(); }
    std::uint8_t GetRotation() const override { return o_.GetRotation(); }
    bool GetFlip() const override { return o_.GetFlip() != 0; }
    void GetPosition(float* xyz) const override { static_cast<const cSC4NetworkOccupant&>(o_).GetPosition(xyz); }
    void GetBoundingCityCells(SC4RectInt32& rect) const override {
        SC4CellRect cells;
        o_.GetBoundingCityCells(cells);
        rect.x0 = cells.x0; rect.z0 = cells.z0; rect.x1 = cells.x1; rect.z1 = cells.z1;
    }
    void TransformNode(cS3DVector3&) override {}   // empty in cSC4NetworkOccupant
    float GetAltitude(float x, float z) const override { return o_.GetAltitude(x, z); }
    std::uint8_t GetOneWayDirections() const override { return o_.GetOneWayDirections(); }
    std::uint8_t GetActiveEdgesForType(std::uint32_t t) const override {
        return static_cast<std::uint8_t>(o_.GetActiveEdgesForType(static_cast<std::uint8_t>(t)));
    }
    std::uint8_t GetActiveEdgesForTypeNoGroup(std::uint32_t t) const override {
        return static_cast<std::uint8_t>(o_.GetActiveEdgesForTypeNoGroup(static_cast<std::uint8_t>(t)));
    }
    void AddPathConnection(std::uint32_t pathType, std::uint8_t entry, std::uint8_t exit) override { o_.AddPathConnection(pathType, entry, exit); }
    void GetOccupiedCell(std::uint32_t& x, std::uint32_t& z) const override { o_.GetOccupiedCell(x, z); }
    const cSC4PathInfo* GetPathInfo() const override { return dynamic_cast<const cSC4PathInfo*>(o_.GetPathInfo()); }
private:
    cSC4NetworkOccupant& o_;
};
}  // namespace

void SetNetworkOccupantPathHost(INetworkOccupantPathHost* host) { g_pathHost = host; }
INetworkOccupantPathHost* NetworkOccupantPathHost() { return g_pathHost; }

// i386 0x00132da0. Key {0x296678f7, 0x69668828, MapPath(piece id)}, or group 0xa966883f and the connection path id when one is
// set; that path is made elevation-aware (a clone) and, after the transform to the occupant, offset by the path origin and cut to
// the tile. Then wrong-way paths go, the edges are verified and the connection bitmap is rebuilt from the paths.
cISC4PathInfo* cSC4NetworkOccupant::GetPathInfo() {
    if (!persistRef_) {
        if (!g_pathHost) return nullptr;
        cGZPersistResourceKey key{0x296678f7, 0x69668828, PieceId()};
        if (pathOverride_ != 0) {
            key.group = 0xa966883f;
            key.instance = pathOverride_;
        }
        key.instance = g_pathHost->MapPath(key.instance);
        cISC4PathInfo* resource = g_pathHost->LoadPathInfo(key);
        if (resource) {
            if (pathOverride_ != 0 && !resource->UseElevation()) {
                if (cISC4PathInfo* clone = resource->Clone()) {
                    clone->SetUseElevationFlag(true);
                    resource->Release();
                    resource = clone;
                }
            }
            BasePathOccupant self(*this);
            cISC4PathInfo* transformed = resource->CreateTransformedCopy(&self);
            resource->Release();
            if (transformed) {
                cISC4PathInfo* info = transformed;
                if (pathOverride_ != 0) {
                    SC4RectFloat32 rect;
                    rect.x0 = corners_[0].x;
                    rect.z0 = corners_[0].z;
                    rect.x1 = corners_[2].x;
                    rect.z1 = corners_[2].z;
                    info = transformed->OffsetAndScissor(pathOffsetX_, 0.0f, pathOffsetZ_, rect);
                    transformed->Release();
                }
                if (!info) return nullptr;
                persistRef_ = info;
                info->RemoveWrongWayPaths(&self);
            }
        }
        if (!persistRef_) return nullptr;
        auto* info = static_cast<cISC4PathInfo*>(persistRef_);
        BasePathOccupant self(*this);
        info->VerifyPathEdges(&self);
        ClearPathConnections();
        info->InitializeNetworkConnectionBitmap(&self);
    }
    return static_cast<cISC4PathInfo*>(persistRef_);
}

// i386 0x00132fc2. The row is the path type's four entry bytes; 0xff is a wildcard and the answer then a count.
std::uint8_t cSC4NetworkOccupant::PathConnectionExists(std::uint32_t pathType, std::uint8_t entry, std::uint8_t exit) {
    if (!(GetNetworkFlag() & 0x2000)) GetPathInfo();
    const std::uint8_t* row = &pathConnections_[(pathType & 7) * 4];
    std::uint8_t count = 0;
    auto bits = [&](std::uint8_t byte) {
        for (int x = 0; x < 4; ++x) count = static_cast<std::uint8_t>(count + ((byte >> x) & 1));
    };
    if (entry == 0xff) {
        for (int e = 0; e < 4; ++e) {
            if (exit == 0xff) bits(row[e]);
            else count = static_cast<std::uint8_t>(count + ((row[e] >> (exit & 0x1f)) & 1));
        }
        return count;
    }
    if (exit != 0xff) return static_cast<std::uint8_t>((row[entry & 3] >> (exit & 0x1f)) & 1);
    bits(row[entry & 3]);
    return count;
}

void cSC4NetworkOccupant::AddPathConnection(std::uint32_t pathType, std::uint8_t entry, std::uint8_t exit) {
    // 0x10019f830: the entry byte of the type's mask plus the entry byte of the shared row (type 0), then flag 0x2000.
    if (entry != 0xff) {
        const std::uint8_t bit = static_cast<std::uint8_t>(1u << (exit & 0x1f));
        pathConnections_[pathType * 4 + entry] |= bit;
        pathConnections_[entry] |= bit;
    }
    SetNetworkFlag(0x2000);
}

// ------------------------------------------------------------------------------------- flags / props

namespace {
// What the plain tile's and the underground piece's draws read.
constexpr std::uint32_t kDrawnFlags = kNetworkFlagQuadDrawA | kNetworkFlagQuadDrawB | kNetworkFlagSupportPylon | 0x01000000u | 0x00080000u |
                                      0x00200000u /* underground: no piece */ | 0x00030000u /* underground: pipe pressure, subway use */ |
                                      0x00001fffu | 0x00100000u | kNetworkFlagImmovable /* port: what a traffic circle may not be */;
}  // namespace

void cSC4NetworkOccupant::LookChanged() {
    cISC43DPlaceableObject* shown = s3d::lookListener ? GetPlaceableObject() : nullptr;
    if (!shown) return;
    auto count = static_cast<std::uint32_t>(shown->GetModelCount());
    std::vector<cIS3DModelInstance*> models(count);
    if (count) shown->GetModels(models.data(), count);
    for (cIS3DModelInstance* model : models) s3d::LookChanged(reinterpret_cast<s3d::cIS3DModelInstance*>(model));   // as AddModelToRenderer
}

void cSC4NetworkOccupant::SetNetworkFlag(std::uint32_t flags) {
    if ((flags & kNetworkFlagUsable) && !(networkFlags_ & kNetworkFlagUsable)) {
        if ((GetFlags() & 1) && g_host) g_host->PostMessage(kMessageNetworkUsableChanged, this, 1);
    }
    if (flags & kNetworkFlagTranslucent) SetTranslucency(true, 0x80);
    const std::uint32_t before = std::exchange(networkFlags_, networkFlags_ | flags);
    if (((networkFlags_ ^ before) & kDrawnFlags) != 0) LookChanged();
}

void cSC4NetworkOccupant::ClearNetworkFlag(std::uint32_t flags) {
    if ((flags & kNetworkFlagUsable) && (networkFlags_ & kNetworkFlagUsable) && g_host)
        g_host->PostMessage(kMessageNetworkUsableChanged, this, 0);
    if (flags & kNetworkFlagTranslucent) SetTranslucency(false, 0xff);
    const std::uint32_t before = std::exchange(networkFlags_, networkFlags_ & ~flags);
    if (((networkFlags_ ^ before) & kDrawnFlags) != 0) LookChanged();
}

bool cSC4NetworkOccupant::IsOfType(std::uint32_t networkType) const {
    return HasNetworkFlag(FlagForNetworkType(networkType));
}

bool cSC4NetworkOccupant::GetConnectionNodeEdgeTypes(std::uint32_t& a, std::uint32_t& b) {
    std::vector<std::uint32_t> values;
    if (!cSCPropertyHelp::GetPropertyValue(AsPropertyHolder(), kNetworkPropEdgeTypes, values) || values.size() < 2)
        return false;
    a = values[0];
    b = values[1];
    return true;
}

void cSC4NetworkOccupant::SetConnectionNodeEdgeTypes(std::uint32_t a, std::uint32_t b) {
    cSCPropertyHelp::SetPropertyValue(AsPropertyHolder(), kNetworkPropEdgeTypes, std::vector<std::uint32_t>{a, b});
}

std::uint32_t cSC4NetworkOccupant::GetConnectionPathIDOverride() {
    std::uint32_t id = 0;
    cSCPropertyHelp::GetPropertyValue(AsPropertyHolder(), kNetworkPropPathOverride, id);
    return id;
}

void cSC4NetworkOccupant::SetConnectionPathIDOverride(std::uint32_t id) {
    if (id == 0) AsPropertyHolder()->RemoveProperty(kNetworkPropPathOverride, false);
    else cSCPropertyHelp::SetPropertyValue(AsPropertyHolder(), kNetworkPropPathOverride, id);
    pathOverride_ = id;
    ReleasePathInfo();
    ClearNetworkFlag(kNetworkFlagGeometryDirty);
}

bool cSC4NetworkOccupant::CheckForRetrofit() { return AsPropertyHolder()->GetProperty(kNetworkPropRetrofit) != nullptr; }

void cSC4NetworkOccupant::SetRetrofitFlag(bool on) {
    if (on) cSCPropertyHelp::SetPropertyValue(AsPropertyHolder(), kNetworkPropRetrofit, true);
    else AsPropertyHolder()->RemoveProperty(kNetworkPropRetrofit, false);
}

bool cSC4NetworkOccupant::GetPassageCeiling(float& ceiling) {
    return cSCPropertyHelp::GetPropertyValue(AsPropertyHolder(), kNetworkPropPassageCeiling, ceiling);
}

void cSC4NetworkOccupant::SetPassageCeiling(float ceiling) {
    cSCPropertyHelp::SetPropertyValue(AsPropertyHolder(), kNetworkPropPassageCeiling, ceiling);
}

std::uint8_t cSC4NetworkOccupant::GetOneWayDirections() {
    std::uint8_t value = 0;
    cSCPropertyHelp::GetPropertyValue(AsPropertyHolder(), kNetworkPropOneWay, value);
    return value;
}

void cSC4NetworkOccupant::SetOneWayDirections(std::uint8_t directions) {
    cISCPropertyHolder* holder = AsPropertyHolder();
    if (holder->GetProperty(kNetworkPropOneWay) == nullptr && directions == 0) return;
    cSCPropertyHelp::SetPropertyValue(holder, kNetworkPropOneWay, directions);
    LookChanged();
}

void cSC4NetworkOccupant::SetTrafficCircleMark(bool on) {
    if (on == HasTrafficCircleMark()) return;
    if (on) cSCPropertyHelp::SetPropertyValue(AsPropertyHolder(), kNetworkPropTrafficCircle, true);
    else AsPropertyHolder()->RemoveProperty(kNetworkPropTrafficCircle, false);
    onRing_ = false;
    TrafficCircleChanged();
}

void cSC4NetworkOccupant::SetOnRing(bool on) {
    if (std::exchange(onRing_, on) != on) TrafficCircleChanged();
}

// The piece stays where it is, with its pothole, its cars and the plants beside it: only what shows a circle is told.
void cSC4NetworkOccupant::TrafficCircleChanged() {
    LookChanged();
    if (!(GetFlags() & 1) || !g_host) return;   // not in the city yet
    g_host->TrafficCircleChanged(*this);
    PostChanged();   // the model maker: the dome, and the street props of the cell
}

// Not one: an avenue or highway, rail on the cell, a bridge, tunnel or pre-built piece, a piece of a highway intersection
// (0x100000), a lot's piece (0x200000, a bus stop on the road) or a fixed one (0x400000).
bool cSC4NetworkOccupant::CanBeTrafficCircle() const {
    const std::uint32_t types = networkFlags_ & 0x1fff;
    return types && !(types & ~kTrafficCircleTypes) && !HasAnyNetworkFlag(0x100000 | 0x200000 | kNetworkFlagImmovable) &&
           GetGZCLSID() == kGZCLSID_cSC4NetworkOccupant && std::popcount(GetActiveEdges()) >= 3;
}

bool cSC4NetworkOccupant::TrafficCirclesOn() { return g_host && g_host->TrafficCircles(); }

bool cSC4NetworkOccupant::IsTrafficCircleOffRing() const { return HasTrafficCircleMark() && CanBeTrafficCircle() && TrafficCirclesOn(); }

std::uint8_t cSC4NetworkOccupant::RoadVariantMark() const {
    std::uint8_t mark = 0;
    cSCPropertyHelp::GetPropertyValue(this, kNetworkPropRoadVariant, mark);
    return mark;
}

void cSC4NetworkOccupant::SetRoadVariantMark(std::uint8_t mark) {
    if (mark == RoadVariantMark()) return;
    if (mark) cSCPropertyHelp::SetPropertyValue(AsPropertyHolder(), kNetworkPropRoadVariant, mark);
    else AsPropertyHolder()->RemoveProperty(kNetworkPropRoadVariant, false);
    LookChanged();
}

bool cSC4NetworkOccupant::RoadVariantsOn() { return g_host && g_host->RoadVariants(); }

bool cSC4NetworkOccupant::IsRoadVariant() const {
    return (networkFlags_ & 1) && !HasAnyNetworkFlag(0x40000 | 0x80000 | 0x100000) && (RoadVariantMark() & 0xf) == kRoadVariantTurningLane &&
           RoadVariantsOn();
}

bool cSC4NetworkOccupant::GetComplexPieceOrigin(int& x, int& z) {
    std::uint32_t packed = 0;
    if (!cSCPropertyHelp::GetPropertyValue(AsPropertyHolder(), kNetworkPropComplexOrigin, packed)) return false;
    x = static_cast<int>(packed & 0xffff);
    z = static_cast<int>(packed >> 16);
    return true;
}

void cSC4NetworkOccupant::SetComplexPieceOrigin(int x, int z) {
    cSCPropertyHelp::SetPropertyValue(AsPropertyHolder(), kNetworkPropComplexOrigin,
                                      static_cast<std::uint32_t>(z * 0x10000 + x));
}

bool cSC4NetworkOccupant::IsPartOfTheSameStructure(cSC4NetworkOccupant& other) {
    int ax = 0, az = 0, bx = 0, bz = 0;
    GetComplexPieceOrigin(ax, az);
    other.GetComplexPieceOrigin(bx, bz);
    return ax == bx && az == bz;
}

bool cSC4NetworkOccupant::IsIntersection() const {
    if (!HasNetworkFlag(kNetworkFlagPiece)) return false;
    return g_host ? g_host->IntersectionPieceId(pieceId_) : IsAvenueIntersectionPieceId(pieceId_);
}

// sAvenueIntersectionPieceIds, filled by StaticInit from kAvenueIntersections (Mac i386 0x0013486e, table 0x00844f80).
bool cSC4NetworkOccupant::IsAvenueIntersectionPieceId(std::uint32_t pieceId) {
    return std::find(std::begin(kAvenueIntersections), std::end(kAvenueIntersections), pieceId) != std::end(kAvenueIntersections);
}

// ------------------------------------------------------------------------------------- appearance

void cSC4NetworkOccupant::SetVariation(std::uint8_t variation) {
    if (variation_ == variation) return;
    variation_ = variation;
    LookChanged();
    PostChanged();
}

void cSC4NetworkOccupant::SetUnderTexture(std::uint32_t texture) {
    if (underTexture_ == texture) return;
    underTexture_ = texture;
    LookChanged();
    PostChanged();
}

void cSC4NetworkOccupant::SetLit(bool lit) {
    if (CanBeLit() && IsLit() != lit) {
        networkFlags_ ^= kNetworkFlagLit;
        if (g_host) g_host->PostMessage(kMessageNetworkLitChanged, this, 0);
    }
}

// i386 0x001331b0: the model's draw attributes take flag 2 and the alpha (shade[3]); the corners take the alpha.
void cSC4NetworkOccupant::SetTranslucency(bool on, std::uint8_t alpha) {
    TakeAlpha(on, alpha);
    LookChanged();
    PostOccupantMessage(kMessageOccupantChanged, 0);
}

void cSC4NetworkOccupant::MarkTranslucent(bool on, std::uint8_t alpha) {
    networkFlags_ = on ? networkFlags_ | kNetworkFlagTranslucent : networkFlags_ & ~kNetworkFlagTranslucent;
    TakeAlpha(on, alpha);
}

void cSC4NetworkOccupant::TakeAlpha(bool on, std::uint8_t alpha) {
    if (on) {
        drawAttributes_.flags |= 2u;
    } else {
        drawAttributes_.flags &= ~2u;
        alpha = 0xff;
    }
    for (auto& corner : corners_) corner.color[3] = alpha;
    drawAttributes_.shade[3] = static_cast<float>(corners_[0].color[3]) * (1.0f / 255.0f);
}

void cSC4NetworkOccupant::TextureCoordinates(SC4TileCorner (&corners)[4], std::uint8_t rf) {
    for (int i = 0; i < 4; ++i) {
        corners[i].u = kTextureU[(rf + i) & 3];
        corners[i].v = kTextureV[(rf + i) & 3];
    }
    if (rf & 0x80) {
        // flipped: mirror one texture axis (u for even rotations, v for odd ones)
        if (rf & 1) {
            std::swap(corners[0].v, corners[3].v);
            std::swap(corners[1].v, corners[2].v);
        } else {
            std::swap(corners[0].u, corners[3].u);
            std::swap(corners[1].u, corners[2].u);
        }
    }
}

void cSC4NetworkOccupant::SetQuadDraw(std::uint32_t pieceId, std::uint8_t rotationFlip) {
    if (!HasNetworkFlag(0x200000)) {
        SetNetworkFlag(kNetworkFlagQuadDrawA);
        SetNetworkFlag(kNetworkFlagQuadDrawB);
    }
    ReleasePathInfo();
    ClearNetworkFlag(kNetworkFlagGeometryDirty);
    pieceId_ = pieceId;
    rotationFlip_ = rotationFlip;
    SetTextureCoordinates(rotationFlip);
    for (auto& corner : corners_) corner.color[3] = 0xff;
    LookChanged();
}

void cSC4NetworkOccupant::AddPart(const float (*positions)[3], const float (*uvs)[2], const std::uint32_t* indices,
                                  std::uint32_t id) {
    SC4AddOnPart part;
    part.id = id;
    for (int i = 0; i < 3; ++i) {
        const std::uint32_t index = indices[i];
        part.corner[i].x = positions[index][0];
        part.corner[i].y = positions[index][1];
        part.corner[i].z = positions[index][2];
        part.corner[i].u = uvs[index][0];
        part.corner[i].v = uvs[index][1];
        for (auto& c : part.corner[i].color) c = 0xff;
    }
    parts_.push_back(part);
    LookChanged();
    ComputeBoundingBox(&bounds_[0], &bounds_[3]);
    MarkLightingUpdateNeeded();
}

// ------------------------------------------------------------------------------------- geometry

void cSC4NetworkOccupant::GetPosition(float* xyz) {
    xyz[0] = xyz[2] = 0.0f;
    xyz[1] = -FLT_MAX;
    float sumX = 0.0f, sumZ = 0.0f, top = -FLT_MAX;
    for (const auto& corner : corners_) {
        sumX += corner.x;
        sumZ += corner.z;
        if (top < corner.y) top = corner.y;
    }
    xyz[0] = sumX * 0.25f;
    xyz[1] = top;
    xyz[2] = sumZ * 0.25f;
}

void cSC4NetworkOccupant::GetPosition(float* xyz) const {   // 0x10019ecba (vslot 0x298)
    xyz[0] = xyz[2] = 0.0f;
    xyz[1] = -FLT_MAX;
    float sumX = 0.0f, sumZ = 0.0f, top = -FLT_MAX;
    for (const auto& corner : corners_) {
        sumX += corner.x;
        sumZ += corner.z;
        if (top < corner.y) top = corner.y;
    }
    xyz[0] = sumX * 0.25f;
    xyz[1] = top;
    xyz[2] = sumZ * 0.25f;
}

void cSC4NetworkOccupant::GetBoundingBox(float* minXyz, float* maxXyz) {
    for (int i = 0; i < 3; ++i) {
        minXyz[i] = bounds_[i];
        maxXyz[i] = bounds_[3 + i];
    }
}

void cSC4NetworkOccupant::ComputeBoundingBox(float* min, float* max) {
    GetPosition(min);
    for (int i = 0; i < 3; ++i) max[i] = min[i];
    auto grow = [&](float x, float y, float z) {
        if (x < min[0]) min[0] = x;
        if (y < min[1]) min[1] = y;
        if (z < min[2]) min[2] = z;
        if (max[0] <= x && x != max[0]) max[0] = x;
        if (max[1] <= y && y != max[1]) max[1] = y;
        if (max[2] <= z && z != max[2]) max[2] = z;
    };
    for (const auto& corner : corners_) grow(corner.x, corner.y, corner.z);
    for (const auto& part : parts_)
        for (const auto& corner : part.corner) grow(corner.x, corner.y, corner.z);
}

void cSC4NetworkOccupant::GetVertexHeights(float* heights) const {
    for (int i = 0; i < 4; ++i) heights[i] = corners_[i].y;
}

void cSC4NetworkOccupant::SetVertexHeights(const float* heights) {
    for (int i = 0; i < 4; ++i) corners_[i].y = heights[i];
    LookChanged();
}

float cSC4NetworkOccupant::GetAltitude(float x, float z) const {
    float a = x - corners_[0].x;
    float b = z - corners_[0].z;
    const SC4TileCorner* diagonal = &corners_[3];       // +0x120
    float major = b;
    if (a <= b) {
        major = a;
        a = b;
        diagonal = &corners_[1];                        // +0xf0 (y of the second corner)
    }
    return ((corners_[2].y - diagonal->y) * major + (diagonal->y - corners_[0].y) * a) * 0.0625f + corners_[0].y;
}

void cSC4NetworkOccupant::GetNormal(float x, float z, float out[3]) const {
    const float a = x - corners_[0].x;
    const float b = z - corners_[0].z;
    float slopeZ;
    float slopeX;
    if (a < b) {
        slopeZ = corners_[0].y - corners_[1].y;
        slopeX = corners_[0].y - corners_[3].y;
    } else {
        slopeZ = corners_[3].y - corners_[2].y;
        slopeX = corners_[1].y - corners_[2].y;
    }
    out[0] = slopeX;
    out[1] = 16.0f;
    out[2] = slopeZ;
}

void cSC4NetworkOccupant::GetOccupiedCell(std::uint32_t& x, std::uint32_t& z) const {
    x = static_cast<std::uint32_t>(static_cast<std::int32_t>(std::nearbyint(corners_[0].x * 0.0625f)));
    z = static_cast<std::uint32_t>(static_cast<std::int32_t>(std::nearbyint(corners_[0].z * 0.0625f)));
}

std::uint32_t cSC4NetworkOccupant::GetSortValue() const {
    if (!HasAnyNetworkFlag(0x6000000)) return parts_.empty() ? 0xa821ef94u : parts_.front().id;
    return pieceId_;
}

void cSC4NetworkOccupant::GetTransform(cS3DTransform& out) const {
    out = transform_;
    ++out.changeCounter;
    out.flags = transform_.flags;
}

void cSC4NetworkOccupant::SetTransform(const cS3DTransform& value) {
    const std::uint8_t counter = transform_.changeCounter + 1;
    transform_ = value;
    transform_.changeCounter = counter;
}

void cSC4NetworkOccupant::GetModelInstanceTransform(cS3DTransform& out) {
    float position[3];
    GetPosition(position);
    for (int i = 0; i < 3; ++i) transform_.translation[i] = position[i];
    transform_.flags |= 1;
    ++transform_.changeCounter;
    out = transform_;
}

// ------------------------------------------------------------------------------------------ edges

void cSC4NetworkOccupant::SetEdgeType(std::uint8_t networkType, int edge, std::uint8_t type) {
    const std::uint32_t current = edges_.GetEdgeTypeConfig(networkType);
    const int shift = (edge << 3) & 0x1f;
    edges_.SetEdgeTypeConfig(networkType, (static_cast<std::uint32_t>(type) << shift) |
                                              (~(0xffu << shift) & current));
    LookChanged();
}

std::uint32_t cSC4NetworkOccupant::GetActiveEdges() const {
    return PackEdgeBits(edges_.CombinedConfig(), 7);
}

std::uint32_t cSC4NetworkOccupant::GetActiveEdgesForType(std::uint8_t networkType) const {
    return PackEdgeBits(edges_.GetEdgeTypeConfig(networkType), 7);
}

std::uint32_t cSC4NetworkOccupant::GetActiveEdgesForTypeNoGroup(std::uint8_t networkType) const {
    return PackEdgeBits(edges_.GetEdgeTypeConfig(networkType), 3);
}

std::uint32_t cSC4NetworkOccupant::GetGroupedEdges() const {
    return PackEdgeBits(edges_.CombinedConfig(), 4);
}

bool cSC4NetworkOccupant::ConnectsToNeighbor(int edge, std::uint8_t networkType) const {
    if (!IsOfType(networkType)) return false;
    return HasConnectionOnEdge(GetEdgeTypesFlag(networkType), edge) != 0;
}

// ---------------------------------------------------------------------------------------- record

bool cSC4NetworkOccupant::Write(cIGZOStream& stream) const {
    stream.SetUint16(8);
    if (cSC4Occupant::Write(stream)) {
        stream << transform_;
        for (const auto& corner : corners_) WriteCorner(stream, corner);
        stream.SetUint32(pieceId_);
        stream.SetUint8(variation_);
        stream.SetUint32(underTexture_);
        stream.SetUint8(rotationFlip_);
        edges_.Write(stream);
        stream.SetUint32(static_cast<std::uint32_t>(parts_.size()));
        for (const auto& part : parts_) {
            stream.SetUint32(part.id);
            for (const auto& corner : part.corner) WriteCorner(stream, corner);
        }
        for (int i = 0; i < 3; ++i) {
            stream.SetFloat32(bounds_[i]);
            stream.SetFloat32(bounds_[3 + i]);
        }
        stream.SetUint32(networkFlags_);
        stream.SetUint32(pathOverride_);
        if (g_host) g_host->WritePersistRef(stream, persistRef_);
        stream.SetSint64(costOfDemolition_);
    }
    return !stream.GetError();
}

bool cSC4NetworkOccupant::Read(cIGZIStream& stream) {
    std::uint16_t version = 0;
    stream.GetUint16(version);
    if (version < 4) return false;
    if (cSC4Occupant::Read(stream)) {
        if (version < 5) LoadLegacyS3DTransform(stream, transform_);
        else stream >> transform_;
        for (auto& corner : corners_) ReadCorner(stream, corner);
        stream.GetUint32(pieceId_);
        stream.GetUint8(variation_);
        stream.GetUint32(underTexture_);
        stream.GetUint8(rotationFlip_);
        edges_.Read(stream);
        std::uint32_t partCount = 0;
        stream.GetUint32(partCount);
        parts_.assign(partCount, {});
        for (auto& part : parts_) {
            stream.GetUint32(part.id);
            for (auto& corner : part.corner) {
                ReadCorner(stream, corner);
                corner.color[3] = 0xff;
            }
        }
        for (int i = 0; i < 3; ++i) {
            stream.GetFloat32(bounds_[i]);
            stream.GetFloat32(bounds_[3 + i]);
        }
        std::uint32_t flags = 0;
        stream.GetUint32(flags);
        if (version < 6) {
            std::uint32_t shifted = flags << 14;
            std::uint32_t mapped = (shifted & 0x4000000) | (shifted & 0x2000000) | (shifted & 0x1000000) |
                                   (shifted & 0x800000) | ((flags << 13) & 0x80000) | ((flags << 13) & 0x40000) |
                                   (flags & 0x1f);
            if (flags & 0x2000) mapped += 0x40;
            if (flags & 0x4000) mapped += 0x20;
            if (flags & 0x8000) mapped += 0x400000;
            if (flags & 0x10000) mapped += 0x10000000;
            if (flags & 0x40000) mapped += 0x20000000;
            if (flags & 0x80000) mapped += 0x40000000;
            if (flags & 0x100000) mapped += 0x80;
            if (flags & 0x200000) mapped += 0x100;
            if (flags & 0x400000) mapped += 0x10000;
            if (flags & 0x800000) mapped += 0x20000;
            if (flags & 0x1000000) mapped += 0x100000;
            if (flags & 0x4000000) mapped ^= 0x80000000u;
            if (flags & 0x20000000) mapped += 0x200000;
            if (!(flags & 0x80)) mapped = (mapped & 0xf1ffffffu) | 0x8000000u;
            flags = mapped;
        }
        networkFlags_ = flags & 0xffff1fffu;
        stream.GetUint32(pathOverride_);
        if (pathOverride_ != 0) {
            if (version < 7) {
                float offsetX = 0, offsetZ = 0;
                stream.GetFloat32(offsetX);
                stream.GetFloat32(offsetZ);
                const float fx = ((corners_[0].x + corners_[2].x) * 0.5f + offsetX) * 0.0625f;
                const float fz = ((corners_[0].z + corners_[2].z) * 0.5f + offsetZ) * 0.0625f;
                SetComplexPieceOrigin(static_cast<int>(std::floor(fx)), static_cast<int>(std::floor(fz)));
            }
            if (version < 8) SetRetrofitFlag(true);
        }
        if (g_host) g_host->ReadPersistRef(stream, 0xa9667793, persistRef_);
        stream.GetSint64(costOfDemolition_);
        // i386 Read: a piece saved translucent comes back opaque (draw attributes flag 2 cleared, alpha 1).
        if (corners_[0].color[3] != 0xff || (drawAttributes_.flags & 2u) != 0) {
            drawAttributes_.flags &= ~2u;
            for (auto& corner : corners_) corner.color[3] = 0xff;
            drawAttributes_.shade[3] = 1.0f;
        }
        LookChanged();
    }
    return !stream.GetError();
}

// i386 0x001344b2: every corner takes the terrain lighting at its position; every add-on part takes the lighting of its
// triangle's normal (all three corners alike). Then network flag 0x8000.
void cSC4NetworkOccupant::UpdateLighting(INetworkOccupantLighting& lighting) {
    for (SC4TileCorner& corner : corners_) {
        const float position[3] = {corner.x, corner.y, corner.z};
        lighting.TerrainLighting(position, corner.color[0], corner.color[1], corner.color[2]);
    }
    for (SC4AddOnPart& part : parts_) {
        float triangle[9];
        for (int i = 0; i < 3; ++i) {
            triangle[i * 3] = part.corner[i].x;
            triangle[i * 3 + 1] = part.corner[i].y;
            triangle[i * 3 + 2] = part.corner[i].z;
        }
        // SC4GeometryUtilities::GetNormalToTriangle + cS3DVector3::Normalize
        const float ax = triangle[3] - triangle[0], ay = triangle[4] - triangle[1], az = triangle[5] - triangle[2];
        const float bx = triangle[6] - triangle[0], by = triangle[7] - triangle[1], bz = triangle[8] - triangle[2];
        float normal[3] = {ay * bz - az * by, az * bx - ax * bz, ax * by - ay * bx};
        const float length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
        if (length > 0.0f) for (float& n : normal) n /= length;
        std::uint8_t r = 0, g = 0, b = 0;
        lighting.SurfaceLighting(triangle, normal, r, g, b);
        for (SC4TileCorner& corner : part.corner) {
            corner.color[0] = r;
            corner.color[1] = g;
            corner.color[2] = b;
        }
    }
    litTurn_ = lighting.Turns();
    SetNetworkFlag(kNetworkFlagLightingDone);
    LookChanged();
}

}  // namespace sc4
