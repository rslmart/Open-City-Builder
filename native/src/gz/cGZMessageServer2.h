// cGZMessageServer2 — the game's message bus (24 functions, 0x100053a1a..0x1000556be, service id 0x04fa845b priority
// 5,000,000, iid 0x652294c7). Listeners register for a message type (0 = every type); MessageSend delivers at
// once, MessagePost queues the message and OnTick drains the queue; GeneralMessagePostToTarget queues a message for
// one specific target. Layout: +0x30 / +0x40 / +0x50 recursive locks (notification table / queue / general posts),
// +0x60 the queue, +0xa8 messages delivered so far, +0xb0 "always clear the queue on a tick" (default on), +0xb4
// the notification table is being walked, +0xb8 additions / removals deferred while it is walked, +0xd0 the table,
// +0x100 general posts (+0xf8 their delivery counter).
// MessageSend gathers the listeners of the type, then of type 0, under the lock and calls them after releasing it.
// A notification added or removed while the table is walked is deferred and applied when the walk ends.
#pragma once
#include <algorithm>
#include <atomic>
#include <map>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "gz/cGZMessageQueue2.h"
#include "gz/cIGZMessage2.h"
#include "platform/MainSide.h"
#include "platform/WaitProbe.h"
#include "rz/cRZAutoRefCount.h"
#include "rz/cRZSystemService.h"

constexpr std::uint32_t kGZSID_cGZMessageServer2 = 0x04fa845b;
constexpr std::int32_t kGZMessageServer2Priority = 5000000;

// RZGetFramework() vslots 0x48 / 0x50: the message server asks to be ticked / not ticked any more.
class IMessageServerFramework {
public:
    virtual ~IMessageServerFramework() = default;
    virtual void AddTickClient(cIGZSystemService* service) = 0;
    virtual void RemoveTickClient(cIGZSystemService* service) = 0;
};
void SetMessageServerFramework(IMessageServerFramework* framework);
IMessageServerFramework* GetMessageServerFramework();

class cGZMessageServer2 final : public cIGZMessageServer2, public cRZSystemService {
public:
    cGZMessageServer2() : cRZSystemService(kGZSID_cGZMessageServer2, kGZMessageServer2Priority) {}
    ~cGZMessageServer2() override;

    bool QueryInterface(std::uint32_t iid, void** out) override;
    std::uint32_t AddRef() override { return cRZSystemService::AddRef(); }
    std::uint32_t Release() override { return cRZSystemService::Release(); }
    bool Init() override;
    bool Shutdown() override;

    bool MessageSend(cIGZMessage2* message) override { return MessageSendTo(message, nullptr); }
    // Port: as MessageSend, to the listeners the test picks (null: all). One that it leaves out does not hear it later either: the test is kept with
    // what waits (SendFree), so it holds by value what it asks.
    bool MessageSendTo(cIGZMessage2* message, const std::function<bool(cIGZMessageTarget2*)>& picks);
    // Port (built-in mod "simthread"): the main thread's listeners (windows and the like, by this test) hear what another thread
    // delivers (the simulation's) when the main thread calls SendFree, once a frame: they get copies, and need no city for them. The others
    // hear it at once, as before, and what the main thread delivers reaches everybody at once. Null (the mod off, lockstep): everybody at once.
    // `carry` (may be null) puts what the windows show of a message's object into the copy.
    using Carry = void (*)(cIGZMessage2Standard& from, cIGZMessage2Standard& copy);
    void HoldForWindows(bool (*isWindow)(cIGZMessageTarget2*), Carry carry = nullptr);
    // The simulation thread lets the copies go when the figures that the windows show are published. The main thread delivers those in every
    // frame; all: with the city, whose figures are then the newest.
    void ReleaseFree();
    void SendFree(bool all = false);
    void DropFree();   // the city view goes: what it would have heard goes with it
    bool MessagePost(cIGZMessage2* message, bool toFront) override;
    bool AddNotification(cIGZMessageTarget2* target, std::uint32_t messageType) override;
    bool RemoveNotification(cIGZMessageTarget2* target, std::uint32_t messageType) override;
    bool GeneralMessagePostToTarget(cIGZMessage2* message, cIGZMessageTarget2* target) override;
    bool CancelGeneralMessagePostsToTarget(cIGZMessageTarget2* target) override;
    bool OnTick(std::uint32_t elapsedMs) override;
    std::uint32_t GetMessageQueueSize() override;
    void SetAlwaysClearQueueOnTick(bool value) override { alwaysClearQueue_ = value; }
    std::uint32_t GetRefCount() const override { return const_cast<cGZMessageServer2*>(this)->cRZUnknown::RefCount(); }
    bool CreateMessage(std::uint32_t type, std::uint32_t iid, void** out) override;

