// cSC4NetworkTool — the road / rail / highway / pipe / subway / power-line drawing tool: it turns a mouse drag
// into a list of cells (`ComputeDraggedCells`), breaks the drag into straight and diagonal segments, solves the
// tile set (edge subtypes, intersections, bridges, tunnels, vertex heights), inserts the occupants and keeps the
// preview in sync. 196 symbols at 0x1001862bc..0x10071ef55, vtable 0x100a7a918 (+0x0 = cISC4NetworkTool, 83
// slots; +0x8 = cIGZMessageTarget2, 4 slots).
//
// This file recovers the object itself: construction / destruction, the init & shutdown handshake with the
// engine globals, the state accessors the input controls and the UI poll, the failure reason, the anchor /
// placement-parameter copies, the bridge & neighbour-connection queries, the network-type flag helpers, the
// padded-rect helper, the terrain highlight of the valid part of the drag and the straight/diagonal splitter
// (`BreakIntoStraightAndDiagSegments`).  The solving pipeline (SolveNetwork, ApplyNetworkRules, bridges, tunnels,
// highway intersections) and the occupant insertion are ported in NetworkToolSolve.cpp, NetworkToolIntersections.cpp
// and NetworkToolTunnels.cpp; the functions still `recovered-partial` in notes/ledger.csv (applied from
// notes/ledger_applied/cSC4NetworkTool.txt) are named in the vtable-order comment blocks below so the gaps are visible.
//
// Object layout (0x638 bytes through the last stored pointer; offsets are the original ones):
//   +0x000 vtable cISC4NetworkTool        +0x008 vtable cIGZMessageTarget2
//   +0x010 std::vector<uint32_t>          +0x028 AddRef/Release count (starts at 0)
//   +0x02c bool inited (Init guard)       +0x030 cSC4NetworkWorldCache (0x50 B)
//   +0x080 cSTETerrain* (counted)         +0x088 cISC4OccupantManager* (counted)
//   +0x090 city view model* (counted)     +0x098 bool  +0x09a bool (1)  +0x09b bool forceReload
//   +0x0a0 std::vector<tDraggedStep> (12-byte steps)        +0x0b8 std::vector<SC4Point<u32>> cells
//   +0x0d0 bool stepIsHorizontal           +0x0d4 totalSteps
//   +0x0d8 straightSteps                   +0x0dc validSteps   +0x0e0/+0x0e4 int (segment split output)
//   +0x0e8 unordered_set<u32>              +0x110 std::vector<tSolvedCell> (12-byte solved tiles)
//   +0x128 unordered_set<u32>              +0x150 unordered_set<u32> (the fixed-vertex ids)
//   +0x178 std::vector<tIntersection> (0x38)              +0x190 std::vector<tBridge> (0x2c)
//   +0x1a8 std::vector<u32>                +0x1c0 std::vector<tReservedCell> (0x14)
//   +0x1d8 uint32 (renderer altitude from message 0xa6b79602)  +0x1e0 std::vector<u32>
//   +0x1f8 std::vector<tNeighborConnection> (0x15+)       +0x210 std::vector<SC4Point<u32>> anchors
//   +0x228 cSC4VertexHtConstraintSatisfier                +0x328 cSC4VertexHtConstraintSatisfier
//   +0x428 uint32 networkFlags (~kFlagForNetworkType[type] & 0x1f4f)
//   +0x430 cSC4NetworkPreview* (counted)  +0x438 std::vector<int> possibleBridges
//   +0x450 int preferredBridge (-1)       +0x454 float bridgeAltitudeOverride (-1.0f)
//   +0x458 int (1)                        +0x45c int failureReason
//   +0x460 cRZCellMap*                    +0x468 std::set<cRZAutoRefCount<cISC4Occupant>> (highlighted)
//   +0x480 (unused)                       +0x488 std::set<cRZAutoRefCount<cISC4Occupant>> (preview)
//   +0x4a0 bool previewUpdateEnabled (1)  +0x4a4 float cellSize  +0x4a8 float slopeRise
//   +0x4ac int cityWidth  +0x4b0 int cityHeight  +0x4b4 int width+1  +0x4b8 int height+1
//   +0x4bc int[16] initScratch (Init writes width-derived rect/padding values; see the quirk note)
//   +0x500 cISC4NetworkTool::tPlacementParams (0xe8 B, copied from the network type info at Init)
//   +0x5e8 std::vector<int> waterBridgeTypes             +0x600 std::vector<int> landBridgeTypes
//   +0x618 bool hasBridgeTypes            +0x620 const cSC4NetworkTypeInfo* (one 0x180-byte record)
//   +0x628 uint32 networkType (ctor argument)             +0x62c uint32 placementFlagMask
//   +0x630 cISC4NetworkORFilter* (counted)
#pragma once
#include "sc4/CommonIIDs.h"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <list>
#include <map>
#include <string>
#include <unordered_set>
#include <vector>

#include "gz/cIGZMessage2.h"
#include "gz/cIGZUnknown.h"
#include "gz/cIGZString.h"
#include "gz/cIGZUnknown.h"
#include "rz/cRZString.h"
#include "sc4/NetworkIntersectionRules.h"

class cRZIniFile;
class cIGZFile;
struct cGZPersistResourceKey;

