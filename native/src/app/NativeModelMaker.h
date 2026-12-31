// The city's model pipeline on the native Metal application: the S3D model resource (type 0x5ad0e817) the resource
// manager hands cSC4ModelMaker, the texture bindings its materials point at, and the hosts that connect the recovered
// model maker, placeable objects and model instances to the city and the 3D renderer.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace gd { class cIGZGDriver; }
namespace s3d { class cIS3DModelInstance; struct FshLevel; }
class cIGZUnknown;
namespace sc4 { class cSC43DRender; class cSC4City; class cISC4Occupant; class cSC4ModelMaker; class INetworkOccupantLighting; }

namespace native {

// Registers the S3D model factory with the resource manager (once) and makes the driver the texture target; null when the
// driver goes: no texture is made or deleted after that.
void InstallModelResources(gd::cIGZGDriver* driver);
struct TextureBinding;   // NativeModelMaker.cpp
// A reference to the texture of an FSH resource {0x7ab50e44, group, instance}: the driver keeps the texture while one exists
// (app/TextureHold.h). Made by the city's owner; a texture of the main thread's own cache stays for the process.
class FshTextureRef {
public:
    FshTextureRef(std::uint32_t group, std::uint32_t instance);
    ~FshTextureRef();
    FshTextureRef(const FshTextureRef&) = delete;
    FshTextureRef& operator=(const FshTextureRef&) = delete;
    unsigned int Id() const;   // 0 when the resource is missing
    int Width() const;
    int Height() const;
private:
    TextureBinding* binding_;
};
// The driver texture of an FSH resource {0x7ab50e44, group, instance} (0 when it is missing), kept for the life of the process:
// for who keeps the number alone.
unsigned int FshTextureId(unsigned int group, unsigned int instance);
// Its size in texels (false when it is missing).
bool FshTextureSize(unsigned int group, unsigned int instance, int& width, int& height);
// Every frame of an FSH {0x7ab50e44, group, instance} as a driver texture, in file order (empty when missing).
const std::vector<std::uint32_t>& FshFrameTextureIds(std::uint32_t group, std::uint32_t instance);
// The pixels of an FSH image's first frame, four bytes each (red, green, blue, alpha), top row first.
bool FshPixelsRgba(std::uint32_t group, std::uint32_t instance, std::vector<std::uint8_t>& rgba, int& width, int& height);
// SC4_PERFLOG: the textures made from FSH frames, by kind and by the camera's zoom when they were made (they are kept): the
// number, the size uploaded and the size at 32 bits. The frame loop notes them, once a second at most, when they changed.
enum class TextureKind { Model, Lot, Network, Terrain, Other };
void CountTexture(TextureKind kind, const std::vector<s3d::FshLevel>& levels);
void NoteTextureMemory();
// A driver texture from 32-bit BGRA pixels (one level), and its deletion; 0 without a driver.
unsigned int CreateBgraTexture(int width, int height, const void* pixels);
void DeleteDriverTexture(unsigned int id);
// A material layer's texture binding, kept by someone (by 1) or let go (-1), with the city; 0: none.
void HoldModelTexture(std::uint64_t binding, int by);
// Its texture's group and instance (group in the upper half), 0: none.
std::uint64_t ModelTextureKey(std::uint64_t binding);
// The textures of models, networks and lots that nothing uses any more (app/TextureHold.h): the city's owner asks for a pass over
// them, which goes on piece by piece (app/TextureRelease.h).
void AskTextureRelease();
void ReleaseUnusedTextures();   // in a frame that has the city, before its picture: all of it, where there is no city of the simulation thread's
void ReleaseTexturesInStep();   // a step's, after its picture: what the city knows
void ReleaseDrawnTextures();    // a frame's without the city, after its picture: what the drawing knows
// "zooms Z models N: [group/instance tex instance:WxH ...] ..." of an occupant's placeable models (debug probes).
std::string DescribeOccupantModels(sc4::cISC4Occupant* occupant);
// Debug: building models in the renderer made for another zoom, and whether their owners still hold them (scenario `audit`).
void AuditRendererModels();
// The city view's model maker (cSC4View3DWin +0x190; null without a city view).
sc4::cSC4ModelMaker* CityModelMaker();
bool NativeModelLoaderViewCovered();   // the background loader has the view's models in (or there is no loader / no load)
bool NativeModelLoaderPictureCovered();   // ... to its corners, too (sc4::cSC4ModelBackgroundLoader::PictureCovered)
void NativeModelLoaderCoverView();     // the loader makes the view's models now (sc4::cSC4ModelBackgroundLoader::CoverViewNow)
bool NativeModelLoaderIdle();          // nothing left to load
// Built-in mod "simthread", with the city: a slice in pieces waits to be gone on with; one more piece; a picture now would show
// it half done; and the longest call in milliseconds and the cells made since the last time it was asked.
bool NativeModelLoaderPiecesWaiting();
void NativeModelLoaderPiece();
double NativeModelLoaderMsUntilPass();   // cSC4ModelBackgroundLoader::MsUntilPass; negative without a loader
bool NativeModelLoaderHoldsPicture();
void NativeModelLoaderFinishView();   // the main thread's, before a picture that may stay (sc4::cSC4ModelBackgroundLoader::HalfMade): its call is whole
void NativeModelLoaderFinishCell();   // a step's, before its picture (sc4::cSC4ModelBackgroundLoader::FinishCell)
std::pair<double, std::uint32_t> NativeModelLoaderTakePieceStats();
void FinishModelWalks();   // sc4::cSC4ModelMaker::FinishFilterWalk, and what it wants drawn
void NativeModelLoaderReport();        // kit verb `modelloader`
void NativeModelLoaderResume();        // kit verb `modelloader`: a held loader (SC4_SAVECOVER=off) goes on
// The model maker's hosts and factories, and the renderer its models go into: before the view makes the model maker
// (DoPreCityInit).
void InstallModelMakerHosts(sc4::cSC43DRender& render);
// The city's renderer is going away: the hosts and the models' look listener no longer reach it.
void ForgetModelMakerRender(const sc4::cSC43DRender* render);
// cSC4View3DWin::DoPreCityInit's model maker: made (AddRef'd), then initialized; its Shutdown when the view shuts down.
cIGZUnknown* CreateModelMaker();
void InitModelMaker(cIGZUnknown* modelMaker);
void ShutdownModelMaker(cIGZUnknown* modelMaker);
// The loaded city's shadow and decal overlays (the view's DoPostCityInit, before the model maker's: its shadows go there).
void AttachModelMakerOverlays(sc4::cSC43DRender& render, sc4::cSC4City& city);
// "city view: model maker up: ..." (after the model maker's DoPostCityInit).
void ReportModelMaker();
// The overlays go with the city's renderer.
void DetachModelMaker();
// The place-lot tool's preview building: an occupant outside the occupant manager whose models the model maker makes (show) or
// drops (hide) as for a created + shown / hidden + destroyed occupant. False without a model maker.
bool ShowPreviewOccupant(sc4::cISC4Occupant* occupant, bool show);

// The lighting a network piece takes when it enters the city (cSC4NetworkOccupant::UpdateLighting's lighting manager).
sc4::INetworkOccupantLighting& NativeNetworkLighting();
// The model maker host's answers the pre-built network pieces use (NativePreBuiltModel.cpp): the shadow quality word, the
// network manager's shadow texture remap and cSC4ModelMakerUtility::GetModelInstanceID.
int NativeShadowRenderQuality();
// A pre-built model network piece's model instances (GetModelInstances, one reference each), or -1 for any other occupant.
int NativePreBuiltModelInstances(sc4::cISC4Occupant* occupant, int zoom, int rotation, s3d::cIS3DModelInstance** out, int capacity);
std::uint32_t NativeMapShadowTexture(std::uint32_t instance, std::uint8_t& rotation, std::uint32_t flags, std::uint32_t raised);
std::uint32_t NativeModelInstanceID(sc4::cISC4Occupant* occupant, int zoom, int rotation, int state, bool flag, std::uint32_t* a, std::uint32_t* b);

void NativeTerrainHidingReport();   // kit command `terrainflags`

}  // namespace native
