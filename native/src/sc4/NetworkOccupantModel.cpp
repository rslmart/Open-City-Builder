#include "sc4/NetworkOccupantModel.h"

#include <cmath>
#include <cstring>

#include "sc4/ViewUtilities.h"
#include "sc4/GeometryUtilities.h"

#include "platform/Unwired.h"
#include "sc4/DrawContext.h"
#include "sc4/PackedRenderState.h"

namespace sc4 {
namespace {
INetworkModelHost* g_host = nullptr;

// sTriangleIndices / sFlippedTriangleIndices (0x100a19f10 / 0x100a19f1c, read from the binary): the two
// triangulations of the perimeter-ordered corners.
const std::uint16_t kTriangleIndices[6] = {0, 1, 2, 0, 2, 3};
const std::uint16_t kFlippedTriangleIndices[6] = {0, 1, 3, 3, 1, 2};

struct States {
    cSC4PackedRenderState blend, noBlend, highlight;
    States() {
        // cSC4NetworkOccupant::StaticInit's three states
        blend.PackRenderState(true, true, true, true, true, 1, true, 3, 4, 5, 4, 0.1f, 1, -1);
        noBlend.PackRenderState(true, true, true, false, false, 1, true, 3, -1, -1, -1, -1.0f, 1, -1);
        highlight.PackRenderState(true, true, true, true, true, 1, true, 2, 1, 1, 4, 0.1f, 1, -1);   // i386 0x00134a4d
    }
};
// _clrHighlight (static-initialised at i386 0x00a7edf8): the self-lit shade of a highlighted piece.
const cS3DVector3 kHighlightShade{1.0f, 0.94f, 0.55f};

const States& PackedStates() {
    static const States states;
    return states;
}
// The piece's shown triangles. Port: both go out in one call (the original makes one a triangle: same state, vertices and order).
void DrawQuad(SC4DrawContext* context, const cSC4NetworkOccupant& piece, const std::uint16_t* indices) {
    const bool a = piece.HasNetworkFlag(kNetworkFlagQuadDrawA), b = piece.HasNetworkFlag(kNetworkFlagQuadDrawB);
    if (a || b) context->DrawPrimsIndexed(0, a && b ? 6 : 3, a ? indices : indices + 3);
}
// The highlight pass's second draw of a primitive: the highlight state, then the piece's state back.
template <class F>
void DrawHighlighted(SC4DrawContext* context, const cSC4PackedRenderState& state, int wrap, F&& draw) {
    context->SetRenderState(PackedStates().highlight);
    context->SetTexWrapModes(wrap, wrap, 0);
    context->SetTexFiltering(1, 1, 0);
    draw();
    context->SetRenderState(state);
}

// The combined edge configurations whose pieces draw blended (Draw's switch at 0x10019e115).
bool EdgeConfigBlends(std::uint32_t config) {
    switch (config) {
        case 1: case 3: case 0x100: case 0x300: case 0x301: case 0x10000: case 0x30000: case 0x30100:
        case 0x1000000: case 0x1000003: case 0x3000000: case 0x3010000:
            return true;
        default:
            return false;
    }
}

// Pieces with a support pylon and an opaque first corner, and every piece with flag 0x80000, choose their state
// from the edge configuration; the rest draw blended.
bool DrawsBlended(const cSC4NetworkOccupant& piece) {
    const bool byEdges = piece.HasNetworkFlag(0x80000) || (piece.HasNetworkFlag(kNetworkFlagSupportPylon) && piece.Corner(0).color[3] == 0xff);
    return !byEdges || EdgeConfigBlends(piece.GetEdgeStore().CombinedConfig());
}

// port (mod "roadstyles"): the sides of the city in a road variant's mark (0 west, 1 north, 2 east, 3 south) as sides of its picture.
unsigned PictureSides(const cSC4NetworkOccupant& piece) {
    static constexpr int kCorners[4][2] = {{0, 1}, {0, 3}, {3, 2}, {1, 2}};
    SC4TileCorner corner[4];
    cSC4NetworkOccupant::TextureCoordinates(corner, piece.GetRotationAndFlip());
    unsigned sides = 0;
    for (int side = 0; side < 4; ++side) {
        if (!((piece.RoadVariantMark() >> (4 + side)) & 1)) continue;
        const SC4TileCorner &a = corner[kCorners[side][0]], &b = corner[kCorners[side][1]];
        sides |= a.u == b.u ? (a.u < 0.5f ? 1u : 4u) : (a.v < 0.5f ? 2u : 8u);
    }
    return sides;
}

struct QuadTextures {
    std::uint32_t under = 0, piece = 0;
};
// The under texture, which has no fallback, and the piece texture at the variation, falling back to the plain piece when the
// variation has no texture (i386 0x00133da8 -> GetTexture 0x00135342).
QuadTextures TexturesOf(const cSC4NetworkOccupant& piece, int zoom) {
    QuadTextures out;
    if (const std::uint32_t under = piece.UnderTexture()) out.under = cSC4NetworkOccupantModel::GetTexture(under, 0, zoom);
    if (g_host && piece.IsRoadVariant() && (piece.GetNetworkFlag() & 0x1fff) == 1 && (piece.PieceId() & 0xf) == 0)
        for (const std::uint32_t id : {piece.GetVariation() * 0x10u + piece.PieceId(), piece.PieceId()})   // as GetTexture: variations 4..7 have no picture of their own
            if (!out.piece) out.piece = g_host->TurningLaneTexture(id + static_cast<std::uint32_t>(zoom), PictureSides(piece));
    if (!out.piece) out.piece = cSC4NetworkOccupantModel::GetTexture(piece.GetVariation() * 0x10u + piece.PieceId(), piece.PieceId(), zoom);
    return out;
}

// An add-on part's texture; 0: it is not drawn. While the water is shown, a part whose first corner is under the water level is
// not (i386 0x00134150).
std::uint32_t PartTexture(const SC4AddOnPart& part, bool water, int zoom) {
    if (water && !(g_host->WaterLevel(part.corner[0].x, part.corner[0].z) <= part.corner[0].y)) return 0;
    return cSC4NetworkOccupantModel::GetTexture(part.id, 0, zoom);
}

// With the city: what a draw or a record reads of the colours is of the view now.
void Light(cSC4NetworkOccupant& piece) {
    if (INetworkOccupantLighting* lighting = g_host ? g_host->Lighting() : nullptr) piece.LightForView(*lighting);
}

// port (mod "realistic"): a traffic circle's island, drawn by us (the game has no picture of one): a low white dome 4 m across
// on a dark rim, two fans of plain colour without a texture. It lies on the piece at the piece's own heights, so it follows a
// slope, and takes the light of the piece's corners, so it is dark at night.
void DrawTrafficCircle(SC4DrawContext* context, const cSC4NetworkOccupant& piece) {
    constexpr int kSides = 16;
    constexpr float kRadius[2] = {2.3f, 2.0f}, kEdge[2] = {0.04f, 0.06f}, kCrown[2] = {0.04f, 0.18f}, kGrey[2] = {70.0f, 235.0f};   // rim, dome
    float centre[3];
    piece.GetPosition(centre);
    float light[3] = {};
    for (int corner = 0; corner < 4; ++corner)
        for (int c = 0; c < 3; ++c) light[c] += static_cast<float>(piece.Corner(corner).color[c]) * (0.25f / 255.0f);
    SC4TileCorner fans[2 * kSides * 3];
    SC4TileCorner* next = fans;
    for (int fan = 0; fan < 2; ++fan) {
        const auto point = [&](float radius, int side, float lift) {
            const float angle = static_cast<float>(side) * (6.2831853f / kSides);
            SC4TileCorner at;
            at.x = centre[0] + radius * std::cos(angle);
            at.z = centre[2] + radius * std::sin(angle);
            at.y = piece.GetAltitude(at.x, at.z) + lift;
            for (int c = 0; c < 3; ++c) at.color[c] = static_cast<std::uint8_t>(kGrey[fan] * light[c]);
            at.color[3] = piece.Corner(0).color[3];
            return at;
        };
        for (int side = 0; side < kSides; ++side) {   // wound as the piece's own triangles
            *next++ = point(0.0f, 0, kCrown[fan]);
            *next++ = point(kRadius[fan], side + 1, kEdge[fan]);
            *next++ = point(kRadius[fan], side, kEdge[fan]);
        }
    }
    context->EnableTextureStateFlag(false, 0);
    context->DrawPrims(0, 10, 2 * kSides * 3, fans);
    context->EnableTextureStateFlag(true, 0);
}

struct OneWayArrow {
    std::uint32_t texture = 0;   // 0: none
    std::uint8_t orientation = 0;
};
OneWayArrow ArrowOf(cSC4NetworkOccupant& piece, int zoom);
}  // namespace

INetworkModelHost* NetworkModelHost() { return g_host; }
void SetNetworkModelHost(INetworkModelHost* host) { g_host = host; }

cSC4NetworkOccupantModel::cSC4NetworkOccupantModel(cSC4NetworkOccupant& occupant) : occupant_(occupant) {
    static_cast<cISC4Occupant&>(occupant_).AddRef();
    SetOwner(static_cast<cISC4Occupant*>(&occupant));
}

cSC4NetworkOccupantModel::~cSC4NetworkOccupantModel() { static_cast<cISC4Occupant&>(occupant_).Release(); }

void cSC4NetworkOccupantModel::GetWorldBounds(cS3DBoundingBox& out) { occupant_.GetBoundingBox(out.min, out.max); }

void cSC4NetworkOccupantModel::GetTransform(cS3DTransform& out) {
    // GetModelInstances puts the tile's position in the transform; the quad itself is in world coordinates.
    cS3DModelInstanceBasic::GetTransform(out);
    float position[3];
    occupant_.GetPosition(position);
    for (int i = 0; i < 3; ++i) out.translation[i] = position[i];
}

void cSC4NetworkOccupantModel::GetSortValue(std::uint32_t& out) const {
    out = GetTexture(occupant_.PieceId() + occupant_.GetVariation() * 0x10u, 0, 0);
}

std::uint32_t cSC4NetworkOccupantModel::GetTexture(std::uint32_t id, std::uint32_t fallback, int zoom) {
    if (!g_host) return 0;
    const std::uint32_t texture = g_host->NetworkTexture(id + ((id & 0xf) == 0 ? static_cast<std::uint32_t>(zoom) : 0u));
    if (texture || fallback == id || fallback == 0) return texture;
    return g_host->NetworkTexture(fallback + ((fallback & 0xf) == 0 ? static_cast<std::uint32_t>(zoom) : 0u));
}

int cSC4NetworkOccupantModel::Draw(SC4DrawContext* context, bool highlight) {
    if (!context) return 1;
    Light(occupant_);
    const int zoom = context->Zoom();
    const cSC4PackedRenderState* state = DrawsBlended(occupant_) ? &PackedStates().blend : &PackedStates().noBlend;
    context->SetRenderState(*state);
    context->ResetModelViewTransform();
    // The highlight pass (i386 0x00133f02) draws only a highlighted piece, self-lit in the highlight colour, and draws
    // every primitive a second time with the highlight state.
    if (highlight) {
        if (occupant_.GetHighlight() == 0) return 1;
        context->SetSelfLitShade(kHighlightShade);
    } else {
        context->ResetShade();
    }
    if (occupant_.HasAnyNetworkFlag(kNetworkFlagQuadDrawA | kNetworkFlagQuadDrawB)) {
        const QuadTextures textures = TexturesOf(occupant_, zoom);
        if (textures.piece) {
            context->SetTexWrapModes(2, 2, 0);
            context->SetTexFiltering(1, 1, 0);
            context->SetVertexBuffer(10, 4, &occupant_.Corner(0));
            const std::uint16_t* indices =
                occupant_.HasNetworkFlag(0x1000000) ? kFlippedTriangleIndices : kTriangleIndices;
            for (std::uint32_t texture : {textures.under, textures.piece}) {
                if (!texture) continue;
                context->SetTexture(static_cast<int>(texture), 0);
                const auto quads = [&] { DrawQuad(context, occupant_, indices); };
                quads();
                if (highlight) DrawHighlighted(context, *state, 2, quads);
            }
            DrawOneWayArrow(context, highlight, *state, zoom);   // over the piece (vslot 0x170)
            if (occupant_.IsTrafficCircle()) DrawTrafficCircle(context, occupant_);
        }
    }
    const std::vector<SC4AddOnPart>& parts = occupant_.AddOnParts();
    if (!parts.empty()) {
        context->SetTexWrapModes(3, 3, 0);
        context->SetTexFiltering(1, 1, 0);
        const bool water = g_host && g_host->WaterShown();
        for (const SC4AddOnPart& part : parts) {
            const std::uint32_t texture = PartTexture(part, water, zoom);
            if (!texture) continue;
            context->SetTexture(static_cast<int>(texture), 0);
            context->DrawPrims(0, 10, 3, part.corner);
            if (highlight) DrawHighlighted(context, *state, 3, [&] { context->DrawPrims(0, 10, 3, part.corner); });
        }
    }
    if (highlight) context->ResetShade();
    return 1;
}

// The light is in the corners' colours, which the city changes.
bool cSC4NetworkOccupantModel::AddDrawState(const SC4DrawContext& context, DrawState& state) {
    Light(occupant_);
    const int zoom = context.Zoom();
    state.Add(DrawsBlended(occupant_));
    state.Add(occupant_.IsTrafficCircle());
    for (const std::uint32_t flag : {kNetworkFlagQuadDrawA, kNetworkFlagQuadDrawB, 0x1000000u}) state.Add(occupant_.HasNetworkFlag(flag));
    if (occupant_.HasAnyNetworkFlag(kNetworkFlagQuadDrawA | kNetworkFlagQuadDrawB)) {
        const QuadTextures textures = TexturesOf(occupant_, zoom);
        const OneWayArrow arrow = textures.piece ? ArrowOf(occupant_, zoom) : OneWayArrow{};
        SC4TileCorner corners[4];
        std::memcpy(corners, &occupant_.Corner(0), sizeof corners);
        state.Add(textures.under);
        state.Add(textures.piece);
        state.Add(arrow.texture);
        state.Add(arrow.orientation);
        state.Add(corners);
        if (arrow.texture) {   // the arrow's draw leaves the piece the coordinates of its rotation: only then is the next draw the same
            cSC4NetworkOccupant::TextureCoordinates(corners, occupant_.GetRotationAndFlip());
            if (std::memcmp(corners, &occupant_.Corner(0), sizeof corners) != 0) return false;
        }
    }
    const std::vector<SC4AddOnPart>& parts = occupant_.AddOnParts();
    const bool water = !parts.empty() && g_host && g_host->WaterShown();
    state.Add(parts);
    for (const SC4AddOnPart& part : parts) state.Add(PartTexture(part, water, zoom));
    return true;
}

namespace {
// DrawOneWayArrow(...)::kArrowOrientation (i386 0x00844fe0, read from the binary): per set of edges (bit i = edge i of
// the one-way type), the texture rotation/flip of the arrow for a positive and a negative direction sum; 0xff = no arrow.
constexpr std::uint8_t kArrowOrientation[16][2] = {
    {0xff, 0xff}, {0xff, 0xff}, {0xff, 0xff}, {0x83, 0x02}, {0xff, 0xff}, {0x01, 0x03}, {0x03, 0x82}, {0xff, 0xff},
    {0xff, 0xff}, {0x01, 0x80}, {0x02, 0x00}, {0xff, 0xff}, {0x81, 0x00}, {0xff, 0xff}, {0xff, 0xff}, {0xff, 0xff}};

// Only a plain straight or curved one-way piece (two edges, each of connection kind 1..3, in one of the six simple
// configurations) gets an arrow: texture 0xbe35eb0 on a straight, 0xbe35ec0 on a curve (whose edges 1 and 2 read their
// direction pair swapped). The direction bits vote (1 = +1, 2 = -1) for the arrow's orientation.
OneWayArrow ArrowOf(cSC4NetworkOccupant& piece, int zoom) {
    const std::uint8_t directions = piece.GetOneWayDirections();   // vslot 0x114
    if (!directions) return {};
    const std::uint32_t edges = piece.GetEdgeTypesFlag(10);   // vslot 0x98
    if ((edges & 0xfcfcfcfcu) != 0) return {};
    const std::uint32_t edgeSet = ((((edges & 0x03030303u) + 0x03030303u) & 0x04040404u) * 0x01020408u) >> 26;
    std::uint8_t orientation = kArrowOrientation[edgeSet][0];
    if (orientation == 0xff) return {};
    switch (edges) {
        case 0x301: case 0x20002: case 0x30100: case 0x1000003: case 0x2000200: case 0x3010000: break;
        default: return {};
    }
    std::uint32_t bits = directions;
    std::uint32_t textureId = 0xbe35eb0;
    if (((1u << edgeSet) & 0x1248u) != 0) {   // the curves (edges 0+1, 1+2, 0+3, 2+3)
        bits = (bits & ~0x3cu) + (bits & 0x14u) * 2 + ((bits & 0x28u) >> 1);
        textureId = 0xbe35ec0;
    }
    int sum = 0;
    for (int shift = 0; shift != 8; shift += 2) {
        const std::uint32_t d = ((bits & 0xffu) >> shift) & 3u;
        if (d == 1) ++sum;
        else if (d == 2) --sum;
    }
    if (sum < 0) orientation = kArrowOrientation[edgeSet][1];
    return {cSC4NetworkOccupantModel::GetTexture(textureId, 0, zoom), orientation};   // vslot 0x180
}
}  // namespace

// The arrow borrows the quad's corners with other texture coordinates and puts the piece's own coordinates back afterwards.
void cSC4NetworkOccupantModel::DrawOneWayArrow(SC4DrawContext* context, bool highlight, const cSC4PackedRenderState& state, int zoom) {
    const OneWayArrow arrow = ArrowOf(occupant_, zoom);
    if (!arrow.texture) return;
    context->SetRenderState(PackedStates().blend);                 // sPackedRenderState
    context->SetTexture(static_cast<int>(arrow.texture), 0);
    occupant_.SetTextureCoordinates(arrow.orientation);
    const std::uint16_t* indices = occupant_.HasNetworkFlag(0x1000000) ? kFlippedTriangleIndices : kTriangleIndices;
    const auto quads = [&] { DrawQuad(context, occupant_, indices); };
    quads();
    if (highlight) DrawHighlighted(context, state, 2, quads);
    context->SetRenderState(state);
    occupant_.SetTextureCoordinates(occupant_.GetRotationAndFlip());
}

// cSC4NetworkOccupant::Pick (i386 0x00133abc): the ray against the piece's bounding box with its top raised 0.1 m (a flat piece
// still has a face to hit); a hit no farther than the nearest so far becomes the nearest.
bool cSC4NetworkOccupantModel::Pick(cSC4PickContext* context) {
    if (!context) return false;
    float boxMin[3], boxMax[3];
    occupant_.GetBoundingBox(boxMin, boxMax);
    boxMax[1] += 0.1f;   // i386 0x00a70714
    float hit[3] = {0.0f, 0.0f, 0.0f};
    if (!SC4GeometryUtilities::RayIntersectsBoundingBox(&context->origin.x, &context->direction.x, boxMin, boxMax, hit)) return false;
    const float distance = SC4GeometryUtilities::LengthOfLine(&context->origin.x, hit);
    if (distance > context->maxDistance) return false;
    context->maxDistance = distance;
    return true;
}

}  // namespace sc4
