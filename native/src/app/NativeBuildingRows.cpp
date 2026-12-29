// The rows of the palettes of buildings and earned vehicles.
#include "app/NativePlaceLot.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "app/NativeBuildingDevelopment.h"
#include "app/NativeCity.h"
#include "gz/cGZPersistResourceKey.h"
#include "platform/PerfLog.h"
#include "sc4/CitySituationManager.h"
#include "sc4/CivicBuildingSimulator.h"
#include "sc4/CommonIIDs.h"
#include "sc4/Exemplar.h"
#include "sc4/LotConfigurationManager.h"
#include "sc4/SC4UI.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/SLString.h"
#include "sc4/ServiceLocator.h"
#include "sc4/StringDetokenizer.h"
#include "sc4/Submenus.h"
#include "sc4/TrafficSimulator.h"
#include "sc4/View3DWin.h"
#include "sc4/cSC4City.h"

namespace native {
namespace {
using namespace sc4;

template <class T> T* Component(CityComponent c, std::uint32_t clsid) {
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(c) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    T* out = serializable->GetGZCLSID() == clsid ? static_cast<T*>(serializable) : nullptr;
    serializable->Release();
    return out;
}
// A component wrapped around a plain class (no GZCOM interfaces of its own).
template <class T> T* Plain(CityComponent c) {
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(c) : nullptr;
    void* raw = nullptr;
    return object && object->QueryInterface(kGZIID_PlainObject, &raw) ? static_cast<T*>(raw) : nullptr;
}

constexpr std::uint32_t kPropOccupantGroups = 0xaa1dd396;
constexpr std::uint32_t kPropLotConfiguration = 0xea260589;   // the lot the building is plopped on
constexpr std::uint32_t kPropUserVisibleName = 0x8a416a99;
constexpr std::uint32_t kPropItemName = 0x899afbad;
constexpr std::uint32_t kPropItemDescriptionKey = 0xca416ab5;
constexpr std::uint32_t kPropItemDescription = 0x8a2602a9;
constexpr std::uint32_t kPropExemplarName = 0x20;
constexpr std::uint32_t kPropItemCost = 0x49cac341;
constexpr std::uint32_t kPropConditional = 0xea3209f8;        // a reward: shown only while its status allows it
constexpr std::uint32_t kPropItemIcon = 0x8a2602b8;
constexpr std::uint32_t kPropItemOrder = 0x8a2602b9;
constexpr std::uint32_t kPropFerryType = 0x0bd86fd3;

bool AnyIn(const std::vector<std::uint32_t>& values, const std::set<std::uint32_t>& set) {
    for (std::uint32_t v : values) if (set.count(v)) return true;
    return false;
}

}  // namespace

std::vector<BuildingRow> BuildingRows(const std::set<std::uint32_t>& include, const std::set<std::uint32_t>& exclude, bool rewardsUnlocked,
                                      const sc4::submenus::Request& request, std::uint32_t only) {
    const double began = platform::PerfNowMs();   // the city's owner makes no step meanwhile
    std::vector<BuildingRow> rows;
    auto* civic = Component<cSC4CivicBuildingSimulator>(CityComponent::CivicBuildingSimulator, kGZCLSID_cSC4CivicBuildingSimulator);
    auto* lots = Plain<cSC4LotConfigurationManager>(CityComponent::LotConfigurationManager);
    auto* traffic = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator, kGZCLSID_cSC4TrafficSimulator);
    cIGZPersistResourceManager* manager = SL::RM();
    if (!manager) return rows;

