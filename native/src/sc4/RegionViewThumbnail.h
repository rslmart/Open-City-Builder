// The city's region view thumbnail: the pictures a saved city file carries for the region screen (records
// {0x8a2482b9, 0x4a2482bb, 0/2/4/6} = PNG color / mask / color without overlays' layer / its mask, and the string records
// {0x2026960b, 0x4a2482bb, 1/3/5/7} naming each picture's file, "Temp.png").
//
//  * SC4WriteCityRegionViewThumbnail (i386 0x0015856e): pauses the game, puts the camera at the region view's angle (zoom 0,
//    rotation 0, magnification 0.25, aimed at the city's center), noon light, no water glare, a black background, the
//    realistic occupant filter at view level 1, then renders the city four times at the sub-pixel offsets of a 4-point
//    jitter (kJitterOffsets), each time snapping the color and, after SC4RenderRegionBorderMasks, the mask; again with the
//    view manager's layer 0xf3 pushed; averages each set of four (SC4Make4PtAntialiasedImage), makes the city's pixels opaque,
//    cuts the rows above the first one away (SC4CropImage) and writes the four pictures (SC4WriteCityRegionViewThumbnails).
//    Every setting is restored afterwards and the view drawn again (port: but see RegionPicturesOfClosingCity). Messages 0x4ab04cbe / 0x4ab04cbf frame the view change.
//    Port: with the mod "simthread" and OpenGL each version is drawn once, into four samples to a pixel that the card shades one by one and makes one
//    (BeginFourSamples); where that cannot be, and with the visual effects on (their pass reads the frame's depth), four times as above.
//    When the render fails it writes the stock pictures (SC4WriteDefaultCityRegionViewThumbnail).
//  * SC4WriteDefaultCityRegionViewThumbnail (i386 0x001578a4): the stock PNGs {0x856ddbac, 0x6a1eed2c, kARGBInstanceIds /
//    kMaskInstanceIds[city size]}.
//
// Quirks kept:
//  * SC4WriteCityRegionViewThumbnails writes the string record of the second, third and fourth picture also when that
//    picture's PNG could not be saved to the temporary file (only a failed record write stops it).
//  * The snapshot rectangle is one pixel wider than kSnapshotPixelWidths on each side, and the crop only cuts the top.
//  * The original's reentrancy counter (nReentrancyCount) is counted but never read; it is not kept.
#pragma once
#include <cstdint>

#include "gz/Buffer.h"
#include "gz/cIGZPersistDBSegment.h"
#include "gz/cIGZString.h"
#include "sc4/CameraControl.h"
#include "sc4/RegionViewImages.h"

class cISC4App;
class cISC43DRender;
class cIGZMessageServer2;
class SC4ViewUtilities;

