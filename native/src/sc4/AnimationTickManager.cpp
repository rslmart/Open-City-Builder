#include "sc4/AnimationTickManager.h"

#include <algorithm>
#include <cstring>
#include <typeinfo>
#include <utility>

#include "gz/cIGZFrameWork.h"
#include "gz/cIGZIStream.h"
#include "gz/cIGZOStream.h"
#include "platform/CityLock.h"
#include "platform/MainSide.h"
#include "platform/PerfLog.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/DBSegment.h"

namespace sc4 {

namespace {
cIGZFrameWork* g_framework = nullptr;
}  // namespace

void SetAnimationTickManagerFramework(cIGZFrameWork* framework) { g_framework = framework; }

// 0x100364ace. The service registers as (0x86ad10ec, priority -2000000).
cSC4AnimationTickManager::cSC4AnimationTickManager() : cRZSystemService(kAnimationTickManagerServiceId, -2000000) {
    for (auto& bucket : buckets_) bucket.max_load_factor(1.0f);
    delayedObjects_.max_load_factor(1.0f);
}

// 0x100364cdc: the containers and timers only (Shutdown releases the objects).
cSC4AnimationTickManager::~cSC4AnimationTickManager() = default;

bool cSC4AnimationTickManager::QueryInterface(std::uint32_t iid, void** out) {   // 0x100364f8c
    if (iid == kGZIID_cISC4AnimationTickManager || iid == 1) {
        *out = static_cast<cISC4AnimationTickManager*>(this);
    } else if (iid == 0xe4fda3d4) {
        *out = static_cast<cIGZSerializable*>(this);
    } else if (iid == 0x452294aa) {
        *out = static_cast<cIGZMessageTarget2*>(this);
    } else {
        return cRZSystemService::QueryInterface(iid, out);
    }
    AddRef();
    return true;
}

// ---- start up / shut down -----------------------------------------------------------------------------------------------------

bool cSC4AnimationTickManager::Init() {   // 0x100365010
    if (initialized_) return true;
    initialized_ = true;
    pauseCount_ = 0;
    stepPending_ = false;
    timer_.Restart();
    cIGZSystemService* service = static_cast<cRZSystemService*>(this);
    if (g_framework) {
        g_framework->AddSystemService(service);
        g_framework->AddToTick(service);
    }
    if (!message_) {
        message_ = new cRZMessage2Standard;
        message_->AddRef();
        message_->SetType(kAnimationTickMessage);
        message_->SetVoid1(static_cast<cISC4AnimationTickManager*>(this));
        message_->SetIGZUnknown(static_cast<cISC4AnimationTickManager*>(this));
    }
    return true;
}

bool cSC4AnimationTickManager::Shutdown() {   // 0x1003650fc
    if (!initialized_) return true;
    ChangeBuckets();
    ChangeFree();
    if (message_) {
        message_->SetIGZUnknown(nullptr);
        message_->Release();
        message_ = nullptr;
    }
    if (freeMessage_) {
        freeMessage_->Release();
        freeMessage_ = nullptr;
    }
    free_.clear();
    if (g_framework) {
        cIGZSystemService* service = static_cast<cRZSystemService*>(this);
        g_framework->RemoveFromTick(service);
        g_framework->RemoveSystemService(service);
    }
    cRZSystemService::Shutdown();
    if (!delayed_.empty()) {
        for (const DelayedAddOrRemove& entry : delayed_) entry.object->Release();
        delayed_.clear();
        delayedObjects_.clear();
    }
    for (auto& bucket : buckets_) {
        for (cIGZMessageTarget2* object : bucket) object->Release();
        bucket.clear();
    }
    bucketRanks_.Clear();
    initialized_ = false;
    pauseCount_ = 0;
    stepPending_ = false;
    timer_.Reset();
    return true;
}

// ---- the tickable objects -----------------------------------------------------------------------------------------------------

void cSC4AnimationTickManager::QueueDelayed(cIGZMessageTarget2* object, bool add, std::uint32_t priority) {
    object->AddRef();
    delayed_.push_back(DelayedAddOrRemove{add, object, priority});
    delayedObjects_.insert(object);
}

bool cSC4AnimationTickManager::NoteChange(Change change, cIGZMessageTarget2* object, std::uint32_t priority) {
    if (!platform::CityWorkerExists() || platform::CitySimThreadMode() != platform::SimThreadMode::Normal) {
        ChangeBuckets();   // what is left from before the thread was hidden
        ChangeFree();
        return false;
    }
    const bool main = platform::OnMainThread(), city = platform::OwnsCityLock();
    if (!dynamic_cast<const platform::TicksWithoutCity*>(object)) {
        platform::AssertCityOwner("the animation ticks");
        return false;
    }
    if (main && city && inTick_) return false;   // the tick skips it (QueueDelayed), and it comes here again behind it
    if (change != Change::Move) platform::AssertMainSide("a window's place in the animation ticks");
    if (change == Change::Add) object->AddRef();
    {
        const std::lock_guard<std::mutex> lock(notedLock_);
        forBuckets_.push_back({change, object, priority});
        forFree_.push_back({change, object, priority});
        noted_ = true;
    }
    if (city && !inTick_) ChangeBuckets();
    if (main) ChangeFree();
    return true;
}

void cSC4AnimationTickManager::ChangeBuckets() {
    if (!noted_) return;
    std::vector<Noted> changes;
    std::vector<cIGZMessageTarget2*> gone;
    {
        const std::lock_guard<std::mutex> lock(notedLock_);
        changes.swap(forBuckets_);
    }
    for (const Noted& noted : changes) {   // without the lock: the main thread asks for it in every frame
        Bucket& bucket = buckets_[BucketFor(noted.priority)];
        if (noted.change == Change::Add ? bucket.count(noted.object) != 0 : EraseFromBuckets(noted.object, noted.change == Change::Move ? 0xffffffffu : noted.priority)) {
            if (noted.change != Change::Move) {
                gone.push_back(noted.object);
                continue;
            }
        } else if (noted.change != Change::Add) {
            continue;
        }
        bucketRanks_.Add(noted.object);
        bucket.insert(noted.object);
    }
    if (gone.empty()) return;
    const std::lock_guard<std::mutex> lock(notedLock_);
    gone_.insert(gone_.end(), gone.begin(), gone.end());
}

void cSC4AnimationTickManager::ChangeFree() {
    if (!noted_) return;
    std::vector<Noted> changes;
    std::vector<cIGZMessageTarget2*> gone;
    {
        const std::lock_guard<std::mutex> lock(notedLock_);
        changes.swap(forFree_);
        gone.swap(gone_);
    }
    for (const Noted& noted : changes) {
        const auto at = std::find_if(free_.begin(), free_.end(), [&](const FreeTick& f) { return f.object == noted.object; });
        const bool had = at != free_.end();
        if (had == (noted.change == Change::Add)) continue;
        const auto* window = had ? at->window : dynamic_cast<const platform::TicksWithoutCity*>(noted.object);
        if (had) free_.erase(at);
        if (noted.change != Change::Remove) free_.push_back({noted.object, window, 1 << BucketFor(noted.priority), 0, -1.0});
    }
    for (cIGZMessageTarget2* object : gone) object->Release();
}

bool cSC4AnimationTickManager::AddTickableObject(cIGZMessageTarget2* object, std::uint32_t priority) {   // 0x100365624
    if (NoteChange(Change::Add, object, priority)) return true;
    if (inTick_) {
        QueueDelayed(object, true, priority);
        return true;
    }
    auto& bucket = buckets_[BucketFor(priority)];
    if (bucket.find(object) != bucket.end()) return true;
    object->AddRef();
    bucketRanks_.Add(object);
    bucket.insert(object);
    if (const auto* window = dynamic_cast<const platform::TicksWithoutCity*>(object)) free_.push_back({object, window, 1 << BucketFor(priority), 0, -1.0});
    return true;
}

// Where its priority says, else (vslot 0x30) and for 0xffffffff in any bucket, the last first.
bool cSC4AnimationTickManager::EraseFromBuckets(cIGZMessageTarget2* object, std::uint32_t priority) {
    if (priority == 0xffffffffu || buckets_[BucketFor(priority)].erase(object) == 0) {
        int b = 3;
        while (b >= 0 && buckets_[b].erase(object) == 0) --b;
        if (b < 0) return false;
    }
    bucketRanks_.Remove(object);
    return true;
}

bool cSC4AnimationTickManager::RemoveTickableObject(cIGZMessageTarget2* object, std::uint32_t priority) {   // 0x100365b5e
    if (NoteChange(Change::Remove, object, priority)) return true;
    if (inTick_) {
        QueueDelayed(object, false, 0);
        return true;
    }
    if (dynamic_cast<const platform::TicksWithoutCity*>(object)) std::erase_if(free_, [object](const FreeTick& f) { return f.object == object; });
    if (EraseFromBuckets(object, priority)) object->Release();
    return true;
}

bool cSC4AnimationTickManager::FindTickableObject(cIGZMessageTarget2* object, std::uint32_t priority) {   // 0x100365eb6
    if (priority == 0xffffffffu) {
        for (int b = 3; b >= 0; --b)
            if (buckets_[b].find(object) != buckets_[b].end()) return true;
        return false;
    }
    const auto& bucket = buckets_[BucketFor(priority)];
    return bucket.find(object) != bucket.end();
}

void cSC4AnimationTickManager::SetNewPriority(cIGZMessageTarget2* object, std::uint32_t priority) {   // 0x100366388
    if (!platform::OnMainThread() && NoteChange(Change::Move, object, priority)) return;
    object->AddRef();
    RemoveTickableObject(object, 0xffffffffu);
    AddTickableObject(object, priority);
    object->Release();
}

void cSC4AnimationTickManager::DoDelayedAdditionsAndRemovals() {   // 0x1003661ea
    if (delayed_.empty()) return;
    for (const DelayedAddOrRemove& entry : delayed_) {
        if (!entry.add) RemoveTickableObject(entry.object, 0xffffffffu);
        else AddTickableObject(entry.object, entry.priority);
        entry.object->Release();
    }
    delayed_.clear();
    delayedObjects_.clear();
}

// ---- the tick -----------------------------------------------------------------------------------------------------------------

namespace {
void SetDelta(cRZMessage2Standard& message, std::uint32_t delta) {
    message.SetData2(delta);
    const float milliseconds = static_cast<float>(delta) * 0.001f;
    std::uint32_t bits;
    std::memcpy(&bits, &milliseconds, sizeof bits);
    message.SetData3(bits);   // the float's bits, zero-extended (movd xmm0 -> esi)
}
}  // namespace

// One bucket's message, with this delta, to the objects wanted.
template <class Wants>
void cSC4AnimationTickManager::SendTick(int bucket, std::uint32_t delta, Wants wants) {
    SetDelta(*message_, delta);
    const bool timed = platform::PerfLogOn() && platform::CityWorkerExists();   // the simulation thread's step reports it
    for (auto it = buckets_[bucket].begin(); it != buckets_[bucket].end();) {
        cIGZMessageTarget2* object = *it;
        ++it;   // the next node is taken before the call, as the original
        if (!wants(object) || (!delayedObjects_.empty() && delayedObjects_.find(object) != delayedObjects_.end())) continue;
        const double start = timed ? platform::PerfNowMs() : 0;
        const char* type = timed ? typeid(*object).name() : nullptr;   // before the call: it may be the object's last
        object->DoMessage(message_);
        if (!timed) continue;
        ++longest_.ticked;
        if (const double ms = platform::PerfNowMs() - start; ms > longest_.ms) longest_.ms = ms, longest_.type = type;
    }
}

void cSC4AnimationTickManager::TickOnly(bool (*pick)(cIGZMessageTarget2*)) {
    if (inTick_ || !message_ || (pauseCount_ != 0 && !stepPending_)) return;
    ChangeBuckets();
    inTick_ = true;
    const std::uint32_t slot = ++onlyCount_ & 7, now = timer_.GetElapsedTimeU32();
    for (int b = 0; b < 4; ++b) {
        if (((schedule_[slot] >> b) & 1u) == 0) continue;
        const std::uint32_t time = stepPending_ ? onlyBucketTime_[b] + stepDelta_ : now;
        SendTick(b, std::max(std::min(time - onlyBucketTime_[b], maxDelta_), minDelta_), pick);
        onlyBucketTime_[b] = time;
    }
    inTick_ = false;
    if (!delayed_.empty()) DoDelayedAdditionsAndRemovals();
}

bool cSC4AnimationTickManager::TickFree(double nowMs, bool city) {
    ChangeFree();
    if (free_.empty() || pauseCount_ != 0) return false;
    if (!freeMessage_) {
        freeMessage_ = new cRZMessage2Standard;
        freeMessage_->AddRef();
        freeMessage_->SetType(kAnimationTickMessage);
    }
    bool waits = false;
    for (std::size_t i = 0; i < free_.size(); ++i) {   // by index: a tick with the city may change the list
        FreeTick& f = free_[i];
        if (++f.passes < f.every) continue;
        const double elapsed = f.last < 0 ? 0.0 : (nowMs - f.last) * 1000.0;
        const auto delta = static_cast<std::uint32_t>(std::clamp(elapsed, double(minDelta_), double(maxDelta_)));
        if (!city && f.window->TickNeedsCity(static_cast<float>(delta) * 0.001f)) {
            waits = true;
            continue;
        }
        f.passes = 0;
        f.last = nowMs;
        SetDelta(*freeMessage_, delta);
        f.object->DoMessage(freeMessage_);
    }
    return waits;
}

bool cSC4AnimationTickManager::HasAny(bool (*pick)(cIGZMessageTarget2*)) const {
    for (const auto& bucket : buckets_)
        if (std::any_of(bucket.begin(), bucket.end(), pick)) return true;
    return false;
}

std::uint32_t cSC4AnimationTickManager::TickExcept(bool (*skip)(cIGZMessageTarget2*)) {   // DoAnimationTick 0x100365f4e
    if (inTick_) return 0;
    ChangeBuckets();
    longest_ = {};
    const std::uint32_t previousTime = currentTickTime_;
    const std::uint32_t count = tickCount_++;
    inTick_ = true;
    std::uint32_t now = timer_.GetElapsedTimeU32();
    currentTickTime_ = now;
    if (now == 0xffffffffu) {   // the 32-bit microsecond clock ran out: start again from the last time
        timer_.Restart();
        currentTickTime_ = previousTime;
        now = previousTime;
    }
    const std::uint32_t slot = (count + 1) & 7;
    if (slot == 0) {
        const std::uint32_t span = (3u - previousTime) + now;   // u32 arithmetic, as the original
        ticksPerSecond_ = (1e6f / static_cast<float>(span) - ticksPerSecond_) * 0.125f + ticksPerSecond_;
    }

    std::uint32_t result = 0;
    bool runBuckets = false;
    if (autoStep_ && pauseCount_ != 0) {
        if (autoStepInterval_ <= autoStepTimer_.GetElapsedTimeU32()) {
            stepPending_ = true;
            autoStepTimer_.Reset();
        }
    }
    if (autoStep_ && pauseCount_ == 0) runBuckets = true;
    else runBuckets = !(pauseCount_ != 0 && !stepPending_);

    if (runBuckets) {
        result = minDelta_;
        for (int b = 0; b < 4; ++b) {
            if (((schedule_[slot] >> b) & 1u) == 0) continue;
            if (!buckets_[b].empty()) {
                const std::uint32_t last = lastBucketTime_[b];
                std::uint32_t time = currentTickTime_;
                if (stepPending_) {
                    time = stepDelta_ + last;
                    currentTickTime_ = time;
                }
                std::uint32_t delta = time - last;
                if (maxDelta_ <= delta) delta = maxDelta_;
                if (delta <= minDelta_) delta = minDelta_;
                const std::uint32_t previousResult = result;
                SendTick(b, delta, [skip](cIGZMessageTarget2* object) { return !skip || !skip(object); });
                result = minDelta_ < previousResult ? previousResult : delta;
            }
            lastBucketTime_[b] = currentTickTime_;
            if (!skip) onlyBucketTime_[b] = currentTickTime_;
        }
        if (stepPending_) stepPending_ = false;
    }
    inTick_ = false;
    if (!delayed_.empty()) DoDelayedAdditionsAndRemovals();
    return result;
}

void cSC4AnimationTickManager::SetMinAndMaxTickTimeDeltas(std::uint32_t minimum, std::uint32_t maximum) {   // 0x1003662e6
    minDelta_ = minimum;
    maxDelta_ = maximum;
    if (minimum == 0) {
        minDelta_ = 1;
        minimum = 1;
    }
    if (maximum < minimum) maxDelta_ = minimum;
}

void cSC4AnimationTickManager::PauseAnimationSystem(bool pause) {   // 0x100366280
    if (pause) {
        if (autoStep_ && pauseCount_ < 1) autoStepTimer_.Restart();
        ++pauseCount_;
    } else {
        --pauseCount_;
    }
}

void cSC4AnimationTickManager::EnableAutoStep(bool enable, std::uint32_t interval) {   // 0x10036634e
    autoStepInterval_ = interval;
    if (autoStep_ == enable) return;
    autoStep_ = enable;
    if (enable) autoStepTimer_.Restart();
    else autoStepTimer_.Reset();
}

void cSC4AnimationTickManager::StepAnimationSystem() {   // 0x10036630a
    if (IsAnimationSystemPaused()) stepPending_ = true;
    else PauseAnimationSystem(true);
}

bool cSC4AnimationTickManager::DoMessage(cIGZMessage2* message) {   // 0x1003655e6: reads the type and ignores it
    (void)message->GetType();
    return true;
}

// ---- persistence --------------------------------------------------------------------------------------------------------------

bool cSC4AnimationTickManager::Write(cIGZOStream& stream) const {   // 0x100365236
    stream.SetUint16(1);
    for (const auto& bucket : buckets_) {
        stream.SetUint32(static_cast<std::uint32_t>(bucket.size()));
        for (cIGZMessageTarget2* object : bucket) SC4WriteGZSerializable(stream, SC4IsGZSerializable(object) ? object : nullptr);
    }
    return !stream.GetError();
}

bool cSC4AnimationTickManager::Read(cIGZIStream& stream) {   // 0x1003652d8
    std::uint16_t version = 0;
    stream.GetUint16(version);
    if (version != 1) return false;
    for (auto& bucket : buckets_) {
        std::uint32_t count = 0;
        stream.GetUint32(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            void* raw = nullptr;
            SC4ReadGZSerializable(stream, 0x452294aa, &raw, false);
            if (raw) bucketRanks_.Add(static_cast<cIGZMessageTarget2*>(raw));
            if (raw) bucket.insert(static_cast<cIGZMessageTarget2*>(raw));   // the read reference becomes the bucket's
        }
    }
    return !stream.GetError();
}

}  // namespace sc4