namespace sc4 {

class cISC4Occupant;   // sc4/Occupant.h

class cISC4NetworkToolUI;
class cSC4NetworkOccupant;
class cSC4NetworkOccupantWithPreBuiltModel;
class cSC4NetworkTool;
class cSC4NetworkConstructionCrew;
class cSC4TileEvaluator;

// SC4Point<unsigned int>: two u32 at +0x0 (x) and +0x4 (z). The engine's template also has AddClamped etc.,
// none of which the recovered tool functions call.
template <typename T>
struct SC4PointT {
    T x{};
    T z{};
    bool operator==(const SC4PointT& o) const { return x == o.x && z == o.z; }
    bool operator<(const SC4PointT& o) const { return x != o.x ? x < o.x : z < o.z; }
};
using SC4PointU = SC4PointT<std::uint32_t>;

// SC4Rect<unsigned int>: x0, z0, x1, z1 (inclusive), written by GetPaddedRectAroundCell.
struct SC4RectU {
    std::uint32_t x0{}, z0{}, x1{}, z1{};
};

// Interface ids (QueryInterface @ 0x100186cc2): 1 = cIGZUnknown, 0x0a74ca15 = cISC4NetworkTool,
// 0x452294aa = cIGZMessageTarget2 (returns the +8 sub-object).
constexpr std::uint32_t kGZIID_cISC4NetworkTool = 0x0a74ca15;

// The message Init registers on the message server (@ 0x100187752: spMS2 slot +0x28, id 0xa6b79602) and
// DoMessage consumes: payload 2 holds a pointer to the new altitude (+0x1d8).
constexpr std::uint32_t kNetworkToolMessageZoomRotation = 0xa6b79602;

// cISC4NetworkManager::eNetworkType, in the order ReloadNetworkTypeInfo (0x100186f9c) initialises the records.
enum eNetworkType : std::uint32_t {
    kNetworkRoad = 0,
    kNetworkRail = 1,
    kNetworkHighway = 2,
    kNetworkStreet = 3,
    kNetworkPipe = 4,
    kNetworkPowerLine = 5,
    kNetworkAvenue = 6,
    kNetworkSubway = 7,
    kNetworkLightRail = 8,
    kNetworkMonorail = 9,
    kNetworkOneWayRoad = 10,
    kNetworkDirtRoad = 11,
    kNetworkGroundHighway = 12,
    kNetworkTypeCount = 13,
};

// kFlagForNetworkType @ 0x100a19aa0 (13 entries; the file-local table the binary instantiates in this
// translation unit): one bit per network type. Note the two flag-scanning loops below only walk the first 12
// entries — ground highway (bit 0x1000) is a quirk of the original, kept on purpose.
constexpr std::uint32_t kFlagForNetworkType[kNetworkTypeCount] = {
    0x0001, 0x0002, 0x0004, 0x0008, 0x0010, 0x0020, 0x0040,
    0x0080, 0x0100, 0x0200, 0x0400, 0x0800, 0x1000,
};

// kNetworkPlacementExemplarIDs @ 0x100a19ae0 (passed to ReloadNetworkSpecificInfo in Init).
constexpr std::uint32_t kNetworkPlacementExemplarIDs[kNetworkTypeCount] = {
    0x0781214f, 0x0814e612, 0xa8433f6b, 0x492a03a3, 0x095117db, 0x00000000, 0x2b730a17,
    0x0a367ca7, 0xcb79e089, 0xebe08882, 0x8bda0c2b, 0xebe08cda, 0x0be08c87,
};

// The mask the tool keeps for "networks this tool may place" (+0x62c) and the flags that limit it (+0x428).
constexpr std::uint32_t kNetworkFlagMask = 0x1f4f;

// The network tuning examplar GetOccupantExemplar (0x100188abe) reads: type 0x6534284a, property 0xa52160f5.
constexpr std::uint32_t kNetworkTuningType = 0x6534284a;
constexpr std::uint32_t kNetworkTuningProperty = 0xa52160f5;

// SC4LoadString group used for the failure reasons (0x10018fe7a).
constexpr std::uint32_t kFailureReasonStringGroup = 0x2a592fd1;

// cSC4NetworkModelInfo (8 bytes in the i386 build): one model of a bridge piece and the rotation it is placed with.
struct cSC4NetworkModelInfo {
    std::uint32_t id = 0;        // +0x0 the model exemplar (group = the network type's default exemplar group)
    std::uint8_t rotation = 0;   // +0x4
};

// cSC4NetworkBridgeSpecialization: a fixed piece list for one exact span length, read from the bridge specialization
// script ({0x0a5bcf4b, 0xaa5bcf57, 0x1000 + type}, ReadBridgeTypeSpecializations i386 0x0015616e, NetworkBridgeTypes.cpp).
// ConstructSpecializedBridge lays a bridge of that span out from it; any other span takes the parametric layout.
struct cSC4NetworkBridgeSpecialization {
    // cSC4NetworkBridgeSpecialization::Piece (0x14 bytes in the i386 build): one cell, in drag order (width cells per step).
    struct Piece {
        float height = 0.0f;            // +0x00 the model height over the deck
        std::uint32_t model = 0;        // +0x04 the model exemplar id
        std::uint8_t rotation = 0;      // +0x08 added to the drag direction
        float supportHeight = -1.0f;    // +0x0c >= 0: a support column under the piece
        int attribute = 0;              // +0x10 1 = a suspension tower ("pylon"), 2 = a suspension end ("end")
    };
    std::vector<Piece> pieces;          // +0x00
    std::vector<float> heights;         // +0x0c the deck height at each step boundary (one more than the steps)
};

// cSC4NetworkBridgeTypeInfo (0x17c bytes in the i386 build; ctor 0x0068611a, filled by ReadBridgeTypeInfo 0x0015340c from the
// bridge exemplar an entry of the network ini's "<Type>BridgeExemplars" section names). The comments carry the i386 offsets
// and the exemplar properties; the names follow how ConstructParametricBridge, SelectBridgeElevation and FindBestBridgeType
// use the values.
struct cSC4NetworkBridgeTypeInfo {
    std::uint32_t id = 0;                              // +0x00 the ini key
    std::uint32_t minSpan = 0;                         // +0x04 0x482cb458 (default rampLength * 2 + 2)
    std::uint32_t maxSpan = 0;                         // +0x08 0x482cb467 (default 100000)
    std::uint32_t width = 1;                           // +0x0c 0x482cb45f: cells across the deck (default 1)
    std::uint32_t rampLength = 0;                      // +0x10 0x482cb442: steps of end pieces at each side
    std::vector<cSC4NetworkModelInfo> rampModels;      // +0x14 0x482cb443 ids / 0x482cb444 rotations (rampLength * width)
    std::vector<float> rampSupportHeights;             // +0x20 0x482cb44d (rampLength)
    std::uint32_t deckModel = 0;                       // +0x2c 0x482cb445: the span piece between pylons
    std::uint8_t deckRotation = 0;                     // +0x30 0x482cb446
    std::uint32_t pylonSpacing = 0;                    // +0x34 0x482cb447
    std::uint32_t pylonInset = 0;                      // +0x38 0x482cb459 (default pylonSpacing)
    float pylonSpacingFactor = 0.0f;                   // +0x3c 0x482cd465
    std::uint32_t pylonLength = 0;                     // +0x40 0x482cb448: steps one pylon group covers
    std::vector<cSC4NetworkModelInfo> pylonModels;     // +0x44 0x482cb449 ids / 0x482cb44a rotations (pylonLength * width)
    std::vector<float> pylonSupportHeights;            // +0x50 0x482cb44c (pylonLength)
    float waterClearance = 0.0f;                       // +0x5c 0x482cb441: deck height over a water cell's surface
    std::vector<float> rampRise;                       // +0x60 rampLength + 1 entries, from the 0x482cb44b pairs
    std::vector<float> rampDrop;                       // +0x6c rampLength entries, from the 0x482cb44b pairs
    float landClearance = 0.0f;                        // +0x78 rampRise[0]: deck height over a land cell
    std::uint32_t lastSupportedRamp = 0;               // +0x7c the last ramp step (>= 1) whose support height is >= 0
    std::vector<float> rampFootprint;                  // +0x80 0x482cb44e: 4 corners, then the three quarter turns
    std::vector<float> pylonFootprint;                 // +0x8c 0x482cb45e (default the 0x482cb44e corners), same layout
    bool isLand = false;                               // +0x98 0x482cb44f (-> landBridgeTypes_)
    bool isWater = false;                              // +0x99 0x482cb450 (-> waterBridgeTypes_)
    float suspensionSag = 0.0f;                        // +0x9c 0x482cb455 (main span wires)
    float suspensionEndSag = 0.0f;                     // +0xa0 0x482cb456 (end span wires)
    float suspensionHeight = 0.0f;                     // +0xa4 0x482cb457: the wire height at a tower (every suspended piece +0x3c)
    std::uint32_t minPylons = 0;                       // +0xa8 0x482cb45a
    std::uint32_t maxPylons = 100;                     // +0xac 0x482cb45b
    std::uint32_t suspensionTopTexture = 0;            // +0xb0 0x482cb45c: the wire texture (suspension wires when this and +0xb4 are set)
    std::uint32_t suspensionHangerTexture = 0;         // +0xb4 0x482cb45d: the texture of the hanger tiles below the wire
    float suspensionTileHeight = 0.0f;                 // +0xb8 0x482cb471: the height of one wire tile (0: the tile is square)
    float suspensionDeckOffset = 0.0f;                 // +0xbc 0x482cd460: the hangers start this far above the deck
    float suspensionInset = 0.0f;                      // +0xc0 0x482cd461: the wire plane moves this far in from the deck edge
    float pylonDeckOffset = 0.0f;                      // +0xc4 0x482cd462: added to a pylon piece's model height
    float minWaterDepth = 0.0f;                        // +0xc8 0x482cd463: FindBestBridgeType's clearance window
    float maxWaterDepth = 10000.0f;                    // +0xcc 0x482cd464
    float passageClearance = 0.0f;                     // +0xd0 0x482cb468: subtracted for the piece's passage ceiling
    float deckOffset = 0.0f;                           // +0xd4 0x482cb472: added to every piece's model height
    bool hasCables = false;                            // +0xd8 set when 0x482cb46b/6c/69/6a/6d/6e are all present
    std::uint32_t cableTexture = 0;                    // +0xdc 0x482cb46b: the texture of a cable quad
    float cableHalfWidth = 0.0f;                       // +0xe0 0x482cb46c: half the cable quad height
    float cableTowerA[2][3] = {};                      // +0xe4 0x482cb469
    float cableTowerB[2][3] = {};                      // +0xfc 0x482cb46a
    float cableDeck[2][3] = {};                        // +0x114 0x482cb46d
    float cableDeckMirrored[2][3] = {};                // +0x12c 0x482cb46d with x negated
    std::uint32_t cableCount = 0;                      // +0x144 0x482cb46e: cables per fan
    std::uint32_t bitmapKeyA = 0;                      // +0x148 0x482cb46f [0] (GetBridgeBitmapKey)
    std::uint32_t bitmapKeyB = 0;                      // +0x14c 0x482cb46f [1]
    std::uint32_t unknown150[2] = {};                  // +0x150 0x482cb470
    std::string name;                                  // +0x158 cRZString: the ini entry's fourth field, or 0x482cd466
    std::map<int, cSC4NetworkBridgeSpecialization> specializations;   // +0x164 by span length
};

// cSC4NetworkSupportStructInfo (ReadSupportStructureInfo i386 0x0015495c), keyed by property 0xe974eaa1 in the network type
// info's hash map (LoadSupports reads every exemplar of group 0x8974f80f).
struct cSC4NetworkSupportStructInfo {
    std::vector<std::uint32_t> edges;    // +0x00 0xe974eaa2: corner pairs (0-3, 4 = the middle) of the edges that take supports
    std::vector<float> footprint;        // +0x0c 0xe974eaa3: 4 corners, then the three quarter turns
};

class cISCPropertyHolder;
// cSC4NetworkTypeInfo::LoadBridgeTypes (i386 0x00156290): every entry of the ini section ("<key>=<type>,<group>,<instance>,<name>")
// names a bridge exemplar; ReadBridgeTypeInfo appends one record per entry (and drops it again when the line is malformed).
void LoadNetworkBridgeTypes(::cRZIniFile& ini, const char* section, std::vector<cSC4NetworkBridgeTypeInfo>& out,
                            std::uint32_t specializationInstance, int width);
// cBridgeSpecializationParser::Parse (i386 0x0015604e) on a specialization script: each "bridge <id>" block's "length <n>"
// layouts go into that bridge type's specializations (`width` cells per step). False when the script stops on an error (what
// was read before it stays).
bool ParseNetworkBridgeSpecializations(const char* text, long size, std::vector<cSC4NetworkBridgeTypeInfo>& types, int width);
// ReadBridgeTypeInfo (i386 0x0015340c) for one exemplar: false (and `out` untouched past its id and name) when it does not load.
bool ReadNetworkBridgeTypeInfo(const cISCPropertyHolder* exemplar, cSC4NetworkBridgeTypeInfo& out);
// cSC4NetworkTypeInfo::LoadSupports (i386 0x00151cda) -> ReadSupportStructureInfos: every exemplar of the group.
void LoadNetworkSupportStructures(std::uint32_t group, std::map<std::uint32_t, cSC4NetworkSupportStructInfo>& out);

// cISC4NetworkTool::tPlacementParams (0xe8 bytes): the block the network type info keeps at +0x80 and the tool
// copies to +0x500 in Init, then hands back in GetPlacementParams (0x1002ed4e8).
struct cSC4NetworkPlacementParams {
    std::uint32_t unknown00[4];             // +0x00
    union {
        std::uint32_t unknown10[2];         // +0x10 (the base tool only ever copies these words)
        float float10[2];                   // +0x14 is read as a float by the underground tool (cSC4NetworkCellInfo +0x70)
    };
    float maxSlope = 0.0f;                  // +0x18: Init stores tan(maxSlope) * cellSize at +0x4a8
    std::uint32_t unknown1c = 0;            // +0x1c
    std::uint32_t unknown20 = 0;            // +0x20
    std::uint8_t unknown24 = 0;             // +0x24
    // +0x25: when set the drag is forced to a pure straight or pure diagonal line
    // (BreakIntoStraightAndDiagSegments 0x10071aa64 reads it as `this[0x525]`, DrawNetworkLine as well).
    std::uint8_t straightOrDiagonalOnly = 0;
    std::uint8_t unknown26[2] = {0, 0};     // +0x26
    std::vector<std::uint32_t> list28;      // +0x28
    union {
        std::uint32_t unknown40[8];         // +0x40 (the base tool only ever copies these words)
        float float40[8];                   // +0x40 is read as a float by the underground tool (cSC4NetworkCellInfo +0x70)
    };
    std::vector<std::uint32_t> list60;      // +0x60
    std::vector<std::uint32_t> list78;      // +0x78
    std::vector<float> list90;              // +0x90
    // +0xa8 (i386 +0x78, ten words: the i386 copy constructor 0x00670036 copies 0x78..0x9c). [6] / [7] are per-cell
    // costs the solution adds for the tunnel / bridge cells, [8] the cost of one unit of terrain change (GetCostOfSolution).
    union {
        std::uint32_t unknownA8[10];
        float floatA8[10];
    };
    std::vector<std::uint32_t> listD0;      // +0xd0
};

// cSC4NetworkTool::tDraggedStep (12 bytes, vector at +0xa0): the half-open cell range of one drag step.
struct tDraggedStep {
    std::uint32_t firstCell = 0;   // +0x0 index into the dragged-cell vector (+0xb8)
    std::uint32_t lastCell = 0;    // +0x4
    std::uint32_t direction = 0;   // +0x8: 0 = regular step (IsRegularStep), 3 = stepped/short step
};

// cSC4NetworkTool::tIntersection (0x28 bytes in the i386 build, vector at i386 +0xcc): one pre-built intersection the drag or the
// intersection tool places: the rule, its anchor cell, the drag step it starts at and the two step offsets of the rule after it
// (the records whose second offset lies within the valid steps are marked, kept out of the solve and placed), and the cells
// RemoveHighwayIntersectionPiecesFromSetOfCellsToBeSolved took out of the solve set.
struct tIntersection {
    std::uint32_t ruleId = 0;      // +0x00
    int x = 0;                     // +0x04
    int z = 0;                     // +0x08
    int step = 0;                  // +0x0c
    int stepA = 0;                 // +0x10 step + StepOffsets a
    int stepB = 0;                 // +0x14 step + StepOffsets b
    std::vector<std::uint32_t> cells;   // +0x1c
};

// cSC4NetworkTool::BridgeCablePiece (0x20 bytes in the i386 build): one straight cable stretch InsertBridgePiece draws as a
// thin quad pair on the piece (PlotBridgeCable fills them).
struct tBridgeCablePiece {
    float from[3] = {};             // +0x00
    float to[3] = {};               // +0x0c
    float halfWidth = 0.0f;         // +0x18
    std::uint32_t texture = 0;      // +0x1c
};

// cSC4NetworkTool::tBridgePiece (0x50 bytes in the i386 build): one cell of a bridge as ConstructParametricBridge lays it out.
struct tBridgePiece {
    int kind = 0;                   // +0x00 0 = ramp (end) piece, 1 = pylon piece, 2 = span piece
    std::uint32_t x = 0;            // +0x04 the cell
    std::uint32_t z = 0;            // +0x08
    std::uint32_t model = 0;        // +0x0c the piece's model exemplar id
    std::uint8_t rotation = 0;      // +0x10
    float corners[4] = {};          // +0x14 the deck heights at the cell's corners (CopyBridgeElevationConstraintsIntoCellInfo)
    float modelHeight = 0.0f;       // +0x24 the height the model is placed at
    float supportHeight = -1.0f;    // +0x28 >= 0: a support column goes down from the piece (InsertBridgePiece)
    float wire[4] = {};             // +0x2c suspension wire heights as a fraction of wireValue (PlotBridgeSuspensionWires)
    float wireValue = 0.0f;         // +0x3c the bridge type's suspensionHeight
    std::uint8_t suspension = 0;    // +0x40 suspension flags (AddSuspendedBridgeStructures runs when non-zero)
    std::vector<tBridgeCablePiece> cables;   // +0x44
};

// cSC4NetworkTool::tBridge (0x28 bytes in the i386 build, vector at i386 +0xd8): one bridge the drag builds (IdentifyBridgeCells /
// CreateLandBridge). GetMajorBridge* read the last one.
struct tBridge {
    std::uint32_t networkType = 0;  // +0x00
    int startStep = 0;              // +0x04 the first dragged step of the bridge (a ramp)
    int endStep = 0;                // +0x08 the last
    int bridgeType = 0;             // +0x0c index into the network type's bridge types (GetMajorBridge)
    float elevation = 0.0f;         // +0x10 the deck height (SelectBridgeElevation; GetMajorBridgeAltitude)
    float referenceAltitude = 0.0f; // +0x14 AdjustBridgeSpan's altitude (GetMajorBridgeReferenceAltitude)
    bool landBridge = false;        // +0x18 IsMajorBridgeLandBridge
    std::vector<tBridgePiece> pieces;   // +0x1c
};

// One entry of the vector at +0x1c0 (CheckForReservedTiles walks it with a stride of 0x14).
struct tReservedCell {
    std::uint32_t x = 0;        // +0x00
    std::uint32_t z = 0;        // +0x04
    std::uint32_t compact = 0;  // +0x08 the edges to draw (cSC4TileNeighborhoodCompact, DoAdditionalDraws)
    std::uint32_t network = 0;  // +0x0c (network type passed to CheckForReservedTiles(x, z, type))
    std::uint8_t oneWayBits = 0;   // +0x10 merged into the cell's one-way byte under
    std::uint8_t oneWayMask = 0;   // +0x11 this mask
    std::uint8_t unknown12[2] = {};
};

// cISC4NetworkTool::NeighborConnectionInfo, copied out of the first element of the vector at +0x1f8
// (GetPossibleNeighborConnection @ 0x10018800a). The element has an 8-byte header the copy skips.
struct NeighborConnectionInfo {
    std::uint32_t x = 0;         // +0x0
    std::uint32_t z = 0;         // +0x4
    std::uint32_t unknown8 = 0;  // +0x8
    std::uint8_t unknownC = 0;   // +0xc
};
struct tNeighborConnection {
    std::uint32_t unknown0 = 0;  // +0x0
    std::uint32_t unknown4 = 0;  // +0x4
    NeighborConnectionInfo info; // +0x8..+0x14
};

// cSC4NetworkTool::tSolvedCell (12 bytes, the vector at +0x110): one tile the solver produced. The underground
// tool fills it while it propagates the drag (PropagateFromCell adds the neighbours of a solved cell); the
// insertion pass and the smoothing pass consume it.
class cSC4NetworkOccupant;
class cSC4UndergroundNetworkTool;
class cSC4PowerLineTool;

// tStepBound::sbPenDirIsX (Windows 00b464f0): the last drag's pen direction, true when it runs along z.
inline bool g_penDirIsX = false;

struct tSolvedCell {
    std::uint32_t pieceType = 0;              // +0x00 (cISC4NetworkOccupant vtable +0xb8 at creation time)
    std::uint8_t rotationFlip = 0;            // +0x04 (the same call's +0xd0)
    std::uint8_t unknown05[3] = {};           // +0x05
    std::uint32_t cellKey = 0;                // +0x08 x | z << 16
};
static_assert(sizeof(tSolvedCell) == 0x0c, "tSolvedCell stride");

// cSC4NetworkTool::tImmovablePortion (0x10 bytes, argument of ApplyPlaneConstraintToRegularCells): the vertical
// range one drag segment pins. Only its size is used by the underground tool's empty override.
struct tImmovablePortion {
    std::int32_t x = 0;            // +0x0
    std::int32_t step = 0;         // +0x4
    float valueA = 0.0f;           // +0x8
    float valueB = 0.0f;           // +0xc
};
static_assert(sizeof(tImmovablePortion) == 0x10, "tImmovablePortion stride");

// cSC4NetworkTool::tTunnel (16 bytes, the vector at i386 +0xe4): one tunnel IdentifyTunnelCells found. The two heights
// are the portal steps' edge means (FindTunnelEnd), the steps index the dragged steps (+0xa0).
struct tTunnel {
    float startHeight = 0.0f;      // +0x0 the mean height of the start portal step's edge
    float endHeight = 0.0f;        // +0x4 the mean height of the end portal step's far edge
    std::int32_t startStep = 0;    // +0x8
    std::int32_t endStep = -1;     // +0xc (-1 until FindTunnelEnd finds one)
};
static_assert(sizeof(tTunnel) == 0x10, "tTunnel stride");

// port (mod "roadtunnels"): the two entrances of a solved tunnel drag (cell keys x | z << 16), their heights and the price.
struct tTunnelQuote {
    std::uint32_t start = 0, end = 0;
    float startHeight = 0.0f, endHeight = 0.0f;
    int cost = 0;
    bool operator==(const tTunnelQuote&) const = default;
};

// port (mod "roadtunnels"): why a drag for a tunnel is refused.
constexpr int kFailTunnelShort = static_cast<int>(0xf0000101), kFailTunnelBent = static_cast<int>(0xf0000102),
              kFailTunnelShore = static_cast<int>(0xf0000103), kFailTunnelBlocked = static_cast<int>(0xf0000104),
              kFailTunnelHeights = static_cast<int>(0xf0000105), kFailTunnelEdge = static_cast<int>(0xf0000106);

constexpr std::uint8_t kCellMarkTrafficCircle = 1, kCellMarkTurningLane = 2;   // port: cSC4NetworkCellInfo::marks, one bit for each road mark

// The two bounds of one tile corner's allowed height (a std::pair<float, float> in the original).
struct tVertexHeightRange {
    float low = 0.0f;              // +0x0
    float high = 0.0f;             // +0x4
};

// cSC4NetworkCellInfo: the per-cell cache the solving pipeline keeps in the world cache at +0x30. The class
// itself (GetCellInfo 0x1001b4bc0, RecomputeEdgesFromAllTypes 0x10079d6e2, ...) is unrecovered, so the tool
// asks the host for the record. The layout below is the original's byte for byte (0xc4 bytes; read from
// CreateCellInfosForCurrentPlacementTiles 0x1001a78ee and InsertRangeConstraintsForCell 0x1001a7616).
struct cSC4NetworkCellInfo {
    std::uint32_t x = 0;                     // +0x00 (SC4Point<u32>)
    std::uint32_t z = 0;                     // +0x04
    std::uint32_t networkFlags = 0;          // +0x08 OccupantExists tests it against its mask
    std::int32_t unknown0c = 0;              // +0x0c
    // +0x10: the counted network occupant of the tile (cRZAutoRefCount<cISC4NetworkOccupant> in the
    // original). InsertNetworkSpecificConstraintsForCell reads the piece id through it; AddCellPreview
    // takes and drops a reference.
    cSC4NetworkOccupant* occupant = nullptr;
    std::uint8_t status = 0;                 // +0x18 1 = the record was (re)solved for the current drag
    std::uint8_t marks = 0;                  // +0x19 port: the old piece's road marks (kCellMark...), noted beside the
                                             // one-way directions before that piece leaves; a spare byte of the original's
    std::uint8_t unknown1a[2] = {};          // +0x1a
    std::int32_t stepIndex = 0;              // +0x1c the drag step (+0xa0 vector) that produced the cell
    // +0x20 + type*4: the packed cSC4TileNeighborhoodCompact of this cell for that network type. OccupantExists
    // returns it as its out value (0x10018fe2e) and IsSimpleDiagonalNetwork classifies its edges (0x10018b0a0).
    std::uint32_t tileNeighborhoods[13] = {};
    std::uint32_t compact54 = 0;             // +0x54 another cSC4TileNeighborhoodCompact
    std::uint8_t unknown58 = 0;              // +0x58 the one-way directions: two bits per edge (AssignEdgeMajorTypes,
                                             // ResolveOneWayConflicts; the occupant's 0x4835c6aa property)
    bool hasOccupant = false;                // +0x59
    std::uint8_t unknown5a = 0;              // +0x5a
    // +0x5b: set when the cell belongs to a step whose direction is not 0 (CreateCellInfosForCurrentPlacementTiles).
    // InsertRangeConstraintsForCell / InsertNetworkSpecificConstraintsForCell treat it as "height is fixed".
    bool solvedOrImmovable = false;
    std::uint8_t occupantId = 0;             // +0x5c the occupant manager handle, only the low byte is kept
    bool shortStep = false;                  // +0x5d the step direction was 3 (a short/stepped step)
    bool buildable = false;                  // +0x5e (IsTerrainOK)
    bool pieceFromSolvedList = false;        // +0x5f read the piece id from the solved-cell vector, not the occupant
    float vertexHeights[4] = {};             // +0x60
    tVertexHeightRange range70[4] = {};      // +0x70 the range the constraints allow this corner
    tVertexHeightRange preferred90[4] = {};  // +0x90 the preferred range
    std::int32_t vertexBaseHeights[4] = {};  // +0xb0 + i*4, the vertex ids the terrain query takes
    std::int32_t solvedCellIndex = -1;       // +0xc0 index into solvedCellList_ (piece id / smoothing seed); the ctor
                                             // 0x10079d6ac sets -1, the occupant, the neighbourhoods and +0x58 to 0

