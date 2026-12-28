// The region screen's region dialogs: load another region (a list of the nation's regions) and delete the current one.
// Recovered from the Mac i386 build with symbols (cSC4LoadRegionDialog 0x006fd776.., cSC4DeleteRegionDialog 0x006fd736..,
// SC4DisplayLoadRegionDialog 0x002ebbae, SC4DisplayDeleteRegionDialog 0x002ebb32) and the new-region dialog
// (cSC4NewRegionDialog 0x002eb4e2.., SC4DisplayNewRegionDialog 0x002ebc24).
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "sc4/DialogWinProcs.h"

namespace sc4 {

// The nation as the dialogs read it (cISC4Nation vslots 0x18 count, 0x1c active index, 0x2c region -> vslot 0xc name).
struct RegionDialogNation {
    std::vector<std::string> names;
    int active = 0;
};

class cSC4LoadRegionDialog final : public cSC4DialogWinProcBase {
public:
    explicit cSC4LoadRegionDialog(const RegionDialogNation& nation)
        : cSC4DialogWinProcBase(0x8a5ab1cc, 0x4a5ba0e7, 0x1000), nation_(nation) {}   // @ 0x006fd776
    void GZOnAttach() override;                                                       // @ 0x006fd940
    void GZOnOK() override;                                                           // @ 0x006fda98
    void GZOnCancel() override { EndDialog(0xffffffffu); }                            // @ 0x006fd2a4

private:
    RegionDialogNation nation_;
};

class cSC4DeleteRegionDialog final : public cSC4DialogWinProcBase {
public:
    cSC4DeleteRegionDialog() : cSC4DialogWinProcBase(0x8a5ab1ce, 0x6a5ba20c, 0) {}    // @ 0x006fd736
    void GZOnAttach() override { TranslateTokensInCaption(0x1000); }                  // @ 0x006fd924
};

// The delete-city confirmation (script 0x8a5ab1d0).
class cSC4DeleteCityDialog final : public cSC4DialogWinProcBase {
public:
    cSC4DeleteCityDialog() : cSC4DialogWinProcBase(0x8a5ab1d0, 0x8a5ab1d0, 0) {}      // @ 0x006fd6f6
};

// What the new-region dialog does with the nation: the regions' names (cISC4Nation vslot 0x2c region -> vslot 0xc) and the
// new region itself (nation vslot 0x34 AddNewRegion(name) -> its index; the region's Init (0x20), SetBaseTerrainType (0x4c)
// and Shutdown (0x24)).
class INewRegionNation {
public:
    virtual ~INewRegionNation() = default;
    virtual std::vector<std::string> RegionNames() = 0;
    // hugeSide (port, phase 14): 0, or with the 512x512 Cities mod's "512x512 tiles" box checked, every tile of the region is
    // 512 cells and the region is that many squares a side
    virtual int AddNewRegion(const cIGZString& name, std::uint32_t baseTerrainType, int hugeSide) = 0;
    // nSC4UI::GenericNotificationDialog(SC4LoadString(0x6a231eaa, 0x4a78b7e8), SC4LoadString(0x6a231eaa, 0x8a78b80e)):
    // the region name is taken
    virtual void NotifyNameInUse() = 0;
};

// The new-region dialog (script 0x8a5ab1cb / 0xea5ba0d1): the name (text 0x2000, made unique as "<name> <n>"), flat (radio
// 0x1000) or mountains (radio 0x1001); OK (0x8a5b9959) is enabled while the name is a valid file name. A taken name brings
// the notification "region name in use" and the dialog stays.
// Port (phase 14): the "512x512 tiles" check box the 512x512 Cities mod adds under the terrain buttons (app/NativeMods.cpp).
constexpr std::uint32_t kNewRegionHugeTilesId = 0x1002;
// Beside it, the region's size in squares a side: a radio group (ids kNewRegionSideId, +1, +2), enabled with the box checked.
constexpr std::uint32_t kNewRegionSideId = 0x1003;
constexpr int kNewRegionSides[] = {32, 48, 64};

class cSC4NewRegionDialog final : public cSC4DialogWinProcBase {
public:
    explicit cSC4NewRegionDialog(INewRegionNation* nation)
        : cSC4DialogWinProcBase(0x8a5ab1cb, 0xea5ba0d1, 0x2000), nation_(nation) {}   // @ 0x006fd7b6
    void GZOnAttach() override;                                                       // @ 0x002ec1a6
    void GZOnOK() override;                                                           // @ 0x002ebf1c
    void GZOnCancel() override { EndDialog(0xffffffffu); }                            // @ 0x002eb4e2
    bool GZOnButtonActivate(std::uint32_t id) override;                               // @ 0x002ebe66
    bool DoWinProcMessage(cIGZWin* window, cGZMessage& message) override;             // @ 0x002ec16a
    bool NameConflicts(const cIGZString& name);                                       // @ 0x002eb51a (case-insensitive)

private:
    void EnableControls();                                                            // @ 0x002ec0be
    INewRegionNation* nation_;
    bool hugeTiles_ = false;   // port (phase 14): the 512x512 tiles box
    int side_ = kNewRegionSides[0];   // port: the size chosen beside it
};

// The import-city dialog's sources: every region's cities (cISC4Region vslot 0x44 GetAllCities, the other regions Init / Shutdown
// around it) and, last, the cities in the nation's download folder (cSC4Region::LoadCitiesFromDirectory, region index -1, the
// city's file path kept). A city's grid size is (1 << size code) in both directions (cISC4RegionalCity vslot 0x1c).
struct ImportCitySource {
    std::string name;      // cISC4RegionalCity vslot 0x84
    int x = 0, z = 0;      // vslot 0x14 (its tile in the region)
    int width = 0, height = 0;
    std::string path;      // vslot 0x7c, for a downloaded city only
};
struct ImportCityGroup {
    std::string name;      // the region's name (cISC4Region vslot 0xc); "Downloads" (string 0x2a8f9a7d) for the folder
    int regionIndex = -1;  // -1: the download folder
    std::vector<ImportCitySource> cities;
};
struct ImportCityChoice {
    int regionIndex = -1;
    int x = 0, z = 0;
    std::string path;      // set for a downloaded city
};

// The import-city dialog (script 0x8a5ab1cd / window 0x0a5ba192, i386 cSC4ImportCityDialog 0x002eba76..): the tree view 0x1000
// lists each source as a node with the folder icons (0x1441624a / 0x1441624b) and, under it, its cities of the tile's size
// with the city icon (0x1441624c); the caption 0x2000 / 0x2001 / 0x2002 for a 1 / 2 / 4 cell tile shows. OK takes the selected
// city (no city selected: the dialog answers 0).
class cSC4ImportCityDialog final : public cSC4DialogWinProcBase {
public:
    cSC4ImportCityDialog(int width, int height, std::vector<ImportCityGroup> groups)
        : cSC4DialogWinProcBase(0x8a5ab1cd, 0x0a5ba192, 0x1000), width_(width), height_(height), groups_(std::move(groups)) {}
    void GZOnAttach() override;                                                       // @ 0x002ec39c
    void GZOnOK() override;                                                           // @ 0x002ec946
    void GZOnCancel() override { EndDialog(0); }                                      // @ 0x002eb4fe
    const ImportCityChoice& Choice() const { return choice_; }

private:
    struct CityEntry {   // the tree node's user data (i386 CityEntry: region index, x, z, then the path)
        ImportCityChoice choice;
    };
    int width_, height_;
    std::vector<ImportCityGroup> groups_;
    std::vector<std::unique_ptr<CityEntry>> entries_;
    ImportCityChoice choice_;
};

// True with the chosen city (SC4DisplayImportCityDialog @ 0x002ebc9a).
bool SC4DisplayImportCityDialog(cIGZWin* parent, int width, int height, std::vector<ImportCityGroup> groups, ImportCityChoice& choice);

// The selected region's index, or -1 (cancelled).
int SC4DisplayLoadRegionDialog(cIGZWin* parent, const RegionDialogNation& nation);
// True when the player confirmed.
bool SC4DisplayDeleteRegionDialog(cIGZWin* parent);
// True when the player confirmed (SC4DisplayDeleteCityDialog @ 0x002eb9fa).
bool SC4DisplayDeleteCityDialog(cIGZWin* parent);
// The new region's index, or -1 (cancelled).
int SC4DisplayNewRegionDialog(cIGZWin* parent, INewRegionNation* nation);

}  // namespace sc4
