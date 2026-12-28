// cSC4UndergroundCustomView — see UndergroundCustomView.h.
#include "sc4/UndergroundCustomView.h"

#include <unordered_set>

#include "gz/GZCOM.h"

#include "sc4/NetworkOccupant.h"
#include "sc4/Occupant.h"
#include "sc4/PipeOccupant.h"
#include "sc4/SubwayOccupant.h"

namespace sc4 {
namespace {
IUndergroundCustomViewHost* g_host = nullptr;

constexpr std::uint32_t kViewSurfaceNetworkMask = 0x1f4f;
constexpr std::uint32_t kViewFlagConnectionNode = 0x200000;
constexpr std::uint32_t kViewFlagTranslucent = 0x4000;
constexpr std::uint32_t kViewFlagUsable = 0x10000000;
constexpr std::uint8_t kUndergroundViewAlpha = 0x40;

// The surface piece among an occupant's interfaces (the original asks for cISC4NetworkOccupant 0xa821ef94 and keeps
// pieces of a surface network that are not lot connection nodes), with one reference, or null.
cSC4NetworkOccupant* SurfacePiece(cISC4Occupant* occupant) {
    auto* network = dynamic_cast<cSC4NetworkOccupant*>(occupant);
    if (!network) return nullptr;
    const std::uint32_t flags = network->GetNetworkFlag();   // vslot 0x30
    if ((flags & kViewSurfaceNetworkMask) == 0 || (flags & kViewFlagConnectionNode) != 0) return nullptr;
    network->AddRef();
    return network;
}
}  // namespace

void SetUndergroundCustomViewHost(IUndergroundCustomViewHost* host) { g_host = host; }

cSC4UndergroundCustomView::cSC4UndergroundCustomView(std::uint32_t networkGziid) : networkGziid_(networkGziid) {}

cSC4UndergroundCustomView::~cSC4UndergroundCustomView() {
    for (cSC4NetworkOccupant* piece : pieces_) piece->Release();
}

// 0x0013a8fa: 0x452294aa is the message target, 0x8a175d6b and 1 the custom view.
bool cSC4UndergroundCustomView::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == 0x452294aa) {
        *out = static_cast<cIGZMessageTarget2*>(this);
    } else if (iid == kGZIID_cISC4CustomView || iid == 1) {
        *out = static_cast<cISC4CustomView*>(this);
    } else {
        return false;
    }
    AddRef();
    return true;
}

std::uint32_t cSC4UndergroundCustomView::Release() {
    if (--refs_ != 0) return refs_;
    delete this;
    return 0;
}

// 0x0013ab1c: a piece inserted while the view is up turns translucent as well.
bool cSC4UndergroundCustomView::DoMessage(cIGZMessage2* message) {
    if (message && message->GetType() == kMessageUndergroundOccupantInserted)
        DoOccupantInserted(static_cast<cISC4Occupant*>(static_cast<cIGZMessage2Standard*>(message)->GetVoid1()));
    return true;
}

// 0x0013ae90: every cell of the city, then the insertion messages.
// Port (mod "simthread"): in a full 512 city that and the 74,000 changed messages held the simulation for half a second. There the pieces take
// their flag and alpha at once, for a save has them, and their models follow in the model maker's walk, those in view before the next picture.
bool cSC4UndergroundCustomView::InitCustomView() {
    if (!g_host) return true;
    if (g_host->LooksLater()) {
        std::list<cISC4Occupant*> pieces;
        g_host->NetworkPieces(pieces);
        TakePieces(pieces, true);
    } else {
        const int cellsX = g_host->CityCellCountX(), cellsZ = g_host->CityCellCountZ();
        for (int x = 0; x < cellsX; ++x)
            for (int z = 0; z < cellsZ; ++z) SetRoadsTranslucent(x, z);
    }
    if (cIGZMessageServer2* server = g_host->MessageServer())
        server->AddNotification(static_cast<cIGZMessageTarget2*>(this), kMessageUndergroundOccupantInserted);
    return true;
}

// 0x0013b474: a usable piece becomes opaque again; one still under construction keeps its translucency (its flag is set
// again, as when it was placed).
bool cSC4UndergroundCustomView::ShutdownCustomView() {
    if (g_host) {
        if (cIGZMessageServer2* server = g_host->MessageServer())
            server->RemoveNotification(static_cast<cIGZMessageTarget2*>(this), kMessageUndergroundOccupantInserted);
    }
    const bool later = g_host && !pieces_.empty() && g_host->LooksLater();   // port. None are left where the next view has taken them all
    for (cSC4NetworkOccupant* piece : pieces_) {
        const bool usable = (piece->GetNetworkFlag() & kViewFlagUsable) != 0;
        if (later) MarkLater(piece, !usable, 0x80);   // the flag's own alpha, as below
        else if (usable) piece->ClearNetworkFlag(kViewFlagTranslucent);   // vslot 0x2c
        else piece->SetNetworkFlag(kViewFlagTranslucent);                                                  // vslot 0x28
        piece->Release();
    }
    pieces_.clear();
    return true;
}

