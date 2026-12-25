// A resource factory whose reading does what a test says: `onRead(key)` runs inside SerialRead, on the thread that loads.
#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <thread>

#include "gz/cGZPersistResourceManager.h"

constexpr std::uint32_t kWaitingType = 0x57a17000;

struct WaitingBlob final : cGZPersistResource {
    static inline std::atomic<int> alive{0};
    static inline std::atomic<std::thread::id> lastDiedOn{};
    WaitingBlob() { ++alive; }
    ~WaitingBlob() override { lastDiedOn = std::this_thread::get_id(); --alive; }
};

struct WaitingFactory final : cGZPersistResourceFactory {
    using cGZPersistResourceFactory::CreateInstance;
    std::function<void(const cGZPersistResourceKey&)> onRead;
    std::atomic<bool> refuses{false};
    bool CreateInstance(std::uint32_t type, std::uint32_t iid, void** out) override {
        if (type != kWaitingType) return false;
        auto* blob = new WaitingBlob();
        blob->AddRef();
        const bool ok = blob->QueryInterface(iid, out);
        blob->Release();
        return ok;
    }
    bool SerialRead(cIGZPersistResource& resource, cIGZPersistDBSerialRecord&) override {
        if (onRead) onRead(resource.GetKey());
        return !refuses;
    }
    bool SerialWrite(cIGZPersistResource&, cIGZPersistDBSerialRecord& record) override { return record.SetFieldUint8(1); }
};

// True as soon as `done` is, false after 5 s: a lock that is held too long fails its test and does not hang it.
template <class Done> bool WaitUntil(Done done) {
    for (int i = 0; i < 5000 && !done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return done();
}
