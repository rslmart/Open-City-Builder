// The parts of the city view's host (NativeView3DWinHost.cpp) that need no city: here, apart from the rest of the application,
// a test can link them.
#pragma once
#include <cstdint>

#include "gz/RZServices.h"
#include "gz/cIGZString.h"
#include "sc4/SC4Utilities.h"

namespace native {

// RZ::LM() vslot 0x128 with language 0: the utility of the game's language.
inline cIGZLanguageUtility* GameLanguageUtility() {
    cIGZLanguageManager* languages = RZ::LM();
    return languages ? languages->GetLanguageUtility(0) : nullptr;
}

// The utility's vslot 0x90: the number with the language's thousands separator.
inline void FormatLanguageNumber(std::int64_t value, cIGZString& out) {
    if (cIGZLanguageUtility* utility = GameLanguageUtility()) utility->MakeNumberString(value, out);
}

// The toolbar's texts, in the game's language.
template <class Host> class ViewTextHost : public Host {
public:
    void FormatNumber(std::int64_t value, cIGZString& out) override { FormatLanguageNumber(value, out); }   // UpdatePopulation 0x100788036
    // UpdateBudget 0x10078882c, RenderCostIndicator 0x100791979
    void MakeMoneyString(std::int64_t value, cIGZString& out) override { sc4::SC4MakeMoneyString(value, out); }
    // UpdateSimulationClock (0x100787f42, Windows 0x007ea7b1): the language utility's vslot 0x50 with format 0, "1/1/00".
    void FormatDate(int day, int month, int year, cIGZString& out) override {
        if (cIGZLanguageUtility* utility = GameLanguageUtility())
            utility->MakeDateString(static_cast<std::uint32_t>(month), static_cast<std::uint32_t>(day), static_cast<std::uint32_t>(year), out,
                                    cIGZLanguageUtility::kDateNumeric);
    }
};

}  // namespace native