    auto* detokenizer = new cSCStringDetokenizer();
    detokenizer->AddRef();
    int rewardsListed = 0, rewardsEnabled = 0;   // SC4_DEBUG: the menu's reward items
    std::vector<std::uint32_t> types;
    only ? types.push_back(only) : NativeAllBuildingTypes(types);
    for (std::uint32_t type : types) {
        const BuildingProfile* profile = NativeBuildingProfile(type);
        if (!profile || (profile->categoryFlags & 7) != 0) continue;   // R / C / I buildings grow, they are not plopped
        cGZPersistResourceKey key{};
        if (!NativeBuildingKeyFromType(type, key)) continue;
        cISCResExemplar* exemplar = nullptr;
        if (!manager->GetResource(key, kGZIID_cISCResExemplar, reinterpret_cast<void**>(&exemplar), 0, nullptr) || !exemplar) continue;
        cISCPropertyHolder* holder = exemplar->AsISCPropertyHolder();
        // Shown when one occupant group is included and none is excluded. memo.submenus.dll (Windows 007f0073) decides first
        // where its submenus and rules place the building, the occupant groups only when they leave it open.
        std::vector<std::uint32_t> groups;
        const int inMenu = !sc4::submenus::On() ? 2 : !only ? sc4::submenus::BuildingInMenu(holder, request) : sc4::submenus::InAnyMenu(holder) ? 1 : 2;
        const bool listed = inMenu == 1 || (inMenu == 2 && cSCPropertyHelp::GetPropertyValue(holder, kPropOccupantGroups, groups) &&
                                            AnyIn(groups, include) && !AnyIn(groups, exclude));
        std::uint32_t lot = 0;
        if (listed) cSCPropertyHelp::GetPropertyValue(holder, kPropLotConfiguration, lot);
        if (lot != 0 && (!lots || !lots->GetLotConfiguration(lot))) lot = 0;
        if (lot == 0) {
            exemplar->Release();
            continue;
        }
        cRZString name, description;
        detokenizer->AddUnknownTokenReplacementMethod(&nSC4UI::PropertyTokenReplacementFunction, holder, true);
        if (!nSC4UI::Host()->LoadExemplarString(name, holder, kPropUserVisibleName, detokenizer) &&
            !cSCPropertyHelp::GetPropertyValue(holder, kPropItemName, name))
            cSCPropertyHelp::GetPropertyValue(holder, kPropExemplarName, name);
        if (!nSC4UI::Host()->LoadExemplarString(description, holder, kPropItemDescriptionKey, detokenizer) &&
            !cSCPropertyHelp::GetPropertyValue(holder, kPropItemDescription, description))
            cSCPropertyHelp::GetPropertyValue(holder, kPropExemplarName, description);
        detokenizer->AddUnknownTokenReplacementMethod(&nSC4UI::PropertyTokenReplacementFunction, holder, false);
        if (name.Strlen() == 0 || description.Strlen() == 0) {
            exemplar->Release();
            continue;
        }
        cGZPersistResourceKey own{};
        exemplar->GetKey(own);
        std::uint32_t cost = 0, icon = 0x144161ec, exclusion = 0;
        bool conditional = false;
        cSCPropertyHelp::GetPropertyValue(holder, kPropItemCost, cost);
        cSCPropertyHelp::GetPropertyValue(holder, kPropConditional, conditional);
        cSCPropertyHelp::GetPropertyValue(holder, kPropItemIcon, icon);
        if (sc4::submenus::On()) icon = sc4::submenus::IconOrMissing(icon);   // 007f036a: a missing icon shows the missing thumb

        // A unique building that already stands is greyed out with the reason in its tooltip.
        bool enabled = true;
        if (cSCPropertyHelp::GetPropertyValue(holder, kCivicPropertyExclusionId, exclusion) && civic && civic->IsBuildingExcluded(exclusion)) {
            description.AppendChars("\n\n", 2);
            cSLString reason(cGZPersistResourceKey{0x2026960b, 0x6a231eaa, 0x0a765619}, true);
            description.AppendString(reason);
            enabled = false;
        }
        bool shown = true;
        bool ferryCheck = enabled;
        if (conditional && enabled) {
            // A reward: its conditional status (by exemplar instance) says whether it is offered and whether it is hidden.
            cISC4CivicBuildingSimulator::ConditionalBuildingStatus* status = civic ? civic->GetConditionalBuildingStatus(own.instance) : nullptr;
            if (!status) {
                enabled = false;
            } else if (status->state & 2) {
                enabled = true;
            } else {
                description.AppendChars("\n\n", 2);
                description.AppendString(status->text);
                enabled = false;
            }
            shown = !status || (status->state & 1) == 0 || (sc4::submenus::On() && sc4::submenus::UnhideInSubmenu(holder, request));   // 007f0493
            ferryCheck = enabled;
            if (rewardsUnlocked) shown = ferryCheck = true;
        } else if (conditional) {
            ferryCheck = false;   // an excluded reward is listed, greyed out
        }
        if (ferryCheck) {
            // A ferry terminal is offered while fewer than 16 of its type stand.
            std::uint8_t ferry = 0;
            enabled = !(holder->HasProperty(kPropFerryType) && cSCPropertyHelp::GetPropertyValue(holder, kPropFerryType, ferry) && traffic &&
                        ferry < 3 && traffic->GetFerryTerminalCount(ferry) > 15);
        }
        if (shown) {
            std::uint32_t order = 0;
            cSCPropertyHelp::GetPropertyValue(holder, kPropItemOrder, order);
            if (conditional) { ++rewardsListed; if (enabled) ++rewardsEnabled; }
            rows.push_back({.order = static_cast<int>(order * 0x10000 + cost), .id = lot, .icon = icon, .cost = cost,
                            .name = std::string(name.Data(), name.Strlen()), .description = std::string(description.Data(), description.Strlen()),
                            .enabled = enabled});
        }
        exemplar->Release();
    }
    detokenizer->Release();
    platform::PerfNote("building menu: %.1f ms, %zu types, %zu rows", platform::PerfNowMs() - began, types.size(), rows.size());
    if (rewardsListed && std::getenv("SC4_DEBUG")) std::fprintf(stderr, "building menu: %d rewards listed, %d enabled\n", rewardsListed, rewardsEnabled);
    return rows;
}

