#include "platform/PerfLog.h"
#include <cstdio>
#include <map>
#include <typeinfo>
#include "gz/cGZMessageServer2.h"

#include <algorithm>

#include "gz/GZCOM.h"
#include "platform/CityLock.h"
#include "platform/MainSide.h"
#include "rz/cRZMessage2Standard.h"

static IMessageServerFramework* g_framework = nullptr;
void SetMessageServerFramework(IMessageServerFramework* framework) { g_framework = framework; }
IMessageServerFramework* GetMessageServerFramework() { return g_framework; }

cGZMessageServer2::~cGZMessageServer2() {
    std::lock_guard guard(notificationLock_);
    walking_ = 0;
    // Releases every listener reference. The table is moved out first: a listener whose last reference goes here can shut down
    // and remove its own notifications, which must find an empty table, not the one being destroyed. Same for delayed_.
    std::unordered_map<std::uint32_t, TargetList> table;
    table.swap(table_);
    std::list<DelayedAddOrRemove> delayed;
    delayed.swap(delayed_);
    std::vector<cRZAutoRefCount<cIGZMessageTarget2>> retired;
    retired.swap(retired_);
    std::vector<cRZAutoRefCount<cIGZMessageTarget2>> retiredCity;
    retiredCity.swap(retiredCity_);
    table.clear();
    delayed.clear();
    retired.clear();
}

bool cGZMessageServer2::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cIGZMessageServer2) {
        *out = static_cast<cIGZMessageServer2*>(this);
        AddRef();
        return true;
    }
    return cRZSystemService::QueryInterface(iid, out);
}

bool cGZMessageServer2::Init() {
    if (g_framework) g_framework->AddTickClient(this);
    return true;
}

bool cGZMessageServer2::Shutdown() {
    if (g_framework) g_framework->RemoveTickClient(this);
    return true;
}

// ---- sending ------------------------------------------------------------------------------------------

bool cGZMessageServer2::MessageSendTo(cIGZMessage2* message, const std::function<bool(cIGZMessageTarget2*)>& picks) {
    return Deliver(message, picks, isWindow_ && !platform::OnMainThread() ? To::OthersThanWindows : To::All);
}

// The message as another thread may keep it: its type and numbers. (The sender may use its own again, and its text and object are the city's;
// what a window shows of an object is put in by HoldForWindows' `carry`.)
static cRZAutoRefCount<cIGZMessage2> NumbersOf(cIGZMessage2* message, cGZMessageServer2::Carry carry) {
    auto* from = static_cast<cIGZMessage2Standard*>(message);
    auto* copy = new cRZMessage2Standard;
    copy->SetType(from->GetType());
    if (from->GetHasData1()) copy->SetData1(from->GetData1());
    if (from->GetHasData2()) copy->SetData2(from->GetData2());
    if (from->GetHasData3()) copy->SetData3(from->GetData3());
    if (from->GetHasData4()) copy->SetData4(from->GetData4());
    if (carry) carry(*from, *copy);
    return cRZAutoRefCount<cIGZMessage2>(copy);
}

cGZMessageServer2::Need cGZMessageServer2::AskNeed(const platform::TurnNeeds* needs, cIGZMessageTarget2* target, cIGZMessage2* message) {
    if (needs) return needs->Needs(message);
    platform::ThreadCheckFail((std::string(typeid(*target).name()) + " does not say what it needs a turn for (platform/MainSide.h)").c_str());
    return Need::Now;
}

