#include "gz/cGZMessageServer.h"

#include <algorithm>

bool cGZMessageServer::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cIGZMessageServer) {
        *out = static_cast<cIGZMessageServer*>(this);
        AddRef();
        return true;
    }
    if (iid == kGZIID_cIGZSystemService) {
        *out = static_cast<cIGZSystemService*>(this);
        AddRef();
        return true;
    }
    return cRZUnknown::QueryInterface(iid, out);
}

bool cGZMessageServer::Init() {
    if (GetMessageServerFramework()) GetMessageServerFramework()->AddTickClient(this);
    return true;
}

bool cGZMessageServer::Shutdown() {
    if (GetMessageServerFramework()) GetMessageServerFramework()->RemoveTickClient(this);
    return true;
}

// ---- sending ------------------------------------------------------------------------------------------

bool cGZMessageServer::MessageSend(const cGZMessage& message) {
    std::vector<std::shared_ptr<cIGZMessageTarget>> targets;
    if (message.type != 0) listeners_.Look([&](const Listeners& all) { if (const auto found = all.find(message.type); found != all.end()) targets = found->second; });
    cGZMessage copy = message;
    for (auto& target : targets) {
        target->DoMessage(copy);
        target.reset();
    }
    return true;
}

bool cGZMessageServer::AddNotification(cIGZMessageTarget* target, std::uint32_t messageType) {
    const std::lock_guard guard(notificationLock_);
    const auto found = listeners_.Now().find(messageType);
    if (found != listeners_.Now().end())
        for (const auto& existing : found->second) if (existing.get() == target) return true;
    target->AddRef();
    listeners_.Change([&](Listeners& all) { all[messageType].emplace_back(target, [](cIGZMessageTarget* gone) { gone->Release(); }); });
    return true;
}

bool cGZMessageServer::RemoveNotification(cIGZMessageTarget* target, std::uint32_t messageType) {
    const std::lock_guard guard(notificationLock_);
    if (!listeners_.Now().contains(messageType)) return true;
    listeners_.Change([&](Listeners& all) {
        auto& list = all[messageType];
        std::erase_if(list, [&](const auto& one) { return one.get() == target; });
        if (list.empty()) all.erase(messageType);
    });
    return true;
}

// ---- posting ------------------------------------------------------------------------------------------

bool cGZMessageServer::MessagePost(const cGZMessage& message, bool toFront) {
    std::lock_guard<std::recursive_mutex> guard(queueLock_);
    if (toFront) queue_.PushFront(message);
    else queue_.PushBack(message);
    return true;
}

bool cGZMessageServer::GeneralMessagePostToTarget(const cGZMessage& message, cIGZMessageTarget* target) {
    std::lock_guard<std::recursive_mutex> guard(generalLock_);
    general_.push_back({target, message});
    return true;
}

bool cGZMessageServer::CancelGeneralMessagePostsToTarget(cIGZMessageTarget* target) {
    std::lock_guard<std::recursive_mutex> guard(generalLock_);
    general_.erase(std::remove_if(general_.begin(), general_.end(),
                                  [&](const GeneralMessageTargetInfo& info) { return info.target == target; }),
                   general_.end());
    return true;
}

void cGZMessageServer::SendGeneralMessages() {
    std::unique_lock<std::recursive_mutex> lock(generalLock_);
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
            GeneralMessageTargetInfo info = general_.front();
            general_.pop_front();
            lock.unlock();
            info.target->DoMessage(info.message);
            lock.lock();
            counter = generalCounter_;
        }
        remaining = counter - 1;
        generalCounter_ = remaining;
        if (!(0 < counter)) break;
    }
}

bool cGZMessageServer::OnTick(std::uint32_t) {
    cGZMessage message;
    std::unique_lock<std::recursive_mutex> lock(queueLock_);
    const std::uint64_t limit = queue_.GetMessageCount() + delivered_;
    bool more = queue_.GetFrontMessage(message);
    while (more) {
        ++delivered_;
        lock.unlock();
        MessageSend(message);
        if (!alwaysClearQueue_ && limit <= delivered_) goto general;
        lock.lock();
        more = queue_.GetFrontMessage(message);
    }
    lock.unlock();
general:
    std::size_t pending;
    {
        std::lock_guard<std::recursive_mutex> guard(generalLock_);
        pending = general_.size();
    }
    if (pending != 0) SendGeneralMessages();
    return true;
}

std::uint32_t cGZMessageServer::GetMessageQueueSize() {
    std::lock_guard<std::recursive_mutex> guard(queueLock_);
    return queue_.GetMessageCount();
}