    // @ 0x10079d6e2: the all-types neighbourhood (+0x54) is the union of the per-type ones.
    void RecomputeEdgesFromAllTypes() {
        std::uint32_t all = 0;
        for (std::uint32_t compact : tileNeighborhoods) all |= compact;
        compact54 = all;
    }
};
static_assert(offsetof(cSC4NetworkCellInfo, occupant) == 0x10, "cell info offsets");
static_assert(offsetof(cSC4NetworkCellInfo, tileNeighborhoods) == 0x20, "cell info offsets");
static_assert(offsetof(cSC4NetworkCellInfo, vertexHeights) == 0x60, "cell info offsets");
static_assert(offsetof(cSC4NetworkCellInfo, vertexBaseHeights) == 0xb0, "cell info offsets");
static_assert(offsetof(cSC4NetworkCellInfo, solvedCellIndex) == 0xc0, "cell info offsets");
static_assert(sizeof(cSC4NetworkCellInfo) == 0xc8, "cell info size (GetAllCells copies 200 bytes)");

class INetworkPreview;
class INetworkWorldCache;
class INetworkConstraintSatisfier;
class INetworkTypeInfo;

// The preview layer the tool draws its cells into (cSC4NetworkPreview, 19 functions at 0x100718d8c.., not
// recovered). One method per original call; `Release` is the COM-style counted release ([2] +0x10).
class INetworkPreview {
public:
    virtual ~INetworkPreview() = default;
    virtual std::uint32_t AddRef() = 0;                                                       // [1] +0x08
    virtual std::uint32_t Release() = 0;                                                      // [2] +0x10
    virtual void Init() = 0;                                                                  // 0x100718d8c
    virtual void Shutdown() = 0;                                                              // 0x1007190b8
    virtual void Clear() = 0;                                                                 // 0x1007195bc
    virtual void Erase(const SC4PointU& cell) = 0;                                            // 0x100719538
    // 0x1007190ea: (cell, color 0x80ff0000, heights = null, elevation, lit)
    virtual void AddUntexturedSelection(const SC4PointU& cell, std::uint32_t color, const float* heights,
                                        float elevation, bool lit) = 0;
    virtual void AdjustCellHeights(const SC4PointU& cell, const float* heights, bool lit) = 0; // 0x100719612
};

// cSC4NetworkWorldCache (member at +0x30, 0x50 bytes; ctor 0x10079d6fe, dtor 0x10079d76a, not recovered).
class INetworkWorldCache {
public:
    virtual ~INetworkWorldCache() = default;
    virtual void Clear() = 0;                                 // 0x10079d868 (Reset)
    virtual cSC4NetworkCellInfo* GetCell(std::uint32_t cellKey) = 0;  // 0x10079d774
    // 0x10079ddbe: the whole cache as a flat copy (cSC4UndergroundNetworkTool::StartPlacing walks it).
    virtual void GetAllCells(std::vector<cSC4NetworkCellInfo>& out) = 0;
    // 0x10079d7a4: the record for cellKey, created (and stored) when it does not exist yet. The pointer stays
    // valid until Clear (the underground tool keeps several of them across a loop).
    virtual cSC4NetworkCellInfo* CreateCell(std::uint32_t cellKey) = 0;
};

// cSC4VertexHtConstraintSatisfier (members at +0x228 / +0x328, 0x100 bytes each, not recovered). The
// underground tool drives one of them as it walks the drag: the methods below are the ones it calls, in the
// original's own order of appearance.
class INetworkConstraintSatisfier {
public:
    virtual ~INetworkConstraintSatisfier() = default;
    // 0x1001bc9c2: put the vertex into the solve set with an initial height.
    virtual void AddVertexToSolve(int vertexId, float height) = 0;
    // 0x1001bd0ea: the height the solver settled on; false when the vertex is not in the system.
    virtual bool GetHeight(int vertexId, float& out) = 0;
    // 0x1001bd6b2 / 0x1001bd7c2 / 0x1001bd78a / 0x1001bd67c / 0x1001bd178: the constraints of one vertex.
    virtual void InsertRangeConstraint(int vertexId, float low, float high) = 0;
    virtual void InsertPreferredRangeConstraint(int vertexId, float low, float high) = 0;
    virtual void InsertPreferredValueConstraint(int vertexId, float value) = 0;
    virtual void InsertFixedVertex(int vertexId, float height) = 0;
    virtual void InsertEqualityConstraint(std::uint32_t vertexA, std::uint32_t vertexB) = 0;
    // The rest of the class as the base tool's height solve (SmoothenNetwork, CanTilesBeSupportedOnTerrain,
    // UpdateTerrainHeights) drives it. The defaults stand for a satisfier without a solver: nothing is kept and
    // every solve succeeds with no solved vertex.
    virtual bool Init(float /*initialHeightLow*/, float /*initialHeightHigh*/) { return false; }   // 0x1001bd156
    virtual bool Shutdown() { return true; }                                                      // 0x1001bcc74
    virtual bool Solve() { return true; }                                                         // 0x1001bdebe
    virtual bool IsInToSolveSet(int /*vertexId*/) { return false; }                               // i386 0x0067b564
    virtual void InsertSlopeConstraint(int /*vertexA*/, int /*vertexB*/, float /*maxSlope*/) {}   // 0x1001bd80a
    virtual void InsertSmoothnessConstraint(int /*vertexA*/, int /*vertexB*/, int /*vertexC*/, float /*limit*/) {}   // 0x1001bd8fc
    virtual void RewindSolvedVertexList() {}                                                      // 0x1001bdeac
    virtual bool GetNextSolvedVertexAndItsHeight(int& /*vertexId*/, float& /*height*/) { return false; }   // 0x1001bd11c
};

// The five floats LoadPlacementParams (i386 0x00152598) derives at the end from the placement block and keeps at
// sNetworkTypeInfo +0x100..+0x110 (i386 record). The record's constructor (0x00156958) sets the defaults below.
struct cSC4NetworkSlopeLimits {
    float maxSlope = 10.0f;               // +0x100 tan(params +0x00) * 16: |hA - hB| along a straight edge
    float maxSlopeDiagonal = 7.0710678f;  // +0x104 the same * 0.70710677 (a diagonal edge)
    float maxSmoothness = 10.0f;          // +0x108 tan(params +0x08) * 16: |hA - 2 hB + hC| along a straight run
    float maxSmoothnessDiagonal = 7.0710678f;   // +0x10c the same * 0.70710677
    float unknown110 = 20.0f;             // +0x110 tan(params +0x04) * 16 (no reader in the height solve)
};
// The tail of LoadPlacementParams: the slope and smoothness limits from the placement block's three angles.
void LoadNetworkSlopeLimits(const cSC4NetworkPlacementParams& params, cSC4NetworkSlopeLimits& limits);

// One cSC4NetworkTypeInfo record (&sNetworkTypeInfo + networkType * 0x180, @ 0x100b23190; the record is
// filled at start-up by ReloadNetworkTypeInfo 0x100186f9c from the network ini, which is not recovered).
class INetworkTypeInfo {
public:
    virtual ~INetworkTypeInfo() = default;
    virtual std::uint32_t ViewInputControlId() const = 0;            // +0x08 (ViewInputControlId)
    virtual std::uint32_t ToolViewId() const = 0;                    // +0x10 (GetToolViewId)
    virtual std::uint32_t CursorId() const = 0;                      // +0x14 (CursorId)
    virtual std::uint32_t DirectionalCursorBase() const = 0;         // +0x18 (DirectionalCursorBase)
    virtual std::uint32_t DefaultExemplarId() const = 0;             // +0x0c (GetOccupantExemplar default)
    virtual int PenWidthX() const = 0;                               // +0x1c (DAT_100b231ac)
    virtual int PenWidthZ() const = 0;                               // +0x20 (DAT_100b231b0)
    virtual std::uint32_t CostPerCell() const { return PlacementParams().unknownA8[5]; }   // i386 sNetworkTypeInfo +0xdc = params +0x8c
    virtual const std::vector<cSC4NetworkBridgeTypeInfo>& BridgeTypes() const = 0;  // +0x40
    virtual const cSC4NetworkPlacementParams& PlacementParams() const = 0;          // +0x80
    // The unordered_map<uint32, cSC4NetworkSupportStructInfo> at +0x58: the value pointer, or null.
    virtual const cSC4NetworkSupportStructInfo* FindSupportStructure(std::uint32_t id) const = 0;
    virtual std::uint32_t PlacementExemplarId() const = 0;           // kNetworkPlacementExemplarIDs[type]
    // sNetworkTypeInfo +0x100..+0x110 (i386): the limits the height solve gives its slope and smoothness constraints.
    virtual const cSC4NetworkSlopeLimits& SlopeLimits() const { static const cSC4NetworkSlopeLimits defaults; return defaults; }
};

// Every engine global / unrecovered neighbour the recovered functions reach. One method per original call, with
// the vtable slot or address in the comment; scripts/tests/sc4_networktool_test.cpp supplies a fake.
class INetworkToolHost {
public:
    virtual ~INetworkToolHost() = default;
    // SL::spSC4 slot +0x218: register the static shutdown callback (StaticInit 0x100186d04).
    virtual void RegisterShutdownCallback(bool (*fn)(void*), void* user) = 0;
    // SL::spTerrain: counted acquire (Init 0x100187752 / Shutdown 0x100187ce8 release it again).
    virtual cIGZUnknown* AcquireTerrain() = 0;
    // SL::spTerrain slot +0x30: one cell's edge length in metres (Init -> +0x4a4).
    virtual float TerrainCellSize() = 0;
    // SL::spTerrain i386 vslot 0x34: the terrain height at a vertex id (the cell info's vertex ids, +0xb0).
    virtual float TerrainVertexHeight(std::int32_t /*vertex*/) { return 0.0f; }
    // The terrain calls of the height solve (i386 vslots of cSTETerrain): 0x24 GetVertIndex(x, z), 0x60
    // MaxAllowedHeight, 0xc4 SetAltitude(vertex, height), 0x15c / 0x160 Begin / EndLongTerrainOperation and 0x114
    // RedisplayTerrain(true, true, rect, flags) over an inclusive vertex rectangle.
    virtual std::int32_t TerrainVertexIndex(std::int32_t /*x*/, std::int32_t /*z*/) { return -1; }
    virtual float TerrainMaxAllowedHeight() { return 0.0f; }
    virtual void SetTerrainVertexHeight(std::int32_t /*vertex*/, float /*height*/) {}
    virtual void BeginLongTerrainOperation() {}
    virtual void RedisplayTerrain(std::int32_t /*minX*/, std::int32_t /*minZ*/, std::int32_t /*maxX*/, std::int32_t /*maxZ*/,
                                  std::uint32_t /*flags*/) {}
    virtual void EndLongTerrainOperation() {}
    // The lot manager (the tool's +0x4c member, i386 vslot 0x68): GetLotVertexAltitudeAdjustmentRange(x, z, min, max).
    // Without lots both bounds are FLT_MAX, as the zone developer answers for a vertex no lot touches.
    virtual void LotVertexAltitudeAdjustmentRange(std::int32_t /*x*/, std::int32_t /*z*/, float& minAltitude, float& maxAltitude) {
        minAltitude = 3.4028235e38f;
        maxAltitude = 3.4028235e38f;
    }
    // SL::spLotManager vslot 0x14 GetLot(x, z, false) and the lot's bounding cell rectangle {minX, minZ, maxX, maxZ};
    // false when no lot covers the cell.
    virtual bool LotBoundingRectAt(std::uint32_t /*x*/, std::uint32_t /*z*/, std::int32_t (&/*rect*/)[4]) { return false; }
    // SL::spTerrain slot +0x110 (i386 vslot 0x88 = cSTETerrain::CellHasWater): IsTerrainOK reads it as "the cell has
    // water" (true = water). The name is the first port's.
    virtual bool TerrainAllowsNetwork(std::uint32_t x, std::uint32_t z) = 0;
    // SL::spCity slots +0x2e8 / +0x2f0: city size in cells (Init -> +0x4ac / +0x4b0).
    virtual int CityWidth() = 0;
    virtual int CityHeight() = 0;
    // SL::spOccupantManager, counted (Init -> +0x88).
    virtual cIGZUnknown* AcquireOccupantManager() = 0;
    // SL::spRenderer slots +0x100 / +0x108: preview layer 0xa / priority 1000 (Init / Shutdown).
    virtual void AddRenderLayer(INetworkPreview* layer, std::uint32_t layerId, std::int32_t priority) = 0;
    virtual void RemoveRenderLayer(INetworkPreview* layer) = 0;
    // SL::spRenderer vslot 0x28 GetDrawContext -> +0x14: the draw context's zoom (Init -> +0x1d8, i386 +0xfc; Windows
    // 0x006269c0). The preview pieces' textures (zoom + piece) and the pre-built pieces' models are chosen by it.
    virtual std::uint32_t RendererZoom() = 0;
    // SL::spMS2 slots +0x28 / +0x30 (target is the +8 sub-object, message id 0xa6b79602).
    virtual void RegisterMessage(cIGZMessageTarget2* target, std::uint32_t messageType) = 0;
    virtual void UnregisterMessage(cIGZMessageTarget2* target, std::uint32_t messageType) = 0;
    // cSC4NetworkPreview: a new preview (ctor 0x100718d8c), returned with one reference.
    virtual INetworkPreview* CreatePreview() = 0;
    // cSC4NetworkWorldCache: the cache member at +0x30 (ctor 0x10079d6fe).
    virtual INetworkWorldCache* CreateWorldCache() = 0;
    // cSC4VertexHtConstraintSatisfier: one of the two members at +0x228 / +0x328 (ctor 0x1001bca8c).
    virtual INetworkConstraintSatisfier* CreateConstraintSatisfier() = 0;
    // The tool is going: the objects CreateWorldCache / CreateConstraintSatisfier made for it are given back (the original's
    // are inline members freed with the tool). The game's host deletes them; a test host keeps its own.
    virtual void DestroyToolObjects(INetworkWorldCache* cache, INetworkConstraintSatisfier* a, INetworkConstraintSatisfier* b) {
        (void)cache; (void)a; (void)b;
    }
    // &sNetworkTypeInfo + type * 0x180: the network type record.
    virtual const INetworkTypeInfo* NetworkTypeInfo(std::uint32_t networkType) = 0;
    // SL::spRM slot +0x18: the network tuning exemplar's property value (GetOccupantExemplar).
    virtual cIGZUnknown* GetTuningProperty(std::uint32_t type, std::uint32_t group, std::uint32_t instance,
                                           std::uint32_t propertyId) = 0;
    // SC4LoadString(group, instance, out): the localized failure reason.
    virtual bool LoadString(std::uint32_t group, std::uint32_t instance, cIGZString& out) = 0;
    // The network occupant of a cell (occupant manager vslot 0x84 with the tool's network filter, QI 0xa821ef94), one
    // reference, or null.
    virtual cSC4NetworkOccupant* NetworkOccupantAt(std::uint32_t /*x*/, std::uint32_t /*z*/, std::uint32_t /*typeMask*/) { return nullptr; }
    // The same query through cSC4PlacedNetworkOccupantFilter(the tool's network filter): only a placed piece (IsPlaced) counts.
    virtual cSC4NetworkOccupant* PlacedNetworkOccupantAt(std::uint32_t /*x*/, std::uint32_t /*z*/, std::uint32_t /*typeMask*/) { return nullptr; }
    // port (mod "realistic"): the cell is on a one-way ring that counts as a roundabout (cSC4TrafficSimulator::Roundabout).
    virtual bool OnRoundabout(std::uint32_t /*x*/, std::uint32_t /*z*/) { return false; }
    // port: a traffic circle came or went on the cell (cSC4TrafficSimulator::SetTrafficCircle).
    virtual void TrafficCircleToggled(std::uint32_t /*x*/, std::uint32_t /*z*/, bool /*circle*/) {}
    // SL::spSurfaceWater vslot 0x28: the water surface height at a terrain vertex (or below every height when dry).
    virtual float WaterSurfaceAtVertex(std::int32_t /*x*/, std::int32_t /*z*/) { return -3.4e38f; }
    // sNetworkTypeInfo[type] +0: 1 = simple edge subtypes, 2 = complex ones, 0 = none.
    virtual int NetworkTypeKind(std::uint32_t /*type*/) { return 0; }
    // CheckForReservedTiles(x, z, type) (Windows 0x006392f0): a landfill or an immovable piece of another kind holds the cell.
    virtual bool CellReserved(std::uint32_t /*x*/, std::uint32_t /*z*/, std::uint32_t /*type*/) { return false; }
    // Occupant manager vslot 0x50 (InsertOccupant(occupant, data)): the manager's handle, kept in one byte by the caller.
    virtual int InsertNetworkOccupant(cSC4NetworkOccupant* /*occupant*/, std::uint32_t /*data*/) { return 0; }
    // ClearNetworkOccsFromCell: remove the network occupants of the cell (and demolish a power pole standing on it).
    virtual void ClearCellForNetwork(std::uint32_t /*x*/, std::uint32_t /*z*/, std::uint32_t /*typeMask*/, std::uint32_t /*networkType*/) {}
    // SL::spRM vslot 0xc with {0x6534284a, the type's exemplar group, piece} (iid 0xa52160f5): a pre-built model piece.
    virtual bool HasPrebuiltModelExemplar(std::uint32_t /*type*/, std::uint32_t /*piece*/) { return false; }
    virtual int CurrentViewLevel() { return 1; }                      // SL::spView3D vslot 0x58
    // SL::spNeighborsSim for the neighbour-city connections of a drag (AttemptNeighborConnections /
    // PlaceNeighborConnections); x / z are the connection cells just outside the city (-1 or the city size).
    virtual bool HasNeighborsSimulator() { return false; }
    virtual const void* NeighborCityAcross(int /*x*/, int /*z*/) { return nullptr; }            // vslot 0x30 FindCityOnOtherSideOfConnection
    virtual bool NeighborConnectionAt(std::uint32_t /*type*/, int /*x*/, int /*z*/) { return false; }   // vslot 0x2c FindConnection != null
    virtual void CreateNeighborConnection(std::uint32_t /*type*/, int /*x*/, int /*z*/, bool /*flag*/) {}  // vslot 0x18
    virtual void DeleteNeighborConnection(std::uint32_t /*type*/, int /*x*/, int /*z*/) {}             // vslot 0x1c
    // cIGZLanguageManager GetLanguageUtility(0) -> GetLanguageRoadDrivingSide: true = right-hand traffic.
    virtual bool RoadDrivingSideRight() { return true; }
    // SL::NetworkManager() vslot 0x34 MapPreviewTexture: a preview texture instance (the tool's zoom + the piece) through the
    // network ini's "Texture remapping" table; the rotation byte may change with it.
    virtual std::uint32_t PreviewTexture(std::uint32_t texture, std::uint8_t& rotation) { (void)rotation; return texture; }
    // cSC4NetworkRoutines::ComputeDemolitionRegionForPlacementCells + spDemolition vslot 0x18 (DemolishRegion with
    // cSC4DemolishByNetworksOccupantFilter): price (commit false) or demolish (true) what stands on the cells; false when
    // the region may not be cleared.
    // ComputeDemolitionRegionForPlacementCells (i386 0x0061F7C0) + spDemolition DemolishRegion: the lots under the candidate
    // cells; `layerMask` is the tool's OR filter mask (a lot cell holding a network occupant of the layer stays out).
    virtual bool DemolishForNetwork(bool /*commit*/, const std::vector<SC4PointU>& /*cells*/, std::uint32_t /*layerMask*/, std::int64_t& cost) { cost = 0; return true; }
    // The same query with the occupants it would demolish (the demolition's occupant set; one reference each), for the
    // highlight of what a dragged network takes away (cSC4NetworkRoutines::UpdateHighlights).
    virtual bool DemolishForNetworkOccupants(const std::vector<SC4PointU>& cells, std::uint32_t layerMask, std::int64_t& cost,
                                             std::vector<cISC4Occupant*>& demolished) {
        demolished.clear();
        return DemolishForNetwork(false, cells, layerMask, cost);
    }
    // DestroyOccupantsAndResolve's outside calls (network-tools.md §10): the synchronous 0xaa7a014d send (message server
    // slot 3; void1 and IGZUnknown = the occupant), occupant manager RemoveOccupant(o, false, 0) (slot 21), the network
    // manager's GetAllIntersectionPieces (slot 12; one reference each) and a tunnel portal's other end (QI 0x8a4bd52b,
    // GetOtherEndOccupant; one reference).
    virtual void SendOccupantDemolished(cSC4NetworkOccupant* /*occupant*/) {}
    virtual bool RemoveNetworkOccupant(cSC4NetworkOccupant* /*occupant*/) { return false; }
    virtual void GetIntersectionPieces(cSC4NetworkOccupant* /*occupant*/, std::vector<cSC4NetworkOccupant*>& /*out*/) {}
    // QueryUserForPotentialIntersections (i386 0x0012b18c): SL::NetworkManager() vslot 0x14 GetNetworkTool(type, true) with one
    // reference (the caller Inits it, vslot 0xc, and shuts it down, 0x10, before it releases it); the city budget's total funds
    // (spCity vslot 0xd0, budget vslot 0x18) and its withdrawal (vslot 0x20 (amount, 0)); the terrain's GetAltitude(x, z)
    // (the tool's +0x44, vslot 0x30); the named visual effect (spEffectsManager vslot 0x18, one reference) placed (vslot 0x1c)
    // and started (vslot 0xc, 0) at `position` turned by `rotation` quarter turns (mirrored when `flip`), then stopped (vslot
    // 0x10, 0) and released; nSC4UI::GenericConfirmationDialog(empty title, text, null, null); spSS vslot 0x28 (1, sound, 0, 0, 0).
    virtual cSC4NetworkTool* AcquireNetworkTool(std::uint32_t /*type*/) { return nullptr; }
    virtual std::int64_t TotalFunds() { return 0; }
    virtual void WithdrawFunds(std::int64_t /*amount*/) {}
    virtual float TerrainAltitude(float /*x*/, float /*z*/) { return 0.0f; }
    virtual cIGZUnknown* StartEffect(const std::string& /*name*/, const float (&/*position*/)[3], std::uint8_t /*rotation*/, bool /*flip*/) { return nullptr; }
    virtual void StopEffect(cIGZUnknown* /*effect*/) {}
    virtual bool ConfirmationDialog(const cIGZString& /*text*/) { return false; }
    virtual void PlayUISound(std::uint32_t /*sound*/) {}
    virtual cSC4NetworkOccupant* TunnelOtherEnd(cSC4NetworkOccupant* /*portal*/) { return nullptr; }
    // port (mod "roadtunnels"): the mod is on, and the zone of a cell (0: none).
    virtual bool TunnelsAnywhere() { return false; }
    virtual int ZoneTypeAt(std::uint32_t /*x*/, std::uint32_t /*z*/) { return 0; }
    // The bridge solve's terrain and occupant queries (i386 the tool's terrain +0x44 and occupant manager +0x48):
    // terrain vslot 0x48 GetMaxSurfaceLevel (the highest corner of land or water), vslot 0x44 GetCellCornerAltitudes (the land
    // corners), and occupant manager vslot 0xa4 GetOccupantsByStandardCityCells over a cell rectangle with the tool's
    // cSC4NetworkORFilter (true when a network piece of `typeMask` stands in it).
    virtual float CellMaxSurfaceLevel(std::uint32_t /*x*/, std::uint32_t /*z*/) { return 0.0f; }
    virtual void CellCornerAltitudes(std::uint32_t /*x*/, std::uint32_t /*z*/, float out[4]) { out[0] = out[1] = out[2] = out[3] = 0.0f; }
    // SL::spTerrain vslot 0x7c: the water surface at a world point (the terrain height where there is no water).
    virtual float WaterLevelAt(float /*x*/, float /*z*/) { return 0.0f; }
    virtual bool NetworkOccupantInRect(int /*x0*/, int /*z0*/, int /*x1*/, int /*z1*/, std::uint32_t /*typeMask*/) { return false; }
    // CreateLandBridge: the same query without a filter (true when any occupant stands in the rectangle).
    virtual bool OccupantInRect(int /*x0*/, int /*z0*/, int /*x1*/, int /*z1*/) { return false; }
    // ClearCellPreviews: SL::spOccupantManager vslot 0x54 RemoveOccupant(preview, true, 0).
    virtual void RemovePreviewOccupant(cSC4NetworkOccupant* /*occupant*/) {}
    // InsertTunnelPiece's terrain cut (SL::spTerrain i386 vslots 0xc4 SetAltitude(vertex, height), 0x15c
    // StartAccumulatingTextureUpdates, 0x114 RedisplayTerrain(true, true, rect, 6), 0x160 StopAccumulatingTextureUpdates).
    // The rect is inclusive vertex bounds {x0, z0, x1, z1}.
    virtual void StartTerrainTextureUpdates() {}
    virtual void RedisplayTerrain(std::int32_t /*x0*/, std::int32_t /*z0*/, std::int32_t /*x1*/, std::int32_t /*z1*/) {}
    virtual void StopTerrainTextureUpdates() {}
    // SC4GetResourceAsFile(key, &file, false): a database record read as a file (ReloadRules reads the rule ini files this way),
    // one reference, or null.
    virtual cIGZFile* OpenResourceFile(const cGZPersistResourceKey& /*key*/) { return nullptr; }
};

void SetNetworkToolHost(INetworkToolHost* host);
INetworkToolHost* GetNetworkToolHost();

// cISC4NetworkTool: the tool's interface (the binary's primary vtable, 83 slots at 0x100a7a918).
// Only the virtuals this slice recovers are declared, always in the original relative order; the slot numbers in
// the comments are the original vtable offsets (0x000 = slot 0). Because the unrecovered slots are omitted the
// ported interface's own vtable is shorter than the binary's, so it is NOT layout-compatible with the game — it
// exists to keep the recovered methods and their original order documented. [0]/[1]/[2] (QueryInterface /
// AddRef / Release) come from cIGZUnknown, [51]/[52] are the destructors (declared at the end of the interface
// in the binary; here they sit first because the remaining slots are missing).
class cISC4NetworkTool : public cIGZUnknown {
public:
    virtual ~cISC4NetworkTool() = default;

