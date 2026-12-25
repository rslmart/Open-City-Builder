// Port (OCB-P5, built-in mod "simthread"): an advice as a window shows it without the city, a copy of what it said when the city's owner wrote it
// down. Only the main thread reads and counts a copy once it is handed over. It keeps the city's advice counted; what needs the city (the
// count, a flag that the player's click sets) is done at once where the caller has the city, else it goes to the city's queue.
#pragma once
#include <cstdio>
#include <functional>
#include <list>
#include <string>

#include "gz/cIGZMessage2.h"
#include "platform/ToolEvents.h"
#include "rz/cRZAutoRefCount.h"
#include "rz/cRZString.h"
#include "rz/cRZUnknown.h"
#include "sc4/Advice.h"
#include "sc4/Advisor.h"
#include "sc4/FittedName.h"

namespace sc4 {

class cShownAdvice final : public cRZUnknown, public cISC4Advice {
public:
    static bool Used() { return platform::CitySimThreadMode() == platform::SimThreadMode::Normal; }
    // With the city: the advice as it stands, written down. Without the thread, or for a copy: the advice itself.
    static cRZAutoRefCount<cISC4Advice> Of(cISC4Advice* advice) {
        if (advice && Used() && !dynamic_cast<cShownAdvice*>(advice)) advice = new cShownAdvice(advice);
        return cRZAutoRefCount<cISC4Advice>(advice);
    }
    // The city's advice behind a copy, anything else as it is: what tells two apart, and what is handed to the city's side.
    static cISC4Advice* Real(cISC4Advice* advice) {
        const auto* copy = dynamic_cast<const cShownAdvice*>(advice);
        return copy ? copy->real_ : advice;
    }
    // A later copy of the same advice: the one that is kept says what it says.
    void Take(const cShownAdvice& later) {
        flags_ = later.flags_, mood_ = later.mood_, priority_ = later.priority_, advisor_ = later.advisor_;
        title_ = later.title_, message_ = later.message_;
    }

    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != kGZIID_cISC4Advice) return cRZUnknown::QueryInterface(iid, out);
        *out = static_cast<cISC4Advice*>(this);
        AddRef();
        return true;
    }
    std::uint32_t AddRef() override { return cRZUnknown::AddRef(); }
    std::uint32_t Release() override { return cRZUnknown::Release(); }

    int GetMood() const override { return mood_; }
    int GetPriority() const override { return priority_; }
    int GetAdvisorID() const override { return advisor_; }
    bool CheckFlags(int flags) const override { return (flags_ & flags) == flags; }
    bool IsCurrent() const override { return CheckFlags(kAdviceFlagCurrent); }
    const cIGZString& GetTextTitle() const override { return CutMarkedNames(title_); }
    const cIGZString& GetTextMessage() const override { return CutMarkedNames(message_); }
    bool SetFlags(int flags, bool on) override {
        flags_ = on ? flags_ | flags : flags_ & ~flags;
        platform::CityCall([real = real_, flags, on] { real->SetFlags(flags, on); });
        return true;
    }

    // What no window asks of an advice it was sent.
    bool Init(int) override { return false; }
    bool Shutdown() override { return false; }
    bool Clone(cISC4Advice**) override { return false; }
    bool GetTrigger() const override { return false; }
    cIGZString& GetTriggerString() override { return none_; }
    int GetGUID() const override { return 0; }
    void SetAdvisorID(int) override {}
    int GetSessionID() const override { return 0; }
    int GetFrequencyInDays() const override { return 0; }
    int GetTimeOutInDays() const override { return 0; }
    std::uint32_t GetTextTitleGUID() const override { return 0; }
    std::uint32_t GetTextMessageGUID() const override { return 0; }
    bool DoLink(const cIGZString&) override { return false; }
    void NotifyGlobalEffectTriggerChanged() override {}
    bool SetEventSubject(cISC4AdviceSubject*) override { return false; }
    cISC4AdviceSubject* GetEventSubject() override { return nullptr; }
    int GetEventID() override { return 0; }
    int GetCommandID() override { return 0; }
    bool UpdateText() override { return false; }

private:
    explicit cShownAdvice(cISC4Advice* real)
        : real_(real), mood_(real->GetMood()), priority_(real->GetPriority()), advisor_(real->GetAdvisorID()), title_(real->GetTextTitle()),
          message_(real->GetTextMessage()) {
        real_->AddRef();
        for (unsigned bit = 0; bit < 31; ++bit)
            if (real_->CheckFlags(1 << bit)) flags_ |= 1 << bit;
    }
    ~cShownAdvice() override { platform::LetGoWithCity(real_); }   // behind the calls that name it

    cISC4Advice* const real_;
    int flags_ = 0, mood_, priority_, advisor_;
    mutable cRZString title_, message_;   // the names in them are cut when a window asks (sc4/FittedName.h)
    cRZString none_;
};

// The listed copy of this advice takes what it says now; false: none, or without the thread, where the city's own object says it.
inline bool TakeLater(const std::list<cRZAutoRefCount<cISC4Advice>>& listed, cISC4Advice* advice) {
    if (!cShownAdvice::Used()) return false;
    const auto later = cShownAdvice::Of(advice);
    for (const auto& entry : listed) {
        if (cShownAdvice::Real(entry.get()) != cShownAdvice::Real(later.get())) continue;
        static_cast<cShownAdvice*>(entry.get())->Take(*static_cast<const cShownAdvice*>(later.get()));
        return true;
    }
    return false;
}

// A click on "sc4://advice/REST": `follow` is the advisor system's DoLink(REST), which needs the city. Where the city must be asked for, it is
// made as a write and the answer is the parse's (cSC4AdvisorSystem::DoLink takes a link that starts with two hex words), given at once.
inline bool FollowAdviceLink(const std::string& rest, std::function<bool(const std::string&)> follow) {
    if (platform::CityCallsAtOnce() || platform::OnSimThread()) return follow(rest);
    unsigned type = 0, id = 0;
    if (std::sscanf(rest.c_str(), "%08x%08x", &type, &id) != 2) return false;
    platform::CityCall([rest, follow = std::move(follow)] { follow(rest); });
    return true;
}

// cGZMessageServer2's copy of a message that a window hears without the city: what the windows show of its object.
inline void CopyAdviceForWindows(cIGZMessage2Standard& from, cIGZMessage2Standard& copy) {
    cIGZUnknown* object = from.GetIGZUnknown();
    void* out = nullptr;
    if (object && object->QueryInterface(kGZIID_cISC4Advice, &out) && out) {
        auto* advice = static_cast<cISC4Advice*>(out);
        copy.SetIGZUnknown(cShownAdvice::Of(advice).get());
        advice->Release();
    } else if (object && from.GetType() == kAdvisorNotificationUnloaded && object->QueryInterface(kGZIID_cISC4Advisor, &out) && out) {
        auto* advisor = static_cast<cISC4Advisor*>(out);
        copy.SetData1(static_cast<std::uint32_t>(advisor->GetID()));   // which advisor's advices go
        advisor->Release();
    }
}

}  // namespace sc4
