// A save that the simulation thread writes while the picture goes on (built-in mod "simthread", port): into a file of its own (cSC4App::SaveCityCopy, WriteCityAside),
// with the region's pictures from the city's file, for only the main thread draws. The auto save is one (app/NativeAutoSave.cpp); where the file has
// none it gets the stock picture.
// It is a call in the line of the tools' events (platform/ToolEvents.h): between two parts of the simulation, behind the input made before it, and
// never inside another save. Where the call finds that the city may not be saved now, the save stays due, and whoever wants it asks again.
// The city stands only until its bytes are collected. A thread that this save has for itself then packs them, closes the file and puts it in its place (Packing);
// the save is Done, and anyone told, when that file is whole. Whoever needs it before waits (Finish, Wait).
// The player's own save is another (app/NativeCitySave.cpp). All but Write is the main thread's.
// Who has what: until Write starts that thread, the call that writes has the segment, the streams, the list of objects and the temporary paths, with the
// city. From then on the segment, the held bytes and the paths are that thread's; it has nothing of the city, sends no message and takes no lock of the
// city's. The object `Way` is only read by it, but for `ms` and `failed`, which are the main thread's from Done on.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include "app/NativeBoot.h"
#include "app/NativeCityView.h"
#include "platform/CityLock.h"
#include "platform/PerfLog.h"
#include "platform/ToolEvents.h"
#include "sc4/App.h"
#include "sc4/ISC4City.h"

namespace native {

class SaveBeside {
public:
    using Rest = std::function<std::string()>;   // what is left of a save and needs no city. What it answers is Written::failed. None: it is over
    struct Work {
        std::function<bool()> may = {};     // by whoever has the city: now? Not asked when the city goes. None: always
        std::function<Rest()> write = {};   // ... collects it, or writes all of it
    };
    struct Written {
        double ms = 0;        // it took
        double waited = 0;    // the main thread for the city, since the save was asked for first, and for the file; with ms where that one wrote it
        bool byMain = false;
        std::string failed = {};   // what the player is to be told could not be saved; empty: nothing
    };

    // For the player's own: the city runs by itself and its file has the pictures. Found before anything is asked.
    static bool Can(const cSC4App& app) { return platform::CityRunsAlone() && app.CityFileHasPictures(); }
    // Wanted, but not asked for yet: Finish writes it. Not while it is on its way.
    void Keep(Work work) {
        const platform::CityLockState& lock = platform::CityLockData();
        if (!way_) way_ = std::make_shared<Way>(BootApplication()->GetCity(), lock.switches, lock.mainWaitAllMs);
        way_->work = std::move(work);
        way_->state = Due;
    }
    void Ask(Work work) {
        Keep(std::move(work));
        Ask();
    }
    void Ask() {   // the one that is kept
        way_->state = Asked;
        platform::BehindStep([way = way_] { Write(*way, false); });
    }
    bool OnItsWay() const { return way_ && way_->switches == platform::CityLockData().switches && way_->state != Due; }   // asked for, or not taken yet
    std::optional<Written> Take() {   // once, when it is written
        if (way_ && way_->switches != platform::CityLockData().switches) way_ = nullptr;   // that city went, and the call with it
        if (!way_ || way_->state != Done) return std::nullopt;
        const Written written{way_->ms, platform::CityLockData().mainWaitAllMs - way_->waitedBefore + way_->waited + (way_->byMain ? way_->ms : 0), way_->byMain, way_->failed};
        way_ = nullptr;
        return written;
    }
    // The city is about to go (cSC4App::CloseCity): one that runs is waited for, one that is due or asked for is written now, by this thread.
    std::optional<Written> Finish() {
        if (!way_ || way_->switches != platform::CityLockData().switches) return std::nullopt;
        const platform::CityExclusive whole("save");
        Write(*way_, true);
        Wait();
        return Take();
    }
    void Wait() {   // for the file of one that is being packed. With the city: its call is over then
        if (!way_ || !way_->packer.joinable()) return;
        const double began = platform::PerfNowMs();
        way_->packer.join();
        way_->waited += platform::PerfNowMs() - began;
    }
    void Forget() { way_ = nullptr; }   // it is not wanted any more
    void Cancel() {   // ... though it may be asked for already. With the city, and none is being packed (Wait)
        if (way_) way_->state = Done;
        way_ = nullptr;
    }

private:
    enum State { Due, Asked, Packing, Done };
    struct Way {
        Way(cISC4City* c, std::uint32_t s, double w) : city(c), switches(s), waitedBefore(w) {}
        ~Way() { if (packer.joinable()) packer.join(); }
        cISC4City* const city;
        const std::uint32_t switches;   // of the city lock: another number, and the city has gone
        const double waitedBefore;
        std::atomic<State> state{Due};
        Work work;          // changed only while no call has it (Due)
        double ms = 0;      // these three before Done
        bool byMain = false;
        std::string failed;
        double waited = 0;    // the main thread's: Wait
        std::thread packer;   // made by the call, joined by the main thread with the city, or with the last that holds this
    };
    static void Write(Way& way, bool leaves) {   // whoever has the city
        if (way.state >= Packing) return;
        cSC4App* const app = BootApplication();
        TakeCameraMail();   // where the drawing's camera went
        const bool now = leaves || (!platform::CityLockData().asking && (!way.work.may || way.work.may()));
        if (!now || !app || app->GetCity() != way.city || app->Saving() || way.city->IsSaveDisabled()) {
            way.state = Due;
            return;
        }
        const double began = platform::PerfNowMs();
        way.byMain = platform::OnMainThread();
        Rest rest = way.work.write();
        if (way.byMain || !rest) return End(way, began, rest);
        platform::PerfNote("city: save: the city went on after %.1f ms", platform::PerfNowMs() - began);
        way.state = Packing;
        way.packer = std::thread([&way, began, rest = std::move(rest)] {   // (`way` waits for it before it goes)
            End(way, began, rest);
            platform::PerfNote("city: save: the file %s after %.1f ms", way.failed.empty() ? "is whole" : "could not be written", way.ms);
        });
    }
    static void End(Way& way, double began, const Rest& rest) {
        if (rest) way.failed = rest();
        way.ms = platform::PerfNowMs() - began;
        way.state = Done;   // also where the file could not be written
    }

    std::shared_ptr<Way> way_;
};

}  // namespace native