    virtual bool Init() = 0;                                                               // [3] 0x018
    virtual bool Shutdown() = 0;                                                           // [4] 0x020
    virtual void Reset() = 0;                                                              // [5] 0x028
    virtual bool GetUITool(cISC4NetworkToolUI** out) = 0;                                  // [6] 0x030
    // [7] 0x038 PlaceNetworkOccupants .. [8] 0x040 PlaceNetworkOccupantById — not recovered.
    virtual bool OccupantExists(int x, int z, std::uint32_t typeMask, std::uint32_t& occupantId) = 0;  // [9] 0x048
    virtual void UpdateOnZoneChange(SC4RectU rect, std::uint32_t network) = 0;              // [10] 0x050
    virtual void ForceReload() = 0;                                                        // [11] 0x058
    virtual void SetTraceFinal(bool final) = 0;                                            // [12] 0x060
    virtual void ClearFailureReason() = 0;                                                 // [13] 0x068
    virtual bool GetFailureState() = 0;                                                    // [14] 0x070
    virtual void GetFailureReasonString(cIGZString& out) = 0;                              // [15] 0x078
    virtual void ClearCellPreviews() = 0;                                                  // [16] 0x080
    virtual void ClearOccupantHighlights() = 0;                                            // [17] 0x088
    // [18] 0x090: the drag from `start` to `end` as cells and steps; `end` moves to the end of the allowed part.
    virtual bool DrawNetworkLine(SC4PointU& start, SC4PointU& end, bool allowDiagonals, std::uint32_t networkType) = 0;
    // [19] 0x098: solve every anchor segment (and place it when `place`).
    virtual void PlaceAllSegments(bool place, bool allowDiagonals, bool connectNeighbor, std::uint32_t networkType) = 0;
    virtual int GetCostOfSolution() = 0;                                                   // [20] 0x0a0
    virtual void EnablePreviewUpdate(bool enabled) = 0;                                    // [21] 0x0a8
    virtual void SetAnchorPoints(const std::vector<SC4PointU>& anchors) = 0;               // [22] 0x0b0
    virtual void GetDraggedCells(std::vector<SC4PointU>& out) = 0;                         // [23] 0x0b8
    virtual void SetValidStepCount(int count) = 0;                                         // [24] 0x0c0
    virtual int GetValidStepCount() = 0;                                                   // [25] 0x0c8
    virtual int GetStraightStepCount() = 0;                                                // [26] 0x0d0
    virtual int GetTotalStepCount() = 0;                                                   // [27] 0x0d8
    virtual bool IsRegularStep(int step) = 0;                                              // [28] 0x0e0
    virtual void GetLastValidPoint(SC4PointU& out) = 0;                                    // [29] 0x0e8
    virtual bool GetPossibleBridges(std::vector<int>& out) = 0;                            // [30] 0x0f0
    virtual int GetPreferredBridge() = 0;                                                  // [31] 0x0f8
    virtual void SetPreferredBridge(int bridge) = 0;                                       // [32] 0x100
    virtual float GetBridgeAltitudeOverride() = 0;                                         // [33] 0x108
    virtual void SetBridgeAltitudeOverride(float altitude) = 0;                            // [34] 0x110
    virtual void GetBridgeName(cIGZString& out, int bridge) = 0;                           // [35] 0x118
    virtual int GetMajorBridge() = 0;                                                      // [36] 0x120
    virtual bool GetMajorBridgeAltitude(float& out) = 0;                                   // [37] 0x128
    virtual bool GetMajorBridgeReferenceAltitude(float& out) = 0;                          // [38] 0x130
    virtual bool IsMajorBridgeLandBridge() = 0;                                            // [39] 0x138
    virtual bool GetBridgeBitmapKey(int bridge, std::uint32_t& keyA, std::uint32_t& keyB) = 0;  // [40] 0x140
    virtual bool GetPossibleNeighborConnection(NeighborConnectionInfo& out) = 0;            // [41] 0x148
    virtual std::uint32_t ViewInputControlId() = 0;                                        // [42] 0x150
    virtual std::uint32_t CursorId() = 0;                                                  // [43] 0x158
    virtual std::uint32_t DirectionalCursorBase() = 0;                                     // [44] 0x160
    virtual void PenWidth(int& widthX, int& widthZ) = 0;                                   // [45] 0x168
    virtual bool StopPickAtWater() = 0;                                                    // [46] 0x170
    virtual std::uint32_t GetToolViewId() = 0;                                             // [47] 0x178
    virtual void GetPlacementParams(cSC4NetworkPlacementParams& out) = 0;                  // [48] 0x180
    virtual void QueryUserForPotentialIntersections() = 0;                                 // [49] 0x188
    virtual bool HasPotentialIntersections() const { return true; }                        // port: it has something to ask about
    virtual void DezonePlaced() {}                                                         // port: the power lines' DezonePendingPoleCells
    // [50] 0x190 DestroyOccupantsAndResolve — on cSC4NetworkTool (the vector of the port's occupant class).
    // [51] / [52] 0x198 / 0x1a0 the complete / deleting destructor.
    virtual void GetFailureReasonString(std::uint32_t reason, cRZString& out) = 0;         // [54] 0x1b0
    // [55] 0x1b8 DoNetworkSpecificPlacement .. [62] 0x1f0 DestroyHilightedOccupants — not recovered.
    virtual bool AllowBridges() = 0;                                                       // [63] 0x1f8
    virtual bool AllowTunnels() = 0;                                                       // [64] 0x200
    virtual bool IsStoppedByWater() = 0;                                                   // [65] 0x208
    virtual bool ShouldAutoConnect() = 0;                                                  // [66] 0x210
    virtual bool TestForAutoConnectOccupant(int x, int z) = 0;                             // [67] 0x218
    // [68] 0x220 .. [71] 0x238 CheckForGoodTerrain — not recovered.
    virtual void StartPlacing() = 0;                                                       // [72] 0x240
    // [73] 0x248 CreateCellInfosForCurrentPlacementTiles .. [76] 0x260 GetNetworkHeightForTerrainHeight,
    // [78..80] 0x270..0x280 the constraint inserters, [82..83] the remaining placement helpers — not recovered.
    virtual void PropagateSolvedCellsForSmoothing() = 0;                                   // [77] 0x268
    virtual void ReloadNetworkSpecificInfo(std::uint32_t exemplarId) = 0;                  // [81] 0x288
    // port (mod "realistic"): Ctrl+click with a road tool. The crossing on the cell becomes a traffic circle, a traffic circle an
    // ordinary crossing again; false: refused, nothing changed.
    virtual bool ToggleTrafficCircle(const SC4PointU& /*cell*/) { return false; }
    // port (mods "roadstyles", "roadtunnels"): the next thing the road tool lays (road, with a turning lane, tunnel) and its name;
    // null: a tool without a choice.
    virtual const char* NextRoadVariant() { return nullptr; }
    virtual const char* RoadVariantName() const { return nullptr; }   // null for the ordinary road too
    // port (mod "roadtunnels"): the drag is for a tunnel; its quote as solved last (false: nothing that can be built); whether
    // the quoted pair stands now.
    virtual bool TunnelDrag() const { return false; }
    virtual bool TunnelQuote(tTunnelQuote& /*out*/) { return false; }
    virtual bool TunnelStands(const tTunnelQuote& /*quote*/) { return false; }
};

class cISCPropertyHolder;
// cSC4NetworkTypeInfo::LoadPlacementParams (i386 0x00152598): the placement block of one network type from its placement
// exemplar's properties (the caller fetches {0x6534284a, 0x084344e0, exemplar id}); missing properties keep their defaults.
void LoadNetworkPlacementParams(const cISCPropertyHolder* exemplar, cSC4NetworkPlacementParams& params);
constexpr std::uint32_t kNetworkPlacementExemplarGroup = 0x084344e0;

class cSC4NetworkTool : public cISC4NetworkTool, public cIGZMessageTarget2 {
public:
    explicit cSC4NetworkTool(std::uint32_t networkType);
    cSC4NetworkTool(const cSC4NetworkTool&) = delete;
    cSC4NetworkTool& operator=(const cSC4NetworkTool&) = delete;
    ~cSC4NetworkTool() override;

