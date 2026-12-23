// The parts of the city view's and the advisor popups' hosts (NativeView3DWinHost.cpp) that need no city: here, apart from the
// rest of the application, a test can link them.
#pragma once
#include <cstdint>

#include "gz/RZServices.h"
#include "gz/cIGZString.h"

namespace native {

// RZ::LM() vslot 0x128 with language 0: the utility of the game's language.
inline cIGZLanguageUtility* GameLanguageUtility() {
    cIGZLanguageManager* languages = RZ::LM();
    return languages ? languages->GetLanguageUtility(0) : nullptr;
}

// The toolbar's texts, in the game's language.
template <class Host> class ViewTextHost : public Host {
public:
    // UpdateSimulationClock (0x100787f42, Windows 0x007ea7b1): the language utility's vslot 0x50 with format 0, "1/1/00".
    void FormatDate(int day, int month, int year, cIGZString& out) override {
        if (cIGZLanguageUtility* utility = GameLanguageUtility())
            utility->MakeDateString(static_cast<std::uint32_t>(month), static_cast<std::uint32_t>(day), static_cast<std::uint32_t>(year), out,
                                    cIGZLanguageUtility::kDateNumeric);
    }
};

}  // namespace native