// Port (OCB-P5 slice 8 N6): the lock is held to copy the listeners and to note what was found, not while their windows are asked what
// they need or anyone is called: the main thread's free frames take it too (SendFree). A send that asks nothing (to all: the mod off,
// and the main thread's own) holds it once and copies the listeners once, as the original does.
bool cGZMessageServer2::Deliver(cIGZMessage2* message, const std::function<bool(cIGZMessageTarget2*)>& picks, To to) {
    struct Heard {
        cIGZMessageTarget2* target;
        cRZAutoRefCount<cIGZMessageTarget2> kept;
        const platform::TurnNeeds* needs;
        bool window, here = false;
    };
    std::vector<cRZAutoRefCount<cIGZMessageTarget2>> targets;
    std::vector<Heard> heard;
    bool asking = false;
    {
        std::lock_guard guard(notificationLock_);
        DoDelayedNotificationAdditionsAndRemovalsImmediately();
        std::uint32_t type = message->GetType();
        for (;;) {
            auto found = table_.find(type);
            if (found != table_.end())
                for (const Listener& listener : found->second) {
                    if (picks && !picks(listener.target.get())) continue;
                    if (to == To::All) {
                        targets.push_back(listener.target);
                        continue;
                    }
                    // the main thread's deliveries are for its windows alone (filtered first: the city's counters are not touched)
                    if (!listener.window && to != To::OthersThanWindows) continue;
                    // No reference yet where a counter may be another's: a window seen from another thread, and without the city one
                    // that turns out to be the city's (Need::City)
                    const bool bare = listener.window && to != To::Windows;
                    heard.push_back({listener.target.get(), cRZAutoRefCount<cIGZMessageTarget2>(bare ? nullptr : listener.target.get()), listener.needs, listener.window});
                    asking |= bare;
                }
            if (type == 0) break;
            type = 0;      // then the listeners of every message
        }
        if (asking) ++asking_;
    }
    if (!heard.empty()) {
        Need need = Need::No;
        bool free = false;
        for (Heard& one : heard) {
            bool window = one.window;
            const Need asks = window ? AskNeed(one.needs, one.target, message) : Need::No;
            if (asks == Need::City) window = false;   // heard as the city's listeners hear it
            // (one that hears it here, in the send, is as the city's own: not a window for this message)
            if (to == To::OthersThanWindows ? !window : window && (asks == Need::Free) == (to == To::Free)) one.here = true;
            else if (to != To::OthersThanWindows) continue;
            else if (asks == Need::Free) free = true;
            else need = std::max(need, asks);
        }
        const cRZAutoRefCount<cIGZMessage2> copy = free ? NumbersOf(message, carry_) : cRZAutoRefCount<cIGZMessage2>();
        std::lock_guard guard(notificationLock_);
        for (Heard& one : heard)
            if (one.here)   // the reference taken above goes on; a bare one is still there, in the table or in retired_
                targets.push_back(one.kept ? std::move(one.kept) : cRZAutoRefCount<cIGZMessageTarget2>(one.target));
        if (free) free_.push_back({{}, copy, {}, Need::Free, picks});
        if (need != Need::No) held_.push_back({{}, cRZAutoRefCount<cIGZMessage2>(message), {}, need, picks});
        if (asking) --asking_;
    }
#if defined(OCB_THREADCHECK)
    if (isWindow_ && platform::OnMainThread() && !platform::OwnsCityLock())   // the city's listeners, without the city
        for (cIGZMessageTarget2* target : targets)
            if (!isWindow_(target)) platform::AssertCityOwner(typeid(*target).name());
#endif
    if (!platform::PerfLogOn()) {
        for (auto& target : targets) target->DoMessage(message);
        return true;
    }
    for (auto& target : targets) {   // SC4_PERFLOG: a handler that holds the thread for 4 ms or more is named
        const double start = platform::PerfNowMs();
        cIGZMessageTarget2* const raw = target.get();
        const char* const name = typeid(*raw).name();
        raw->DoMessage(message);
        const double ms = platform::PerfNowMs() - start;
        if (ms >= 4.0) platform::PerfNote("message %08x: %s took %.1f ms", message->GetType(), name, ms);
        PerfTotals& total = PerfByType()[{message->GetType(), name}];
        ++total.count;
        total.ms += ms;
    }
    return true;
}

// SC4_PERFLOG: one tick's deliveries by message type and handler; a tick of 30 ms or more names its five largest.
void cGZMessageServer2::NotePerfTotals(double tickMs) {
    auto& totals = PerfByType();
    if (tickMs >= 30.0) {
        std::vector<std::pair<std::pair<std::uint32_t, const char*>, PerfTotals>> rows(totals.begin(), totals.end());
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.second.ms > b.second.ms; });
        for (std::size_t i = 0; i < rows.size() && i < 5; ++i)
            platform::PerfNote("message tick %.1f ms: %08x -> %s x%u, %.1f ms", tickMs, rows[i].first.first, rows[i].first.second, rows[i].second.count,
                               rows[i].second.ms);
    }
    totals.clear();
}