    // --- cIGZUnknown / cISC4NetworkTool ---
    bool QueryInterface(std::uint32_t iid, void** out) override;          // 0x100186cc2
    std::uint32_t AddRef() override;                                      // 0x100186c62
    std::uint32_t Release() override;                                     // 0x100186c7e
    bool Init() override;                                                 // 0x100187752
    bool GetUITool(cISC4NetworkToolUI** out) override;                    // i386 0x00122c58
    void ClearCellPreviews() override;                                    // i386 0x0012563e
    void ClearOccupantHighlights() override;                              // i386 0x0012519a
    bool DrawNetworkLine(SC4PointU& start, SC4PointU& end, bool allowDiagonals, std::uint32_t networkType) override;  // i386 0x004cdd0a
    void PlaceAllSegments(bool place, bool allowDiagonals, bool connectNeighbor, std::uint32_t networkType) override;  // i386 0x004cf1ce
    // Mac 0x0012a38a (interface slot [7], not in cISC4NetworkTool here): a straight line of this tool's network from
    // (x0,z0) to (x1,z1), as the zone developer draws its streets. With `flags`, the line's ends grow onto adjacent
    // pieces of those network types; an end next to a piece of another type is handed to `follow` afterwards.
    bool PlaceNetworkOccupants(int x0, int z0, int x1, int z1, std::uint32_t flags, cSC4NetworkTool* follow, bool place,
                               int networkType);
    // Mac i386 0x0012832c (interface slot [8]): one piece `pieceId` on the cell at the network's height over the terrain's corners,
    // inserted as placed (the lot developer's connection nodes); `usable` makes it usable and opaque at once.
    void PlaceNetworkOccupantById(int x, int z, std::uint32_t pieceId, bool usable, std::uint32_t networkType);
    int GetCostOfSolution() override;                                    // i386 0x00124dbe
    void QueryUserForPotentialIntersections() override;                   // i386 0x0012b18c
    bool HasPotentialIntersections() const override { return !unknown10_.empty(); }
    bool Shutdown() override;                                             // 0x100187ce8
    void Reset() override;                                                // 0x10018fdaa
    bool OccupantExists(int x, int z, std::uint32_t typeMask, std::uint32_t& occupantId) override;  // 0x10018fe2e
    void UpdateOnZoneChange(SC4RectU rect, std::uint32_t network) override;  // 0x100190604 (empty)
    void ForceReload() override;                                          // 0x100193650
    bool ToggleTrafficCircle(const SC4PointU& cell) override;
    const char* NextRoadVariant() override;
    const char* RoadVariantName() const override;
    void SetTraceFinal(bool final) override;                              // 0x100190618 (empty)
    void ClearFailureReason() override;                                   // 0x1002ed3e0
    bool GetFailureState() override;                                      // 0x1002ed3f0
    void GetFailureReasonString(cIGZString& out) override;                // 0x1002ed400
    void EnablePreviewUpdate(bool enabled) override;                      // 0x100193668
    void SetAnchorPoints(const std::vector<SC4PointU>& anchors) override; // 0x1002ed4ac
    void GetDraggedCells(std::vector<SC4PointU>& out) override;           // 0x100193678
    void SetValidStepCount(int count) override;                           // 0x100190628
    int GetValidStepCount() override;                                     // 0x100190638
    int GetStraightStepCount() override;                                  // 0x1001936b0
    int GetTotalStepCount() override;                                     // 0x100190650
    bool IsRegularStep(int step) override;                                // 0x1001936c8
    void GetLastValidPoint(SC4PointU& out) override;                      // 0x100190668
    bool GetPossibleBridges(std::vector<int>& out) override;              // 0x100187e88
    int GetPreferredBridge() override;                                    // 0x100187ec8
    void SetPreferredBridge(int bridge) override;                         // 0x100187ed4
    float GetBridgeAltitudeOverride() override;                           // 0x100187ee0
    void SetBridgeAltitudeOverride(float altitude) override;              // 0x100187eee
    void GetBridgeName(cIGZString& out, int bridge) override;             // 0x100187efc
    int GetMajorBridge() override;                                        // 0x100187f42
    bool GetMajorBridgeAltitude(float& out) override;                     // 0x100187f84
    bool GetMajorBridgeReferenceAltitude(float& out) override;            // 0x100187f62
    bool IsMajorBridgeLandBridge() override;                              // 0x100187fa6
    bool GetBridgeBitmapKey(int bridge, std::uint32_t& keyA, std::uint32_t& keyB) override;  // 0x100187fc8
    bool GetPossibleNeighborConnection(NeighborConnectionInfo& out) override;  // 0x10018800a
    std::uint32_t ViewInputControlId() override;                          // 0x1001906a0
    std::uint32_t CursorId() override;                                    // 0x1001906b0
    std::uint32_t DirectionalCursorBase() override;                      // 0x1001906c0
    void PenWidth(int& widthX, int& widthZ) override;                     // 0x1001906d0
    bool StopPickAtWater() override;                                      // 0x1002ed4d0 (returns true)
    std::uint32_t GetToolViewId() override;                               // 0x1002ed4d8
    void GetPlacementParams(cSC4NetworkPlacementParams& out) override;    // 0x1002ed4e8
    void GetFailureReasonString(std::uint32_t reason, cRZString& out) override;  // 0x10018fe7a
    bool AllowBridges() override;                                         // 0x1002ed6dc (returns true)
    bool AllowTunnels() override;                                         // 0x1002ed6e4 (returns true)
    bool IsStoppedByWater() override;                                     // 0x1002ed6ec (returns true)
    bool ShouldAutoConnect() override;                                    // 0x1002ed6f4 (returns false)
    bool TestForAutoConnectOccupant(int x, int z) override;               // i386 0x004cc8a2
    void StartPlacing() override;                                         // 0x1002ed6fc (empty)
    void PropagateSolvedCellsForSmoothing() override;                     // 0x1002ed708 (empty)
    void ReloadNetworkSpecificInfo(std::uint32_t exemplarId) override;    // 0x1001906fc (empty in the base tool)