    void DoDelayedNotificationAdditionsAndRemovals();
    void DoDelayedNotificationAdditionsAndRemovalsImmediately();
    void SendGeneralMessages();

    // SC4_PERFLOG bookkeeping (cGZMessageServer2.cpp)
    struct PerfTotals { std::uint32_t count = 0; double ms = 0.0; };
    static std::map<std::pair<std::uint32_t, const char*>, PerfTotals>& PerfByType() {
        static thread_local std::map<std::pair<std::uint32_t, const char*>, PerfTotals> totals;   // the pump's own thread
        return totals;
    }
    void NotePerfTotals(double tickMs);

private:
    using Need = platform::ListenerNeeds::Need;
    struct DelayedAddOrRemove {
        bool add;
        cRZAutoRefCount<cIGZMessageTarget2> target;
        std::uint32_t messageType;
    };
    struct GeneralMessageTargetInfo {
        cRZAutoRefCount<cIGZMessageTarget2> target;
        cRZAutoRefCount<cIGZMessage2> message;
        std::function<bool(cIGZMessageTarget2*)> picks = {};   // free_ only: MessageSendTo's
    };
    // A registered listener, with its side as found when it registered (HoldForWindows): nothing is classified on delivery.
    struct Listener {
        cRZAutoRefCount<cIGZMessageTarget2> target;
        bool window = false;                           // the main thread's
        const platform::ListenerNeeds* needs = nullptr;    // ... and what it says it needs
    };
    using TargetList = std::list<Listener>;
    enum class To { All, OthersThanWindows, Free };   // Free: the windows, with their copy

    bool Waits(cIGZMessageTarget2* target) const;   // what this thread has for it is the main thread's to deliver
    bool Deliver(cIGZMessage2* message, const std::function<bool(cIGZMessageTarget2*)>& picks, To to);
    static Need AskNeed(const platform::ListenerNeeds* needs, cIGZMessageTarget2* target, cIGZMessage2* message);
    void Side(Listener& listener) const;

    void AddNow(cIGZMessageTarget2* target, std::uint32_t messageType);
    void RemoveNow(cIGZMessageTarget2* target, std::uint32_t messageType);

    mutable platform::CountedMutex<std::recursive_mutex, platform::CountedLockId::Messages> notificationLock_;
    friend struct platform::CountedLocksTest;
    platform::CountedMutex<std::recursive_mutex, platform::CountedLockId::Posts> queueLock_;
    platform::CountedMutex<std::recursive_mutex, platform::CountedLockId::General> generalLock_;
    cGZMessageQueue2 queue_;
    std::uint64_t delivered_ = 0;
    bool alwaysClearQueue_ = true;
    int walking_ = 0;
    std::list<DelayedAddOrRemove> delayed_;
    std::unordered_map<std::uint32_t, TargetList> table_;
    // A send from another thread, or a free one, asks windows what they need without the lock and with no reference: one that is removed
    // meanwhile is kept until the side that removed it, whose counter it has, lets it go: the main thread its windows (SendFree), the city's
    // owner its tools (ReleaseFree).
    int asking_ = 0;
    std::vector<cRZAutoRefCount<cIGZMessageTarget2>> retired_, retiredCity_;   // the first: the main thread only
    std::deque<GeneralMessageTargetInfo> general_;
    int generalCounter_ = 0;
    bool (*isWindow_)(cIGZMessageTarget2*) = nullptr;
    Carry carry_ = nullptr;
    std::deque<GeneralMessageTargetInfo> free_;   // no target: the listeners of its type, else posted to it alone; the first released_ may be delivered. Under notificationLock_
    std::atomic<std::size_t> released_ = 0;       // set under the lock; SendFree looks at it without
};
