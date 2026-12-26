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
    if (isWindow_) HoldForWindows(nullptr);
    DropFree();
    std::lock_guard guard(notificationLock_);
    walking_ = 0;
    // Releases every listener reference. The table is moved out first: a listener whose last reference goes here can shut down
    // and remove its own notifications, which must find an empty table, not the one being destroyed. Same for delayed_.
    Table table;
    table.swap(city_.table);
    std::list<DelayedAddOrRemove> delayed;
    delayed.swap(delayed_);
    table.clear();
    delayed.clear();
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

cGZMessageServer2::Need cGZMessageServer2::AskNeed(const platform::ListenerNeeds* needs, cIGZMessageTarget2* target, cIGZMessage2* message) {
    if (needs) return needs->Needs(message);
    platform::ThreadCheckFail((std::string(typeid(*target).name()) + " does not say how it hears the simulation thread (platform/MainSide.h)").c_str());
    return Need::Free;
}

// Port: with windows held for, each side looks at its own table, and asks the windows what they need with no reference to them (asking). Else, and
// for a send to all, the lock is held once and the listeners are copied once, as the original does.
bool cGZMessageServer2::Deliver(cIGZMessage2* message, const std::function<bool(cIGZMessageTarget2*)>& picks, To to) {
    struct Heard {
        cIGZMessageTarget2* target;
        cRZAutoRefCount<cIGZMessageTarget2> kept;
        const platform::ListenerNeeds* needs;
        bool window, here = false;
    };
    std::vector<cRZAutoRefCount<cIGZMessageTarget2>> targets;
    std::vector<Heard> heard;
    const bool windowsOnly = to == To::Free || (isWindow_ && platform::OnMainThread() && !platform::OwnsCityLock());
    Side& from = windowsOnly ? main_ : city_;
    {
        const auto guard = Guard(notificationLock_);
        if (isWindow_) {
            from.asking = true;   // before the changes: whoever hands one over later sees it
            MakeChanges(from);
        } else {
            DoDelayedNotificationAdditionsAndRemovalsImmediately();
        }
        std::uint32_t type = message->GetType();
        for (;;) {
            auto found = from.table.find(type);
            if (found != from.table.end())
                for (const Listener& listener : found->second) {
                    if (picks && !picks(listener.target)) continue;
                    if (to == To::All) {
                        targets.emplace_back(listener.target);
                        continue;
                    }
                    // No reference yet where a counter may be another's: a window seen from another thread, and without the city one
                    // that turns out to be the city's (Need::City)
                    heard.push_back({listener.target, cRZAutoRefCount<cIGZMessageTarget2>(listener.window ? nullptr : listener.target), listener.needs, listener.window});
                }
            if (type == 0) break;
            type = 0;      // then the listeners of every message
        }
    }
    if (!heard.empty()) {
        bool free = false;
        for (Heard& one : heard) {
            bool window = one.window;
            const Need asks = window ? AskNeed(one.needs, one.target, message) : Need::No;
            if (asks == Need::City) window = false;   // heard as the city's listeners hear it
            // (one that hears it here, in the send, is as the city's own: not a window for this message)
            if (to == To::OthersThanWindows ? !window : window && asks == Need::Free) one.here = true;
            else if (to == To::OthersThanWindows && asks == Need::Free) free = true;
        }
        for (Heard& one : heard)
            if (one.here)   // the reference taken above goes on; a bare one is still there, in the table or retired
                targets.push_back(one.kept ? std::move(one.kept) : cRZAutoRefCount<cIGZMessageTarget2>(one.target));
        if (free) held_.push_back({{}, NumbersOf(message, carry_), picks});
    }
    if (isWindow_) from.asking = false;
#if defined(OCB_THREADCHECK)
    if (windowsOnly && to == To::All && !picks) city_.changes.Push({Change::kSent, message->GetType()});   // the city's listeners, without the city: MakeChanges looks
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

bool cGZMessageServer2::Put(Table& table, std::uint32_t messageType, Listener listener) {
    TargetList& list = table[messageType];
    for (const Listener& existing : list)
        if (existing.target == listener.target) return false;
    list.push_back(std::move(listener));
    return true;
}

std::optional<cGZMessageServer2::Listener> cGZMessageServer2::Cut(Table& table, std::uint32_t messageType, const cIGZMessageTarget2* target) {
    auto found = table.find(messageType);
    if (found == table.end()) return std::nullopt;
    TargetList& list = found->second;
    const auto it = std::find_if(list.begin(), list.end(), [&](const Listener& listener) { return listener.target == target; });
    if (it == list.end()) return std::nullopt;
    Listener cut = std::move(*it);
    list.erase(it);
    if (list.empty()) table.erase(found);
    return cut;
}

void cGZMessageServer2::AddNow(cIGZMessageTarget2* target, std::uint32_t messageType) {
    Put(city_.table, messageType, {target, cRZAutoRefCount<cIGZMessageTarget2>(target)});
}

void cGZMessageServer2::RemoveNow(cIGZMessageTarget2* target, std::uint32_t messageType) { Cut(city_.table, messageType, target); }

void cGZMessageServer2::Classify(Listener& listener) const {
    listener.window = isWindow_ && isWindow_(listener.target);
    listener.needs = listener.window ? dynamic_cast<const platform::ListenerNeeds*>(listener.target) : nullptr;
    if (listener.window) listener.shared = std::make_shared<Shared>(std::move(listener.kept));
}

void cGZMessageServer2::HoldForWindows(bool (*isWindow)(cIGZMessageTarget2*), Carry carry) {
    if (isWindow_) {
        MakeChanges(city_);
        MakeChanges(main_);
    }
    DoDelayedNotificationAdditionsAndRemovalsImmediately();
    const Table windows = std::exchange(main_.table, {});
    const auto gone = std::exchange(main_.retired, {}), goneToo = std::exchange(city_.retired, {});
    isWindow_ = isWindow;
    carry_ = carry;
    for (auto& [type, list] : city_.table)
        for (Listener& listener : list) {
            if (listener.shared) listener.kept = std::exchange(listener.shared, {})->Take();
            Classify(listener);
            if (listener.window) Put(main_.table, type, listener);
        }
}

// ---- port: windows held for, two sides ----

// What the other side has handed over, before this one looks at its table. Its own thread, or with the city the city's.
void cGZMessageServer2::MakeChanges(Side& side) {
    if (&side == &city_ && platform::CityWorkerExists() && !platform::OwnsCityLock()) platform::ThreadCheckFail("the message server's city side without the city");
    if (side.changes.Empty()) return;
    std::vector<std::optional<Listener>> gone;   // let go last: one that goes may change the table itself
    for (Change& change : side.changes.Take()) {
        switch (change.kind) {
        case Change::kAdd: Put(side.table, change.type, change.listener); break;
        case Change::kRemove: gone.push_back(Cut(side.table, change.type, change.listener.target)); break;
        case Change::kPost: queue_.PushBack(change.post.message); break;
        case Change::kPostFront: queue_.PushFront(change.post.message); break;
        case Change::kPostTo: general_.push_back(std::move(change.post)); break;
        case Change::kCancel:   // the main thread's: it gets back what the posts have of its window
            for (std::deque<GeneralMessageTargetInfo>* posts : {&general_, &held_}) {
                const auto cancelled = std::stable_partition(posts->begin(), posts->end(), [&](const GeneralMessageTargetInfo& post) { return post.target.get() != change.listener.target; });
                for (auto post = cancelled; post != posts->end(); ++post) free_.Push({std::move(post->target), {}});
                posts->erase(cancelled, posts->end());
            }
            break;
        case Change::kSent:
            for (const std::uint32_t type : {change.type, 0u})
                if (const auto found = side.table.find(type); found != side.table.end())
                    for (const Listener& listener : found->second)
                        if (!listener.window) platform::ThreadCheckFail((std::string(typeid(*listener.target).name()) + " listens to what the main thread sends without the city").c_str());
            break;
        }
    }
}

// The main thread with the city changes both tables; else each side its own, and hands the other what is a window's.
bool cGZMessageServer2::HandChange(bool add, cIGZMessageTarget2* target, std::uint32_t messageType) {
    const bool onMain = platform::OnMainThread(), city = !onMain || platform::OwnsCityLock();
    if (city) MakeChanges(city_);
    if (onMain) MakeChanges(main_);
    Side &mine = onMain ? main_ : city_, &other = onMain ? city_ : main_;
    if (add) {
        Listener listener{target, cRZAutoRefCount<cIGZMessageTarget2>(target)};
        Classify(listener);
        if (city) {
            if (!Put(city_.table, messageType, listener) || !listener.window) return true;
            if (onMain) return Put(main_.table, messageType, listener), true;
        } else if (listener.window && !Put(main_.table, messageType, listener)) {
            return true;
        }
        other.changes.Push({Change::kAdd, messageType, std::move(listener)});
        return true;
    }
    std::optional<Listener> cut = Cut(city ? city_.table : main_.table, messageType, target);
    if (city && onMain) Cut(main_.table, messageType, target);
    else if (!city || (cut && cut->window)) other.changes.Push({Change::kRemove, messageType, {target}});
    if (!cut || !cut->shared) return true;
    cRZAutoRefCount<cIGZMessageTarget2> ref = cut->shared->Take();
    if (other.asking) mine.retired.push_back(std::move(ref));   // (looked at after the push: one that begins to ask now sees that first)
    return true;
}

void cGZMessageServer2::ReleaseFree() {
    if (!isWindow_) return;
    MakeChanges(city_);
    for (GeneralMessageTargetInfo& free : std::exchange(held_, {})) free_.Push(std::move(free));
    std::vector<cRZAutoRefCount<cIGZMessageTarget2>> gone;
    if (!main_.asking) gone.swap(city_.retired);
}

void cGZMessageServer2::TakeFree() {
    for (GeneralMessageTargetInfo& free : free_.Take()) waiting_.push_back(std::move(free));
}

// Port: every picture without the city comes here, nearly always for nothing. What is released just after the look is sent by the next picture,
// which always comes (also paused or hidden).
void cGZMessageServer2::SendFree(bool all) {
    if (!isWindow_) return;
    std::vector<cRZAutoRefCount<cIGZMessageTarget2>> gone;   // removed while the city's side asked them
    if (!city_.asking) gone.swap(main_.retired);
    gone.clear();
    MakeChanges(main_);
    if (all) MakeChanges(city_);
    TakeFree();
    if (all)
        for (GeneralMessageTargetInfo& free : std::exchange(held_, {})) waiting_.push_back(std::move(free));
    while (!waiting_.empty()) {
        const GeneralMessageTargetInfo free = std::move(waiting_.front());
        waiting_.pop_front();
        if (!free.message) continue;   // its target goes
        if (free.target) free.target->DoMessage(free.message.get());   // posted to it alone
        else Deliver(free.message.get(), free.picks, To::Free);
    }
}

void cGZMessageServer2::DropFree() {   // what they held may cancel its own messages as it goes
    const auto held = std::exchange(held_, {}), waiting = std::exchange(waiting_, {});
    const auto free = free_.Take();
    const auto tools = std::exchange(city_.retired, {});   // the city is here, and nobody asks them
}

bool cGZMessageServer2::Waits(cIGZMessageTarget2* target) const { return isWindow_ && !platform::OnMainThread() && isWindow_(target); }

bool cGZMessageServer2::AddNotification(cIGZMessageTarget2* target, std::uint32_t messageType) {
    if (isWindow_) return HandChange(true, target, messageType);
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
    if (isWindow_) return HandChange(false, target, messageType);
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
    if (isWindow_) return city_.changes.Push({toFront ? Change::kPostFront : Change::kPost, 0, {}, {{}, cRZAutoRefCount<cIGZMessage2>(message)}}), true;
    std::lock_guard guard(queueLock_);
    if (toFront) queue_.PushFront(message);
    else queue_.PushBack(message);
    return true;
}

bool cGZMessageServer2::GeneralMessagePostToTarget(cIGZMessage2* message, cIGZMessageTarget2* target) {
    GeneralMessageTargetInfo post{cRZAutoRefCount<cIGZMessageTarget2>(target), cRZAutoRefCount<cIGZMessage2>(message)};
    if (isWindow_) return city_.changes.Push({Change::kPostTo, 0, {}, std::move(post)}), true;
    std::lock_guard guard(generalLock_);
    general_.push_back(std::move(post));
    return true;
}

// Known limit (port, with windows held for): a post that the other side is just handing over or sending is missed by the cancel. It has a
// reference to its target all the while, so that one hears one late message and is not gone (one that posts to itself again would go on: no such overlap is known).
bool cGZMessageServer2::CancelGeneralMessagePostsToTarget(cIGZMessageTarget2* target) {
    const auto toTarget = [&](const GeneralMessageTargetInfo& info) { return info.target.get() == target; };
    const bool onMain = platform::OnMainThread(), city = !isWindow_ || !onMain || platform::OwnsCityLock();
    if (city) {
        const auto guard = Guard(generalLock_);
        if (isWindow_) MakeChanges(city_);
        std::erase_if(general_, toTarget);
        std::erase_if(held_, toTarget);
    } else {
        city_.changes.Push({Change::kCancel, 0, {target}});
    }
    if (!isWindow_) return true;
    if (onMain) {
        TakeFree();
        std::erase_if(waiting_, toTarget);
    } else {
        for (GeneralMessageTargetInfo& free : free_.Take())   // only this side brings any: the order stays
            if (!toTarget(free)) free_.Push(std::move(free));
    }
    return true;
}

void cGZMessageServer2::SendGeneralMessages() {
    if (isWindow_) MakeChanges(city_);
    auto lock = Guard(generalLock_);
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
            if (lock) lock.unlock();
            const Need need = Waits(info.target.get()) ? AskNeed(dynamic_cast<const platform::ListenerNeeds*>(info.target.get()), info.target.get(), info.message.get()) : Need::City;
            if (need == Need::Free) {
                info.message = NumbersOf(info.message.get(), carry_);
                held_.push_back(std::move(info));   // with the post's own reference: in its order among the others, and let go with them
            } else if (need == Need::City) {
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
            if (isWindow_) MakeChanges(city_);   // what it posted
            else lock.lock();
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
    if (isWindow_) MakeChanges(city_);
    auto lock = Guard(queueLock_);
    const std::uint64_t before = delivered_;
    const std::uint64_t limit = queue_.GetMessageCount() + before;
    bool more = queue_.GetFrontMessage(&message);
    while (more) {
        ++delivered_;
        if (lock) lock.unlock();
        MessageSend(message);
        message->Release();
        if (!alwaysClearQueue_ && limit <= delivered_) goto general;
        if (isWindow_) MakeChanges(city_);
        else lock.lock();
        more = queue_.GetFrontMessage(&message);
    }
    if (lock) lock.unlock();
general:
    if (isWindow_) MakeChanges(city_);   // what the last one posted to one target goes in this tick too
    std::size_t pending;
    {
        const auto guard = Guard(generalLock_);
        pending = general_.size();
    }
    if (pending != 0) SendGeneralMessages();
    return true;
}

std::uint32_t cGZMessageServer2::GetMessageQueueSize() {
    if (isWindow_) MakeChanges(city_);
    const auto guard = Guard(queueLock_);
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