void cGZMessageServer2::DoDelayedNotificationAdditionsAndRemovalsImmediately() {
    if (delayed_.empty()) return;
    for (const DelayedAddOrRemove& op : delayed_) {
        if (op.add) AddNow(op.target.get(), op.messageType);
        else RemoveNow(op.target.get(), op.messageType);
    }
    delayed_.clear();
}

void cGZMessageServer2::AddNow(cIGZMessageTarget2* target, std::uint32_t messageType) {
    TargetList& list = table_[messageType];
    for (const Listener& existing : list)
        if (existing.target.get() == target) return;
    list.push_back({cRZAutoRefCount<cIGZMessageTarget2>(target)});
    Side(list.back());
}

void cGZMessageServer2::Side(Listener& listener) const {
    listener.window = isWindow_ && isWindow_(listener.target.get());
    listener.needs = listener.window ? dynamic_cast<const platform::TurnNeeds*>(listener.target.get()) : nullptr;
}

void cGZMessageServer2::HoldForWindows(bool (*isWindow)(cIGZMessageTarget2*), Carry carry) {
    std::lock_guard guard(notificationLock_);
    isWindow_ = isWindow;
    carry_ = carry;
    for (auto& [type, list] : table_)
        for (Listener& listener : list) Side(listener);
}

void cGZMessageServer2::ReleaseFree() {
    std::vector<cRZAutoRefCount<cIGZMessageTarget2>> gone;   // let go without the lock
    std::lock_guard guard(notificationLock_);
    released_ = free_.size();
    if (asking_ == 0) gone.swap(retiredCity_);
}

void cGZMessageServer2::SendFree(bool all) {
    std::vector<cRZAutoRefCount<cIGZMessageTarget2>> gone;   // removed while another thread asked them: they go here, without the lock
    std::unique_lock lock(notificationLock_);
    if (asking_ == 0) gone.swap(retired_);
    lock.unlock();
    gone.clear();
    lock.lock();
    while (!free_.empty() && (all || released_ != 0)) {
        const GeneralMessageTargetInfo free = std::move(free_.front());
        free_.pop_front();
        if (released_ != 0) --released_;
        lock.unlock();
        if (free.target) free.target->DoMessage(free.message.get());   // posted to it alone
        else Deliver(free.message.get(), free.picks, To::Free);
        lock.lock();
    }
}

void cGZMessageServer2::SendHeld() {
    SendFree(true);   // the city is here: they show it as it stands
    std::unique_lock lock(notificationLock_);
    while (!held_.empty()) {   // one at a time: a dialog that one opens goes on with those behind it
        const GeneralMessageTargetInfo held = std::move(held_.front());
        held_.pop_front();
        lock.unlock();
        if (held.call) held.call();
        else if (held.target) held.target->DoMessage(held.message.get());
        else Deliver(held.message.get(), held.picks, To::Windows);
        lock.lock();
    }
}

std::string cGZMessageServer2::HeldByType() const {
    std::map<std::pair<std::uint32_t, bool>, unsigned> counts;   // type 0: calls
    {
        std::lock_guard guard(notificationLock_);
        for (const GeneralMessageTargetInfo& held : held_) ++counts[{held.call ? 0u : held.message.get()->GetType(), held.Asks() == Need::Now}];
    }
    std::string out;
    for (const auto& [kind, count] : counts) {
        char text[40];
        if (kind.first) std::snprintf(text, sizeof text, " %08xx%u%s", kind.first, count, kind.second ? "!" : "");
        else std::snprintf(text, sizeof text, " callx%u%s", count, kind.second ? "!" : "");
        out += text;
    }
    return out;
}

void cGZMessageServer2::DropHeld() {
    std::unique_lock lock(notificationLock_);
    const std::deque<GeneralMessageTargetInfo> gone = std::exchange(held_, {});
    const std::deque<GeneralMessageTargetInfo> free = std::exchange(free_, {});
    const std::vector<cRZAutoRefCount<cIGZMessageTarget2>> tools = std::exchange(retiredCity_, {});   // the city is here, and nobody asks them
    released_ = 0;
    lock.unlock();   // what they held may cancel its own messages as it goes
}

