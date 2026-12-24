#include <typeindex>
#include <unordered_map>

#include "app/NativeSimThread.h"
#include "gz/Win.h"
#include "gz/WinProc.h"
#include "gz/cIGZMessage2.h"
#include "platform/MainSide.h"
#include "sc4/ViewInputControl.h"

namespace native {

bool IsMainSide(cIGZMessageTarget2* target) {
    if (!target) return false;
    static thread_local std::unordered_map<std::type_index, bool> known;   // asked for every listener of every message
    const auto [entry, added] = known.try_emplace(typeid(*target), false);
    if (added)
        entry->second = !dynamic_cast<platform::CitySide*>(target) &&
                        (dynamic_cast<cGZWin*>(target) || dynamic_cast<gz::cIGZWinProc*>(target) || dynamic_cast<sc4::cSC4ViewInputControl*>(target) ||
                         dynamic_cast<platform::MainSide*>(target));
    return entry->second;
}

bool TicksOnMain(cIGZMessageTarget2* target) {
    if (!IsMainSide(target)) return false;
    auto* tool = dynamic_cast<sc4::cSC4ViewInputControl*>(target);
    return !tool || !tool->TicksInStep();
}

bool TicksInTurns(cIGZMessageTarget2* target) { return TicksOnMain(target) && !dynamic_cast<platform::TicksWithoutCity*>(target); }

}  // namespace native