// i386 0x0052108e. Per record of the manager's GetExemplarData (vslot 0x70, 100-byte i386 records: +0x28 the exemplar, +0x60 the
// default group): the exemplar's holder must have 0x8bbd735e; name = SC4LoadExemplarString(0x8a416a99) else 0x899afbad else 0x20,
// description = SC4LoadExemplarString(0xca416ab5) else 0x8a2602a9 else 0x20 (no detokenizer); a record without a name is skipped.
// Icon: property 0xabe1af70 when the situation manager's IsSituationAvailable(group) (vslot 0x50), else 0x8a2602b8 (default
// 0x144161ec), PNG {0x856ddbac, 0x6a386d26, icon} with magenta transparent; order 0x8a2602b9 (default 0) is the map key.
// GetSourceBuildingCountForAutomataGroup(group) (vslot 0x94) != 0 enables the item and clears its description.
std::vector<BuildingRow> VehicleRows(cIGZUnknown* manager) {
    std::vector<BuildingRow> rows;
    cSC4CitySituationManager* situations = HostCitySituations();
    std::vector<NativeAutomataRecord> records;
    if (!situations || !NativeAutomataRecordsOf(manager, records)) return rows;
    static const bool trace = std::getenv("SC4_CATALOGDEBUG") != nullptr;
    for (const NativeAutomataRecord& record : records) {
        if (!record.exemplar) continue;
        cISCPropertyHolder* holder = record.exemplar->AsISCPropertyHolder();
        cGZPersistResourceKey own{};
        record.exemplar->GetKey(own);
        if (!holder || !holder->HasProperty(0x8bbd735e)) continue;
        cRZString name, description;
        if (!nSC4UI::Host()->LoadExemplarString(name, holder, kPropUserVisibleName, nullptr) &&
            !cSCPropertyHelp::GetPropertyValue(holder, kPropItemName, name))
            cSCPropertyHelp::GetPropertyValue(holder, kPropExemplarName, name);
        if (!nSC4UI::Host()->LoadExemplarString(description, holder, kPropItemDescriptionKey, nullptr) &&
            !cSCPropertyHelp::GetPropertyValue(holder, kPropItemDescription, description))
            cSCPropertyHelp::GetPropertyValue(holder, kPropExemplarName, description);
        if (name.Strlen() == 0) continue;
        std::uint32_t icon = 0x144161ec;
        const bool available = situations->IsSituationAvailable(record.defaultGroup);
        cSCPropertyHelp::GetPropertyValue(holder, available ? 0xabe1af70u : kPropItemIcon, icon);
        const std::uint32_t sources = record.sourceBuildings;
        std::uint32_t order = 0;
        cSCPropertyHelp::GetPropertyValue(holder, kPropItemOrder, order);
        if (trace)
            std::printf("catalog: earned vehicle %08x group %08x \"%s\" available %d sources %u icon %08x order %u\n", own.instance,
                        record.defaultGroup, name.ToChar(), available ? 1 : 0, sources, icon, order);
        rows.push_back({.order = static_cast<int>(order), .id = own.instance, .icon = icon, .name = std::string(name.Data(), name.Strlen()),
                        .description = std::string(description.Data(), sources != 0 ? 0 : description.Strlen()), .enabled = sources != 0});
    }
    return rows;
}

}  // namespace native