    // --- cIGZMessageTarget2 ---
    bool DoMessage(cIGZMessage2* message) override;                       // 0x100188822

    // --- static state ---
    static bool StaticInit();                                             // 0x100186d04
    static bool StaticShutdown(void* user);                               // 0x100186d3e
    static void ReloadCheck();                                            // 0x10018774c (empty)
    static void ReloadRules();                                            // 0x100186d56 — partial: the tile-conflict overrides
    static int GetNetworkTypeFromFlag(std::uint32_t flag);                // 0x10018f58a
    static int GetFirstNetworkTypeFromFlags(std::uint32_t flags);         // 0x100190386
    // 0x1001c2c10: fill waterBridgeTypes/landBridgeTypes from a bridge-type list (both are cleared first).
    static void IdentifyWaterAndLandBridgeTypes(const std::vector<cSC4NetworkBridgeTypeInfo>* bridgeTypes,
                                                std::vector<int>& waterBridgeTypes,
                                                std::vector<int>& landBridgeTypes);

    // --- plain members ---
    // i386 vslot 0x130 (0x1001906f0): the network's height over a terrain height; the surface networks sit on the terrain.
    virtual float GetNetworkHeightForTerrainHeight(float terrainHeight) const { return terrainHeight; }
    void DebugDumpEdgeTypes(const cIGZString& /*dump*/) {}                // 0x10041530c (empty)
    bool IsTerrainOK(std::uint32_t x, std::uint32_t z);                   // 0x10071e4ca
    virtual bool IdentifyStartingConditions(int& steps);                  // 0x10071e47a (i386 vslot 0x110)
    // --- the placement virtuals (i386 vslots 0xdc..0x124; the derived tools override them) ---
    virtual bool DoNetworkSpecificPlacement(bool allowDiagonals, bool connectNeighbor) { (void)allowDiagonals; (void)connectNeighbor; return false; }
    virtual void InsertOccupantsForSolvedCells(std::vector<tSolvedCell>& cells, std::list<cSC4NetworkOccupant*>* out, bool preview);
    virtual bool CanTilesBeSupportedOnTerrain(std::uint32_t networkType);
    virtual void UpdateTerrainHeights(std::vector<std::uint32_t>& vertices);
    virtual int UpdateOccupantHighlights(int validSteps);
    static void UpdateHighlights(const std::vector<cISC4Occupant*>& before, const std::vector<cISC4Occupant*>& after);   // cSC4NetworkRoutines @ 0x0022f00a
    const std::vector<cISC4Occupant*>& HighlightedOccupants() const { return highlighted_; }
    void UpdatePositionChangedPreviewsForPreviousSegments();   // @ 0x00127c4c
    bool SolveMultiTypeSeparation(const SC4PointU& cell, std::uint32_t type, std::uint32_t& piece, std::uint8_t& rotation,
                                  bool& flip);   // @ 0x00145d7c
    virtual void DestroyHilightedOccupants();
    virtual void CheckForReservedTiles(int& steps, std::uint32_t networkType, bool skipDrag);
    virtual bool CheckForGoodTerrain(int& steps);
    virtual void CreateCellInfosForCurrentPlacementTiles(std::uint32_t networkType);
    // --- the solve (src/sc4/NetworkToolSolve.cpp) ---
    cSC4NetworkCellInfo* GetCellInfo(std::uint32_t key);
    cSC4NetworkCellInfo* GetCellInfo(std::uint32_t x, std::uint32_t z) { return GetCellInfo(x + (z << 16)); }
    cSC4NetworkOccupant* GetNetworkOccupant(std::uint32_t x, std::uint32_t z);
    cSC4NetworkCellInfo* ComputeAndStoreCellInfo(std::uint32_t key);
    cSC4NetworkCellInfo* CreatePlaceholderCellInfo(std::uint32_t x, std::uint32_t z, std::uint32_t networkType);
    void AssignEdgeMajorTypes(std::uint32_t networkType);
    // i386 0x004cc34e: a wide network (pen width > 1) groups the cells of each step across their shared edges.
    void AddGroupingInfo(std::uint32_t networkType);
    void DoAdditionalDraws();
    bool AssignSimpleEdgeSubtypes(cSC4NetworkCellInfo& cell, std::uint32_t type, std::unordered_set<std::uint32_t>& set, bool assign);
    bool AssignComplexEdgeSubtypes(cSC4NetworkCellInfo& cell, std::uint32_t type, std::unordered_set<std::uint32_t>& set, bool assign);
    void MarkExtendingDiagonalEdges(const cSC4NetworkCellInfo& cell, bool* extending, std::uint32_t type);
    void AssignEdgeSubtypes(std::unordered_set<std::uint32_t>& set, std::unordered_set<std::uint32_t>& removed, bool reset);
    void BuildSetOfCellsToBeSolved();
    void ExpandToSolveSetBasedOnConnectivity(std::vector<std::uint32_t>& frontier, int rings);
    void ResolveOneWayConflicts(std::uint32_t networkType);   // i386 0x004cde90 (type 10)
    bool TrafficCircleFits(const cSC4NetworkOccupant& piece, std::uint32_t x, std::uint32_t z) const;   // port (mod "realistic")
    std::uint8_t RoadVariantMark(const cSC4NetworkCellInfo& cell);                                      // port (mod "roadstyles")
    void MarkNeighborConnections();
    // i386 0x00125a22 / 0x00123e36: a drag that ends at the city edge becomes neighbour-city connections (recorded on the
    // last step's edge cells), and placing the drag creates them in the neighbours simulator.
    bool AttemptNeighborConnections(bool allowDiagonals, std::uint32_t networkType);
    void PlaceNeighborConnections();
    void BuildPaddedNetworkSet(const std::unordered_set<std::uint32_t>& set, std::unordered_set<std::uint32_t>& out, std::uint32_t pad);
    int SolveNetwork(std::uint32_t networkType, bool retry);
    // i386 0x00147178: the cells two network types share. The lower-priority type gives way (overridden or trimmed
    // to the edges the other lacks) and a remaining crossing takes its piece from the multitype rules.
    void SolveMultiTypeIntersections(const std::unordered_set<std::uint32_t>& cells, std::vector<std::uint32_t>& solved,
                                     std::uint32_t networkType);
    void SolveUsingEvaluator(std::unordered_set<std::uint32_t>& padded, std::unordered_set<std::uint32_t>& toSolve,
                             const cSC4TileEvaluator& evaluator, std::uint32_t networkType);
    void ApplyNetworkRules(std::unordered_set<std::uint32_t>& padded, std::unordered_set<std::uint32_t>& toSolve,
                           std::unordered_set<std::uint32_t>& unsolved, const cSC4TileEvaluator& evaluator, std::uint32_t networkType);
    bool AdjustTileSubsets(std::vector<tSolvedCell>& cells, bool retry);
    bool AdjustTileSubsetsNam(std::vector<tSolvedCell>& cells);   // NAM.dll's RUL2 engine (NetworkToolSolve.cpp)
    bool VerifyTileSubsets(std::vector<tSolvedCell>& cells);
    int PatchTilePair(std::uint32_t firstPiece, tSolvedCell& first, tSolvedCell& second, int side);   // i386 0x001459f2
    // --- the height solve (i386 0x001444ae SmoothenNetwork and its helpers, 0x00145306 / 0x001454d0) ---
    // `pad` widens the smoothing set around the drag (PlaceNetwork retries with 0..3, or 1..3 with bridges).
    bool SmoothenNetwork(int pad);
    // vslots 0x138 / 0x13c / 0x140 (the derived tools override them).
    virtual void InsertRangeConstraintsForCell(std::uint32_t cellKey);
    virtual void ApplyPlaneConstraintToRegularCells(std::vector<tImmovablePortion>& portions);
    virtual void InsertNetworkSpecificConstraintsForCell(std::uint32_t /*cellKey*/) {}   // i386 0x00142752 (empty)
    void ComputeInitialSmoothingSet(int pad);
    void InsertConstraintsForCellsToBeSmoothed(const std::unordered_set<std::uint32_t>& cells);
    void InsertSlopeAndSmoothnessConstraintsForCell(std::uint32_t cellKey);
    void InsertSlopeAndSmoothnessConstraintsForCellNam(const cSC4NetworkCellInfo& cell);   // NAM.dll network slopes
    void InsertSmoothnessConstraint(int vertexA, int vertexB, int vertexC, float limit);
    // cSC4NetworkTool::tCrossSection: the two vertex ids across an edge (-1 = none).
    struct tCrossSection {
        std::int32_t a = -1, b = -1;
    };
    bool GetCrossSections(const cSC4NetworkCellInfo& cell, std::uint32_t networkType, int side, tCrossSection& here,
                          tCrossSection& before, tCrossSection& after, bool& diagonal);
    bool IsCellBeingSmoothed(std::uint32_t x, std::uint32_t z) const;
    void ComputeReferencePlaneForVertexMovement(float* plane, int firstStep, int lastStep, float startHeight, float endHeight);
    void GetElevationForReferencePlaneVertex(std::int32_t vertex, float& height, bool& pinned);
    void MarkPositionChangedExistingOccupantsAsNewlySolved();
    void MarkTerrainChangedExistingOccupantsAsNewlySolved(const std::vector<std::uint32_t>& vertices);
    virtual void CreateNetworkOccupant(cSC4NetworkCellInfo* cell, cSC4NetworkOccupant** out, float (*corners)[3], std::uint32_t clsid);
    virtual void AddCellPreview(cSC4NetworkCellInfo& cell, const tSolvedCell& solved);
    virtual void InsertNetworkOccupant(cSC4NetworkCellInfo& cell, const tSolvedCell& solved, std::list<cSC4NetworkOccupant*>* out);
    virtual float GetNetworkVertexHeight(std::int32_t vertex);
    virtual void SetQuadTrianglesToDraw(cSC4NetworkOccupant* occupant, std::uint32_t compact);
    // i386 0x0012306c / 0x001230f2: the cell above or below (left or right of) (x, z) carries a network type outside
    // `networkFlags` (the multi-type neighbors a two-wide piece takes its support from).
    bool AdjacentVerticallyToMultitype(std::uint32_t x, std::uint32_t z, std::uint32_t networkFlags);
    bool AdjacentHorizontallyToMultitype(std::uint32_t x, std::uint32_t z, std::uint32_t networkFlags);
    // The support model InsertNetworkOccupant (i386 0x0012b6d8) gives a pre-built model piece: true with the model id,
    // its rotation and its offset from the piece position when the piece takes one.
    bool ComputePreBuiltSupportModel(cSC4NetworkCellInfo& cell, const tSolvedCell& solved, cSC4NetworkOccupant* occupant,
                                     cSC4NetworkOccupantWithPreBuiltModel* prebuilt, const float (*corners)[3],
                                     std::uint32_t& modelId, float& rotation, float (&offset)[3]);
    void ClearNetworkOccsFromCell(std::uint32_t x, std::uint32_t z);
    static void MarkOccupantsUsable(std::list<cSC4NetworkOccupant*>& occupants, bool release);
    // vslot 0x190 (Mac i386 0x00128fae, network-tools.md §10): removes the pieces (and what they pull in: grouped edges,
    // immovable neighbours, whole intersections, a tunnel's other portal) and re-solves the neighbours around them.
    // The pointers are borrowed; the caller keeps its references.
    void DestroyOccupantsAndResolve(const std::vector<cSC4NetworkOccupant*>& occupants);
    // Tunnels (src/sc4/NetworkToolTunnels.cpp): a straight drag that climbs a step steeper than the trigger slope bores
    // through the hill when the terrain comes back down within the clearance (IdentifyTunnelCells, FindTunnelEnd); the
    // portal steps get pre-built portal occupants paired with each other (InsertTunnelPieces / InsertTunnelPiece).
    void IdentifyTunnelCells(int& steps);                                                    // i386 0x004cc4ee
    // port (mod "roadtunnels"): the next drags are tunnels from end to end; false: the mod or the tool does not offer it.
    bool ChooseTunnel(bool chosen);
    bool TunnelDrag() const override { return tunnelChosen_; }
    bool TunnelQuote(tTunnelQuote& out) override;
    bool TunnelStands(const tTunnelQuote& quote) override;
    bool FindTunnelEnd(tTunnel& tunnel);                                                     // i386 0x004cba96
    void RemoveTunnelPiecesFromSetOfCellsToBeSolved(std::unordered_set<std::uint32_t>& set) const;   // i386 0x004cbd32
    void CopyTunnelElevationConstraintsIntoCellInfo(std::vector<tImmovablePortion>& portions);       // i386 0x001256be
    void InsertTunnelPieces(std::uint32_t networkType);                                      // i386 0x00128aee
    cSC4NetworkOccupant* InsertTunnelPiece(std::uint8_t direction, std::uint8_t index, cSC4NetworkCellInfo* cell);   // i386 0x00128530
    // i386 0x00124496: a pre-built model occupant takes the model of the tuning exemplar `exemplarId` (group 0 = the type's).
    void SetExemplarForOccupant(cSC4NetworkOccupant* occupant, std::uint32_t exemplarId, const float* offset, std::uint8_t rotation, std::uint32_t group);
    // The mean terrain height of the edge `direction` (the i386 +0x290 / +0x2b0 vertex offset tables) of a step's first
    // and last cells, as IdentifyTunnelCells and FindTunnelEnd compute it inline.
    float StepEdgeMeanHeight(int step, int direction);
    // port (mod "roadtunnels"): the drag's one tunnel, forced; why a cell cannot take its ground (0: it can), why the solved drag
    // cannot be built, and whether a cell lies between the entrances.
    void ForceTunnel(int& steps);
    int TunnelCellFailure(std::int32_t x, std::int32_t z, bool approach);
    int TunnelFailure();
    bool TunnelInner(std::uint32_t key) const;
    const std::vector<tTunnel>& Tunnels() const { return tunnels_; }
    // --- pre-built intersections ("puzzle pieces", src/sc4/NetworkToolIntersections.cpp; i386 addresses) ---
    // 0x0066dac2: the rule of that id in sIntersectionRules, or null.
    static const nSC4Networks::cIntRule* GetIntersectionRule(std::uint32_t id);
    static const nSC4Networks::IntersectionRuleMap& IntersectionRules();
    // ReloadRules' last step (ReadHighwayIntersectionRules into sIntersectionRules) for an ini already open.
    static void ReloadIntersectionRules(::cRZIniFile& ini);
    // 0x001259d8: an additional draw (the cells the intersection tool's auto-complete adds to the drag).
    void AddEdgesToTile(std::uint32_t x, std::uint32_t z, std::uint32_t edges, std::uint32_t networkType, std::uint8_t oneWayBits,
                        std::uint8_t oneWayMask);
    // 0x0012acbe: rule `id` placed alone at (x, z), as the intersection tool does; `real` places it, else only tests it (the cost
    // is then GetCostOfSolution). False with the failure reason set when it does not fit.
    bool InsertIsolatedHighwayIntersection(int x, int z, std::uint32_t id, bool real);
    void InsertHighwayIntersectionPieces(std::list<cSC4NetworkOccupant*>* out);                       // 0x001282ac
    void InsertHighwayIntersection(int x, int z, std::uint32_t id, std::list<cSC4NetworkOccupant*>* out, bool real,
                                   bool usable);                                                     // 0x00128186
    void InsertHighwayIntersectionPiece(cSC4NetworkCellInfo* cell, std::list<cSC4NetworkOccupant*>* out, bool usable,
                                        std::uint32_t pieceId, std::uint8_t orientation, int x, int z,
                                        std::uint32_t pathId);                                       // 0x00127f2e
    void MarkIntersection(const tIntersection& intersection, bool mark);                              // 0x004ce724
    void MarkHighwayIntersectionPieces(bool mark);                                                    // 0x004ce7ae
    int IdentifyHighwayIntersections(int steps, std::uint32_t networkType);                           // 0x004ce810
    void RemoveHighwayIntersectionPiecesFromSetOfCellsToBeSolved(std::unordered_set<std::uint32_t>& cells);   // 0x004ce63c
    void InsertIntersectionCellsIntoSolvedSet();                                                      // 0x00143f6a
    void InsertIntersectionConstraints(INetworkConstraintSatisfier& satisfier);                       // 0x00144e56
    const std::vector<tIntersection>& Intersections() const { return intersections_; }
    int FailureReason() const { return failureReason_; }                     // +0x45c (i386 +0x234)
    // The network manager's RemoveOrReplaceOccupant (slot 8, i386 0x006110b0, network-manager.md §7.4) as this tool
    // calls it: a piece of an intersection is replaced by a plain piece built from its cell.
    bool RemoveOrReplaceOccupant(cSC4NetworkOccupant* occupant, bool& replaced);
    const std::vector<tSolvedCell>& SolvedCells() const { return solvedCellList_; }
    // --- bridges (src/sc4/NetworkBridges.cpp; i386 addresses) ---
    void IdentifyBridgeCells(int& steps, std::uint32_t networkType);                                      // 0x0014f73a
    // 0x0014fd56 / 0x0014fa90: a straight drag over a dip in the land (a valley, a road below) gets a land bridge.
    void IdentifyLandBridgeCells(int validSteps, std::uint32_t networkType);
    bool CreateLandBridge(int start, int end, float deck, std::uint32_t networkType);
    bool IsStepGoodForBridge(int step);                                                                   // 0x0014c8ae
    bool CheckBridgeStepEdgeTypes(int step, std::uint32_t networkType);                                   // 0x0014c4e0
    bool SelectBridgeStartAndEnd(int step, int& start, int& end, int& bridgeType, float& altitude,
                                 std::uint32_t networkType);                                              // 0x0014d654
    bool AdjustBridgeSpan(int& start, int& end, float& depth, float& altitude, std::uint32_t networkType); // 0x0014c9b4
    int FindBestBridgeType(int& start, int& end, bool water, float depth, std::uint32_t networkType);     // 0x0014d41c
    bool PadStepsToMakeMinBridgeSpan(int minSpan, int& start, int& end, std::uint32_t networkType);       // 0x0014c73a
    void SelectBridgeElevation(tBridge& bridge);                                                          // 0x0014c5e2
    void ConstructParametricBridge(tBridge& bridge);                                                      // 0x0014e4a0
    void ConstructSpecializedBridge(tBridge& bridge, const cSC4NetworkBridgeSpecialization& spec);                // 0x0014dff6
    // 0x0014bdd4: lowers the wire heights of `rows` x `width` pieces to the catenary of a span (mode 0: the start end span up
    // to the first tower, 1: between two towers, 2: the far end span after the last tower); sag = the lowest wire height.
    static void PlotBridgeSuspensionWires(tBridgePiece* pieces, int rows, int width, float sag, int mode);
    // 0x0014de7a: `count` cables, fanned from a..b to c..d (bridge-local coordinates: x along the span, 16 per step, z across).
    static void PlotBridgeCables(tBridgePiece* pieces, int rows, int width, const float a[3], const float b[3], const float c[3],
                                 const float d[3], int count, std::uint32_t texture, float halfWidth);
    // 0x0014d848: one cable from `from` to `to`, cut where it crosses the cell grid; each cut lands on the piece of its cell.
    static void PlotBridgeCable(tBridgePiece* pieces, int rows, int width, const float from[3], const float to[3],
                                std::uint32_t texture, float halfWidth);
    // 0x00316554: the four sides (texture 0x8080000) and the top (0x912220e) of a column between two corner rings.
    static void AddSupportColumnToOccupant(cSC4NetworkOccupant* occupant, const float (*top)[3], const float (*bottom)[3],
                                           bool opposite);
    // cSC4NetworkTool::tSupportInstance (i386, on AddSupportStructures' stack): the piece's support record and the edge being
    // worked on: its two quad corners (0-3, 4 = the middle of the cell), the terrain height under each and whether the piece
    // stands above the terrain there.
    struct tSupportInstance {
        const cSC4NetworkSupportStructInfo* info = nullptr;   // +0x00
        std::uint32_t vertexA = 0, vertexB = 0;               // +0x04 / +0x08
        float terrainA = 0.0f, terrainB = 0.0f;               // +0x0c / +0x10
        bool raisedA = false, raisedB = false;                // +0x14 / +0x15
    };
    // 0x00316a68: for every edge of the support record (corner pairs, mapped through the piece's rotation and mirror) where
    // the piece stands above the terrain, a side lip when the edge is open (no connection across it, or not a cell side) and,
    // at level 1, a retaining wall down to the terrain; at level 2 a pylon under the piece instead of walls.
    void AddSupportStructures(cSC4NetworkOccupant* occupant, cSC4NetworkCellInfo& cell, const cSC4NetworkSupportStructInfo* info,
                              int level);
    // 0x0031684e: a column with the record's footprint (at the piece's rotation, mirrored with the piece) from 1.3 below the
    // piece's surface down to the lowest terrain corner of the cell.
    void AddSupportPylon(cSC4NetworkOccupant* occupant, tSupportInstance& instance, cSC4NetworkCellInfo& cell);
    // 0x00316260: a two-sided strip (texture 0xbb0200) from 1.5 above to 3 below the edge.
    static void AddNetworkSideLip(cSC4NetworkOccupant* occupant, const float* a, const float* b);
    // 0x003163d6: a two-sided wall (texture 0xbb0000) from `inset` below the edge down to the terrain under its corners.
    static void AddRetainingWall(cSC4NetworkOccupant* occupant, const tSupportInstance& instance, const float* a, const float* b,
                                 float inset);
    // 0x0014ffcc: the wire and hanger tiles of a suspended piece along its two deck edges.
    void AddSuspendedBridgeStructures(cSC4NetworkOccupant* occupant, const tBridgePiece& piece, const cSC4NetworkCellInfo* cell,
                                      const cSC4NetworkBridgeTypeInfo& type);
    void RemoveBridgePiecesFromSetOfCellsToBeSolved(std::unordered_set<std::uint32_t>& cells) const;      // 0x004cbdfc
    // SmoothenNetwork's bridge step (0x0014d1f2): each bridge's span is pinned at its deck height and the deck corners
    // become the bridge cells' heights and height ranges.
    void CopyBridgeElevationConstraintsIntoCellInfo(std::vector<tImmovablePortion>& portions);
    void InsertBridgePieces(std::list<cSC4NetworkOccupant*>* out);                                        // 0x00151034
    void InsertBridgePiece(const tBridgePiece& piece, cSC4NetworkCellInfo* cell, const cSC4NetworkBridgeTypeInfo& type,
                           std::list<cSC4NetworkOccupant*>* out);                                         // 0x00150814
    // 0x00124496: a pre-built model piece takes the model of exemplar `exemplarId` (group 0 = the type's default group).
    const std::vector<tBridge>& Bridges() const { return bridges_; }
    void SetTerrainHilight(int param);                                    // 0x10018cd24
    // i386 0x004cc96a: the drag's cells (+0xb8) and steps (+0xa0); zMajor / xMajor = the splitter's two flags.
    void ComputeDraggedCells(SC4PointU& start, SC4PointU& end, int zMajor, int xMajor, std::uint32_t networkType);
    // i386 0x004ceb..: solve the current line and insert its occupants (or previews); a real placement hands the pieces to
    // `crew` when there is one.
    bool PlaceNetwork(bool place, cSC4NetworkConstructionCrew* crew, bool allowDiagonals, bool connectNeighbor, std::uint32_t networkType);
    // 0x10071aa64: split the drag from `start` to `end` into straight and diagonal parts and move `end` to the
    // end of the allowed part. See the .cpp for the meaning of every out-parameter.
    void BreakIntoStraightAndDiagSegments(const SC4PointU& start, SC4PointU& end, int& totalSteps,
                                          int& straightSteps, int& directionA, int& directionB, int& isDiagonal,
                                          int& isStraight, bool allowDiagonals, int penWidthX, int penWidthZ);
    // 0x10018b0a0: true when the cell's edges for that network type are one or two diagonals and no straight.
    static bool IsSimpleDiagonalNetwork(const cSC4NetworkCellInfo& cell, std::uint32_t networkType);
    // 0x100188b2c: the cell rectangle around (x, z) padded by `pad`, clamped to the city.
    void GetPaddedRectAroundCell(std::uint32_t x, std::uint32_t z, SC4RectU& out, std::uint32_t pad);
    // 0x100188abe: the exemplar `exemplarId` in `groupOrZero` (0 = the type info's default exemplar id).
    cIGZUnknown* GetOccupantExemplar(std::uint32_t exemplarId, std::uint32_t groupOrZero);
    // 0x100188c0e: the support-structure record for id, or null.
    const cSC4NetworkSupportStructInfo* GetSupportStructureInfo(std::uint32_t id);

private:
    // Fields in original order; the comments carry the original offsets.
    // cSC4NetworkTool::tPotentialIntersection: a crossing the multitype rules solved (cell and its network flags).
    struct tPotentialIntersection {
        std::uint32_t x = 0, z = 0, networkFlags = 0;
    };
    std::vector<tPotentialIntersection> unknown10_;         // +0x010
    std::uint32_t refCount_ = 0;                            // +0x028
    bool inited_ = false;                                   // +0x02c (Init / Shutdown guard)
    std::uint8_t unknown2d_[3] = {0, 0, 0};                 // +0x02d
    INetworkWorldCache* worldCache_ = nullptr;              // +0x030 (cSC4NetworkWorldCache, 0x50 bytes)
    cIGZUnknown* terrain_ = nullptr;                        // +0x080 (counted)
    cIGZUnknown* occupantManager_ = nullptr;                // +0x088 (counted)
    // +0x090 (the city view model) and +0x630 (the cSC4NetworkORFilter) are not kept: the port reads occupants through the
    // host's own queries, so nothing would read them.
    bool unknown98_ = false;                                // +0x098
    std::uint8_t unknown99_ = 0;                            // +0x099
    bool unknown9a_ = true;                                 // +0x09a
    bool forceReload_ = false;                              // +0x09b
    std::uint8_t roadMark_ = 0;                             // port: the road being laid: 0 or kCellMarkTurningLane
    bool tunnelChosen_ = false;                             // port (mod "roadtunnels"): the drag is a tunnel
    std::vector<tDraggedStep> steps_;                       // +0x0a0
    std::vector<SC4PointU> cells_;                          // +0x0b8
    bool stepIsHorizontal_ = false;                         // +0x0d0
    int totalSteps_ = 0;                                    // +0x0d4
    int straightSteps_ = 0;                                 // +0x0d8
    int validSteps_ = 0;                                    // +0x0dc
    int directionA_ = 0;                                    // +0x0e0
    int directionB_ = 0;                                    // +0x0e4
    std::unordered_set<std::uint32_t> solvedCells_;         // +0x0e8
    // +0x110 std::vector<tSolvedCell>: the tiles the solver produced this drag. The base port was missing this
    // member (its comments jumped from +0x0e8 to +0x128, which shifted every following offset by 0x18); it is
    // restored here because the underground tool is its main user (0x1001a7616, 0x1001a913c, 0x1001a932a, ...).
    std::vector<tSolvedCell> solvedCellList_;               // +0x110
    std::unordered_set<std::uint32_t> unknown128_;          // +0x128
    std::unordered_set<std::uint32_t> unknown150_;          // +0x150
    std::vector<tIntersection> intersections_;               // +0x178
    std::vector<tBridge> bridges_;                          // +0x190
    std::vector<tTunnel> tunnels_;                          // +0x1a8 (i386 +0xe4)
    std::vector<tReservedCell> reservedCells_;              // +0x1c0
    std::uint32_t zoom_ = 0;                                // +0x1d8 (i386 +0xfc): the draw context's zoom, kept by 0xa6b79602
    std::vector<tNeighborConnection> pendingNeighborConnections_;   // +0x1e0 (i386 +0x100, MarkNeighborConnections)
    std::vector<tNeighborConnection> neighborConnections_;  // +0x1f8
    std::vector<SC4PointU> anchors_;                        // +0x210
    INetworkConstraintSatisfier* constraintA_ = nullptr;    // +0x228 (cSC4VertexHtConstraintSatisfier)
    INetworkConstraintSatisfier* constraintB_ = nullptr;    // +0x328
    std::uint32_t networkFlags_ = 0;                        // +0x428
    INetworkPreview* preview_ = nullptr;                    // +0x430 (counted)
    std::vector<int> possibleBridges_;                      // +0x438
    int preferredBridge_ = -1;                              // +0x450
    float bridgeAltitudeOverride_ = -1.0f;                  // +0x454
    int unknown458_ = 1;                                    // +0x458
    int failureReason_ = 0;                                 // +0x45c
    // +0x460 cRZCellMap*, +0x468 / +0x488 std::set<cRZAutoRefCount<cISC4Occupant>> (the highlighted and the
    // preview occupants). No function in this slice touches them, so they stay opaque until the occupant
    // insertion path (CreateNetworkOccupant / InsertOccupantsForSolvedCells) is recovered.
    std::uint8_t unknown460_[0x20] = {};                    // +0x460 .. +0x47f
    std::int32_t baseCost_ = 0;                             // i386 +0x254: added to every GetCostOfSolution
    std::int32_t unknown484_ = 0;                           // i386 +0x258
    std::uint8_t unknown488_[0x18] = {};
    bool previewUpdateEnabled_ = true;                      // +0x4a0
    float cellSize_ = 0.0f;                                 // +0x4a4
    float slopeRise_ = 0.0f;                                // +0x4a8
    int cityWidth_ = 0;                                     // +0x4ac
    int cityHeight_ = 0;                                    // +0x4b0
    int widthPlusOne_ = 0;                                  // +0x4b4
    int heightPlusOne_ = 0;                                 // +0x4b8
    // +0x4bc: Init writes 16 ints here (width derived). Meaning unrecovered; preserved verbatim so the offsets
    // after it stay right.
    std::int32_t initScratch_[16] = {};
    cSC4NetworkPlacementParams placement_;                  // +0x500
    std::vector<int> waterBridgeTypes_;                     // +0x5e8
    std::vector<int> landBridgeTypes_;                      // +0x600
    bool hasBridgeTypes_ = false;                           // +0x618
    const INetworkTypeInfo* typeInfo_ = nullptr;            // +0x620 (not owned)
    std::uint32_t networkType_ = 0;                         // +0x628
    std::uint32_t placementFlagMask_ = 0;                   // +0x62c