namespace sc4 {
class cISC4View3DWin;
class cISC4ViewManager;
class cISC4LightingManager;
class cSC4City;
class cSC4RenderProperties;
class cSTETerrain;
class cSTETerrainView3D;
class IWinAnimationColorBuffer;

constexpr std::uint32_t kMsgRegionViewThumbnailBegin = 0x4ab04cbe, kMsgRegionViewThumbnailEnd = 0x4ab04cbf;

// Port (mod "simthread"): while one stands (cSC4App::DrawOldPictures, main thread only), the pictures written into `segment` are those of a city
// that is closed right after. The player's view, which goes with the city, is not put back then; what outlives the city, or is counted, is.
struct RegionPicturesOfClosingCity {
    explicit RegionPicturesOfClosingCity(const cIGZPersistDBSegment* segment) { into = segment; }
    ~RegionPicturesOfClosingCity() { into = nullptr; }
    RegionPicturesOfClosingCity(const RegionPicturesOfClosingCity&) = delete;
    static inline const cIGZPersistDBSegment* into = nullptr;
};

// The services the original reaches through the service locator.
class IRegionViewThumbnailHost : public IThumbnailBufferSource {
public:
    virtual cISC4App* App() = 0;                                  // SL::spSC4 (vslot 0x14 RunMessageServer2Pump)
    virtual cSC4City* City() = 0;                                 // SL::spCity
    virtual cISC4View3DWin* View() = 0;                           // SL::spView3D
    virtual SC4ViewUtilities* ViewUtilities() = 0;                // SL::spViewUtilities (+0x28 / +0x2c the viewport size)
    virtual cISC43DRender* Renderer() = 0;                        // SL::spRenderer
    // SL::spRenderer vslots 0x50 ForceFullRedraw / 0x54 Draw: one frame of the city view, as the view window draws it
    virtual void ForceFullRedraw() = 0;
    virtual void Draw() = 0;
    // Port (see cSC4ModelMaker::EndWholeCityLoads): the pictures are taken, the player's view may come back through the
    // background model loader; and the loader makes the view's models before the view is drawn again.
    virtual void EndWholeCityModelLoads() {}
    virtual void CoverViewWithModels() {}
    // Port (see cSC4ModelMaker::HoldViewUpdates): the view's next filter is not walked for.
    virtual void HoldModelViewUpdates(bool) {}
    // Port (SC4_PERFLOG): the graphics driver's draw calls so far.
    virtual std::uint32_t DrawCalls() { return 0; }
    // Port (mod "simthread"): gd::cHostGDriver's, for a version that is drawn once.
    virtual bool BeginFourSamples(float (&)[4][2]) { return false; }
    virtual bool ResolveFourSamples() { return false; }
    virtual void EndFourSamples() {}
    virtual cISC4LightingManager* LightingManager() = 0;          // SL::spRenderer vslot 0x24 GetLightingManager
    virtual cSC4RenderProperties* RenderProperties() = 0;         // SL::spRenderProperties
    virtual cSTETerrainView3D* TerrainView() = 0;                 // SL::TerrainView()
    virtual cSTETerrain* Terrain() = 0;                           // SL::spTerrain
    virtual cISC4ViewManager* ViewManager() = 0;                  // SL::ViewManager() (one reference)
    virtual cIGZMessageServer2* MessageServer2() = 0;             // SL::spMS2
    // SL::spGDriver QueryInterface(0xe69bfe2a) (one reference). Port: its rectangle is in the camera's pixels, as SC4RegionViewThumbnailArea's.
    virtual IWinAnimationColorBuffer* DriverColorBuffer() = 0;
};

// SC4TakeSnapshot(x, y, w, h) (i386 0x0002425c): the driver's color buffer inside the rectangle (one reference), or null.
cIGZBuffer* SC4TakeSnapshot(IRegionViewThumbnailHost& host, long x, long y, unsigned long width, unsigned long height);
// SC4RenderRegionBorderMasks (i386 0x00156df0): over the frame just drawn, the mask the region screen cuts the city out with:
// a blue clear, black where nothing was drawn, and the two outermost cell rings of the city in white / yellow.
void SC4RenderRegionBorderMasks(IRegionViewThumbnailHost& host);
// SC4WriteCityRegionViewThumbnailBitmapFile (i386 0x00156cf2): the file (under 5,000,000 bytes) as record
// {0x8a2482b9, 0x4a2482bb, instance}.
bool SC4WriteCityRegionViewThumbnailBitmapFile(cIGZPersistDBSegment* segment, const cIGZString& path, std::uint32_t instance);
// SC4WriteCityRegionViewThumbnails (i386 0x0015754e): each picture saved as a PNG to a temporary file and written with its
// name record; the last three may be null.
bool SC4WriteCityRegionViewThumbnails(cIGZPersistDBSegment* segment, cIGZBuffer* image, cIGZBuffer* mask, cIGZBuffer* image2,
                                      cIGZBuffer* mask2);
// SC4WriteDefaultCityRegionViewThumbnail (i386 0x001578a4); `citySizeType` is SL::spCity vslot 0x15c GetCitySizeType (0..2).
bool SC4WriteDefaultCityRegionViewThumbnail(cIGZPersistDBSegment* segment, int citySizeType);
// Puts the player's zoom step back after the pictures. The magnification goes last: SetZoomAndRotation sets it to 1.0 itself,
// and the closest step is zoom 4 with magnification 2.0. Port: the original has the other order (Windows 1.1.641 0x5de8e0,
// then 0x5de922), so there every save leaves the closest step one step further out. A template for the test's fake view.
template <class View>
void SC4RestoreThumbnailZoom(View& view, cSC4CameraControl& camera, int zoom, int rotation, float magnification) {
    view.SetZoomAndRotation(zoom, rotation);
    camera.SetCustomMagnification(magnification);
    camera.UpdateScrollBounds();   // SetZoomAndRotation built the scroll limits before the magnification was back
}
// SC4WriteCityRegionViewThumbnail (i386 0x0015856e).
bool SC4WriteCityRegionViewThumbnail(cIGZPersistDBSegment* segment, IRegionViewThumbnailHost& host);

}  // namespace sc4