bool cGZMessageServer2::Waits(cIGZMessageTarget2* target) const { return isWindow_ && !platform::OnMainThread() && isWindow_(target); }

bool cGZMessageServer2::Hold(cIGZMessageTarget2* target, cIGZMessage2* message, bool always) {
    if (!Waits(target) && !(always && isWindow_ && !platform::OnMainThread())) return false;
    std::lock_guard guard(notificationLock_);
    held_.push_back({cRZAutoRefCount<cIGZMessageTarget2>(target), cRZAutoRefCount<cIGZMessage2>(message)});
    return true;
}

bool cGZMessageServer2::HoldsCallsHere() const { return isWindow_ && (!platform::OnMainThread() || platform::tAheadOfSave); }

bool cGZMessageServer2::HoldCall(const std::function<void()>& call) {
    if (!HoldsCallsHere()) return false;
    std::lock_guard guard(notificationLock_);
    held_.push_back({{}, {}, call});
    return true;
}

void cGZMessageServer2::CancelHeld(cIGZMessageTarget2* target, const void* subject) {
    std::lock_guard guard(notificationLock_);
    std::erase_if(held_, [&](const GeneralMessageTargetInfo& held) {
        return held.target.get() == target && static_cast<cIGZMessage2Standard*>(held.message.get())->GetVoid1() == subject;
    });
}

void cGZMessageServer2::RemoveNow(cIGZMessageTarget2* target, std::uint32_t messageType) {
    auto found = table_.find(messageType);
    if (found == table_.end()) return;
    TargetList& list = found->second;
    for (auto it = list.begin(); it != list.end(); ++it) {
        if (it->target.get() == target) {
            if (it->window && asking_ != 0) (platform::OnMainThread() ? retired_ : retiredCity_).push_back(std::move(it->target));
            list.erase(it);
            if (list.empty()) table_.erase(found);
            return;
        }
    }
}

bool cGZMessageServer2::AddNotification(cIGZMessageTarget2* target, std::uint32_t messageType) {
    std::lock_guard guard(notificationLock_);   // (the original defers the lock to the table walk)
    if (walking_ != 0) {
        delayed_.push_back({true, cRZAutoRefCount<cIGZMessageTarget2>(target), messageType});
        return true;
    }
    walking_ = 1;
    AddNow(target, messageType);
    --walking_;
    DoDelayedNotificationAdditionsAndRemovals();
    return true;
}

bool cGZMessageServer2::RemoveNotification(cIGZMessageTarget2* target, std::uint32_t messageType) {
    std::lock_guard guard(notificationLock_);
    if (walking_ == 0) {
        walking_ = 1;
        RemoveNow(target, messageType);
        --walking_;
        DoDelayedNotificationAdditionsAndRemovals();
    } else {
        delayed_.push_back({false, cRZAutoRefCount<cIGZMessageTarget2>(target), messageType});
    }
    return true;
}

void cGZMessageServer2::DoDelayedNotificationAdditionsAndRemovals() {
    std::lock_guard guard(notificationLock_);
    static bool alreadyHere = false;
    if (alreadyHere) return;
    alreadyHere = true;
    if (walking_ == 0) {
        while (!delayed_.empty()) {
            const DelayedAddOrRemove op = delayed_.front();
            if (op.add) AddNotification(op.target.get(), op.messageType);
            else RemoveNotification(op.target.get(), op.messageType);
            delayed_.pop_front();
        }
    }
    alreadyHere = false;
}

// ---- posting ------------------------------------------------------------------------------------------

bool cGZMessageServer2::MessagePost(cIGZMessage2* message, bool toFront) {
    std::lock_guard guard(queueLock_);
    if (toFront) queue_.PushFront(message);
    else queue_.PushBack(message);
    return true;
}

bool cGZMessageServer2::GeneralMessagePostToTarget(cIGZMessage2* message, cIGZMessageTarget2* target) {
    std::lock_guard guard(generalLock_);
    general_.push_back({cRZAutoRefCount<cIGZMessageTarget2>(target), cRZAutoRefCount<cIGZMessage2>(message)});
    return true;
}