    std::vector<SC4PointU> demolitionCells_;              // i386 +0x238 (the demolition region, as cells)
    std::vector<cISC4Occupant*> highlighted_;              // i386 +0x23c: what the network would demolish, highlighted (by address; counted)
    std::vector<cSC4NetworkOccupant*> previewOccupants_;  // i386 +0x25c (the preview occupants of this drag)

    // 0x100186d3e's shared flag (sbInited @ 0x100b2... in the binary).
    static bool sbInited_;

    // scripts/tests/sc4_networktool_test.cpp reads the private state below to check the offsets/quirk cases the
    // public interface cannot reach (the original has the same members private).
    friend struct NetworkToolTestAccess;
    // The underground tool is a derived class in the original and drives this state directly (solved-cell
    // vector +0x110, the fixed-vertex set +0x150, the constraint satisfier +0x228, the world cache +0x30, the
    // terrain +0x80, the occupant manager +0x88, the placement block +0x500, network type +0x628, +0x458).
    friend class cSC4UndergroundNetworkTool;
    // The power-line tool derives from this class and reaches the same base state directly in the original
    // (the dragged steps +0xa0 and cells +0xb8, the step counters +0xd4..+0xdc, the anchors +0x210, the
    // preview +0x430, the occupant manager +0x88, the network type +0x628 and the +0x98 update flag).
    friend class cSC4PowerLineTool;
    // The pipe tool (derived through the underground tool) reads the network type +0x628 and the placement block's
    // demolition cost (i386 +0x36c) when it builds a pipe.
    friend class cSC4PipeTool;
};

}  // namespace sc4