// Port: the pipe and the subway view make the same pieces translucent, so from one to the other they stay as they are, and no model is
// built twice. A piece the new view does not hold is given back by the old one.
bool cSC4UndergroundCustomView::ContinueFrom(cISC4CustomView* previous) {
    auto* old = dynamic_cast<cSC4UndergroundCustomView*>(previous);
    if (!old) return false;
    continues_ = true;
    InitCustomView();
    continues_ = false;
    const std::unordered_set<cSC4NetworkOccupant*> held(pieces_.begin(), pieces_.end());
    old->pieces_.remove_if([&held](cSC4NetworkOccupant* piece) {
        if (held.count(piece) == 0) return false;
        piece->Release();
        return true;
    });
    return old->ShutdownCustomView();
}

// 0x0013ad46 (Windows 0x00659500): the surface pieces of a cell turn translucent (flag 0x4000, then alpha 0x40) and tell their
// model. The original tells it three times over (the flag's own alpha 0x80, the alpha 0x40, and the message again) and the model
// maker builds the piece's model again for each, all three from the piece as it is by then; the port tells it once.
void cSC4UndergroundCustomView::SetRoadsTranslucent(int x, int z) {
    if (!g_host) return;
    std::list<cISC4Occupant*> occupants;
    g_host->CellOccupants(x, z, occupants);
    TakePieces(occupants, false);
}

// Port: old models are those whose marks lack the view's rotation, as after a turn (cSC4ModelMaker::TurnWaits).
void cSC4UndergroundCustomView::MarkLater(cSC4NetworkOccupant* piece, bool on, std::uint8_t alpha) {
    piece->MarkTranslucent(on, alpha);
    if (cISC43DPlaceableObject* models = piece->GetPlaceableObject()) models->SetRotationsCreatedFor(0);
}

void cSC4UndergroundCustomView::TakePieces(std::list<cISC4Occupant*>& occupants, bool later) {
    for (cISC4Occupant* occupant : occupants) {
        if (cSC4NetworkOccupant* piece = SurfacePiece(occupant)) {
            if (!continues_ || !piece->HasNetworkFlag(kViewFlagTranslucent) || piece->Corner(0).color[3] != kUndergroundViewAlpha) {
                if (later) MarkLater(piece, true, kUndergroundViewAlpha);
                else piece->SetTranslucentFlag(kUndergroundViewAlpha);   // vslots 0x28 and 0xe8, then AsOccupant()->0x3c
            }
            pieces_.push_back(piece);
        }
        occupant->Release();
    }
}

// 0x0013aa7a: as SetRoadsTranslucent for one piece, without the alpha (the flag's own translucency).
void cSC4UndergroundCustomView::DoOccupantInserted(cISC4Occupant* occupant) {
    if (!occupant) return;
    if (cSC4NetworkOccupant* piece = SurfacePiece(occupant)) {
        piece->SetNetworkFlag(kViewFlagTranslucent);
        piece->PostOccupantMessage(kMessageOccupantTranslucencyChanged, 0);
        pieces_.push_back(piece);
    }
}

cISC4CustomView* NewUndergroundCustomView(std::uint32_t classId) {
    if (classId == kGZCLSID_cSC4PipeCustomView) return new cSC4UndergroundCustomView(kGZCLSID_cSC4PipeOccupant);   // cSC4PipeCustomView 0x00678e44
    if (classId == kGZCLSID_cSC4SubwayCustomView) return new cSC4UndergroundCustomView(kGZCLSID_cSC4SubwayOccupant);   // cSC4SubwayCustomView 0x00678e0e
    return nullptr;
}

cISC4CustomView* CreateCustomView(std::uint32_t classId) {
    cSC4UndergroundCustomView* view = nullptr;
    if (classId == kGZCLSID_cSC4PipeCustomView) view = new cSC4UndergroundCustomView(kGZCLSID_cSC4PipeOccupant);   // cSC4PipeCustomView 0x00678e44
    else if (classId == kGZCLSID_cSC4SubwayCustomView) view = new cSC4UndergroundCustomView(kGZCLSID_cSC4SubwayOccupant);   // cSC4SubwayCustomView 0x00678e0e
    if (!view) return nullptr;
    view->AddRef();
    return view;
}

}  // namespace sc4

namespace gzcom {
// GZCOM_CreatecSC4PipeCustomView (i386 0x0013b648) / GZCOM_CreatecSC4SubwayCustomView (0x0013b604): a new view, no reference yet.
void* GZCOM_CreatecSC4PipeCustomView() { return static_cast<cIGZUnknown*>(sc4::NewUndergroundCustomView(sc4::kGZCLSID_cSC4PipeCustomView)); }
void* GZCOM_CreatecSC4SubwayCustomView() { return static_cast<cIGZUnknown*>(sc4::NewUndergroundCustomView(sc4::kGZCLSID_cSC4SubwayCustomView)); }
}  // namespace gzcom