// Known limit (port): SendGeneralMessages sorts a post without either lock, between general_ and held_ or free_. A cancel on another thread just
// then misses it. The post has a reference to its target all the while, so that one hears one late message and is not gone.
bool cGZMessageServer2::CancelGeneralMessagePostsToTarget(cIGZMessageTarget2* target) {
    const auto toTarget = [&](const GeneralMessageTargetInfo& info) { return info.target.get() == target; };
    {
        std::lock_guard guard(generalLock_);
        std::erase_if(general_, toTarget);
    }
    std::lock_guard guard(notificationLock_);
    std::erase_if(held_, toTarget);
    released_ -= static_cast<std::size_t>(std::count_if(free_.begin(), free_.begin() + static_cast<std::ptrdiff_t>(released_), toTarget));
    std::erase_if(free_, toTarget);
    return true;
}

void cGZMessageServer2::SendGeneralMessages() {
    std::unique_lock lock(generalLock_);
    int remaining;
    if (generalCounter_ < 1) {
        remaining = static_cast<int>(general_.size()) - 1;
        generalCounter_ = remaining;
        if (general_.empty()) return;
    } else {
        remaining = generalCounter_ - 1;
        generalCounter_ = remaining;
    }
    for (;;) {
        int counter = remaining;
        if (!general_.empty()) {
            GeneralMessageTargetInfo info = std::move(general_.front());
            general_.pop_front();
            lock.unlock();
            const bool waits = Waits(info.target.get());
            if (waits) info.need = AskNeed(dynamic_cast<const platform::TurnNeeds*>(info.target.get()), info.target.get(), info.message.get());
            if (waits && info.need != Need::City) {
                if (info.need == Need::Free) info.message = NumbersOf(info.message.get(), carry_);
                std::lock_guard guard(notificationLock_);
                // the post's own reference; a free one keeps its order among the other free ones and is let go with them
                if (info.need != Need::No) (info.need == Need::Free ? free_ : held_).push_back(std::move(info));
            } else {
                const double start = platform::PerfLogOn() ? platform::PerfNowMs() : 0.0;
                cIGZMessageTarget2* const raw = &*info.target;
                const char* const name = platform::PerfLogOn() ? typeid(*raw).name() : "";
                const std::uint32_t type = info.message.get()->GetType();
                raw->DoMessage(info.message.get());
                if (platform::PerfLogOn()) {
                    const double ms = platform::PerfNowMs() - start;
                    if (ms >= 4.0) platform::PerfNote("general message %08x: %s took %.1f ms", type, name, ms);
                }
            }
            lock.lock();
            counter = generalCounter_;
        }
        remaining = counter - 1;
        generalCounter_ = remaining;
        if (!(0 < counter)) break;
    }
}

bool cGZMessageServer2::OnTick(std::uint32_t) {
    struct Lap {
        cGZMessageServer2* self;
        double start = platform::PerfLogOn() ? platform::PerfNowMs() : 0.0;
        ~Lap() { if (platform::PerfLogOn()) self->NotePerfTotals(platform::PerfNowMs() - start); }
    } lap{this};
    cIGZMessage2* message = nullptr;
    std::unique_lock lock(queueLock_);
    const std::uint64_t before = delivered_;
    const std::uint64_t limit = queue_.GetMessageCount() + before;
    bool more = queue_.GetFrontMessage(&message);
    while (more) {
        ++delivered_;
        lock.unlock();
        MessageSend(message);
        message->Release();
        if (!alwaysClearQueue_ && limit <= delivered_) goto general;
        lock.lock();
        more = queue_.GetFrontMessage(&message);
    }
    lock.unlock();
general:
    std::size_t pending;
    {
        std::lock_guard guard(generalLock_);
        pending = general_.size();
    }
    if (pending != 0) SendGeneralMessages();
    return true;
}

std::uint32_t cGZMessageServer2::GetMessageQueueSize() {
    std::lock_guard guard(queueLock_);
    return queue_.GetMessageCount();
}

bool cGZMessageServer2::CreateMessage(std::uint32_t type, std::uint32_t iid, void** out) {
    if (type != gzcom::kCLSID_cRZMessage2Standard) return false;
    auto* message = new cRZMessage2Standard();
    message->AddRef();
    const bool ok = message->QueryInterface(iid, out);
    message->Release();
    return ok;
}
