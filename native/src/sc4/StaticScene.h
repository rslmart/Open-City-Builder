// The city's side of the static view (built-in mod "simthread", port; the drawing's side is render/scene/StaticDrawing.h): which
// things of the renderer's grid are in the static view, where, and what has to be redrawn. Made with the dynamic view's scene
// (cSC43DRender::EnableMovers); every call is made with the city lock held.
//
// The reports (a model inserted, removed, moved, changed) only mark what they touch: a quadrant whose list or whose things' static
// flag changed (SC4QuadGrid::changes), a thing whose box did. Extract sends the marked ones as they are then. However many reports
// come between two pictures, and in a city that is just loading, a thing is sent once; and while the drawing has much to read,
// nothing is sent and the marks stay. So there is no overflow and no copy of the whole city to get over one. Another grid (zoom,
// rotation) sends all the lists, not the boxes.
#pragma once

#include <bit>
#include <cstdint>
#include <utility>
#include <vector>

#include "platform/CityLock.h"
#include "render/scene/StaticDrawing.h"
#include "sc4/Render3D.h"

class cStaticScene {
public:
    cStaticScene() { BeginEpoch(); }
    ~cStaticScene() { Drop(); }

    // Another city, or the end of this one: no element keeps a number, nothing sent before is drawn again.
    void BeginEpoch() {
        static std::uint32_t epochs = 0;   // over all renderers
        const bool pending = everything_ || !redraws_.empty();
        Drop();
        everything_ = pending;
        drawing.link.BeginEpoch(++epochs);
    }
    // The element's number (SC43DGridElement::thing), plus one; a static one gets it when it is first met.
    std::uint32_t Number(SC43DGridElement& element) {
        platform::AssertCityOwner("cStaticScene::Number");
        if (element.thing != 0) return element.thing;
        if (free_.empty()) {
            element.thing = static_cast<std::uint32_t>(elements_.size()) + 1;
            elements_.push_back(&element);
        } else {
            element.thing = free_.back() + 1;
            free_.pop_back();
            elements_[element.thing - 1] = &element;
        }
        Moved(element);
        return element.thing;
    }
    void Moved(const SC43DGridElement& element) {   // its box is another one
        if (element.thing == 0) return;
        const std::uint32_t page = (element.thing - 1) / scene::kThingsPerPage;
        if (page >= pages_.size()) pages_.resize(page + 1);
        if (pages_[page].marked == 0) markedPages_.push_back(page);
        pages_[page].marked |= std::uint64_t{1} << ((element.thing - 1) % scene::kThingsPerPage);
    }
    void Replaced(SC43DGridElement& element) {   // it took over the number of the one before
        if (element.thing != 0) elements_[element.thing - 1] = &element;
    }
    void Gone(std::uint32_t thing) {   // the element with this number left the grid
        platform::AssertCityOwner("cStaticScene::Gone");
        if (thing == 0) return;
        elements_[thing - 1] = nullptr;
        left_.push_back(thing - 1);
    }
    s3d::cIS3DModelInstance* Model(std::uint32_t thing) const { return elements_[thing] ? elements_[thing]->model : nullptr; }
    void AllLists() {   // every element's static flag may have changed; also before its grid goes
        if (grid_) grid_->changes = nullptr;
        grid_ = nullptr;
    }

    void Redraw(const scene::Redraw& redraw) {
        if (!everything_) redraws_.push_back(redraw);
    }
    void RedrawEverything() {
        everything_ = true;
        redraws_.clear();
    }

    // Sends what is marked and publishes it. False: nothing new, or the drawing has too much to read still.
    bool Extract(SC4QuadGrid& grid) {
        platform::AssertCityOwner("cStaticScene::Extract");
        const bool all = grid_ == nullptr;
        if (!all && marked_.empty() && markedPages_.empty() && redraws_.empty() && !everything_) return false;
        FreeReturned();
        if (drawing.link.WaitingBytes() > kWaitingLimit) return false;
        const auto dimension = static_cast<std::uint32_t>(grid.Dimension());
        if (all) {
            for (const scene::StaticQuadrant*& last : quadrants_)
                if (last && quadrants_.size() != std::size_t{dimension} * dimension) Remove(last);   // the numbers mean other quadrants
            quadrants_.resize(std::size_t{dimension} * dimension);
            grid_ = &grid;
            grid.changes = &marked_;
            for (std::uint32_t at = 0; at < quadrants_.size(); ++at) SendQuadrant(grid, dimension, at);
        } else {
            for (const std::uint32_t at : marked_) SendQuadrant(grid, dimension, at);
        }
        marked_.clear();
        for (const std::uint32_t page : markedPages_) SendPage(page);
        markedPages_.clear();
        free_.insert(free_.end(), left_.begin(), left_.end());   // not before: no list that is sent names one of them
        left_.clear();
        if (everything_ || !redraws_.empty()) {
            auto* copy = new scene::StaticRedraws;
            copy->everything = std::exchange(everything_, false);
            copy->boxes = std::exchange(redraws_, {});
            const std::size_t bytes = sizeof *copy + copy->boxes.size() * sizeof(scene::Redraw);
            if (redrawHandle_) drawing.link.Change(redrawHandle_, copy, bytes);
            else redrawHandle_ = drawing.link.Insert(copy, bytes);
        }
        drawing.link.PacketBody().dimension = dimension;
        drawing.link.Publish();
        return true;
    }

    std::size_t Count() const { return elements_.size() - free_.size() - left_.size(); }
    struct Sent {
        std::uint64_t bytes = 0;
        std::uint32_t pages = 0, quadrants = 0;
    } sent;   // over the whole city
    unsigned redrawsChecked = 0, differences = 0;   // SC4_SCENECHECK's: static redraws, and those whose list was not the original walk's
    std::vector<scene::StaticDrawing::Entry> order, again;   // the redraw's things as they are drawn, and those with a further pass
    scene::StaticDrawing drawing;

private:
    static constexpr std::size_t kWaitingLimit = 8u << 20;
    struct Page {
        std::uint64_t marked = 0;                  // by place
        const scene::StaticPage* last = nullptr;   // what the drawing has or will read; alive until it is replaced
    };

    void Drop() {
        platform::AssertCityOwner("cStaticScene::Drop");
        for (SC43DGridElement* element : elements_)
            if (element) element->thing = 0;
        AllLists();
        elements_.clear();
        free_.clear();
        left_.clear();
        pages_.clear();
        markedPages_.clear();
        marked_.clear();
        quadrants_.clear();
        redraws_.clear();
        everything_ = false;
        redrawHandle_ = {};
        order.clear();
        again.clear();
        drawing.Drop();
        FreeReturned();
        sent = {};
    }
    void Remove(const scene::StaticQuadrant*& last) {
        drawing.link.Remove(last->handle);
        last = nullptr;
    }
    template <class Copy>
    void Send(const Copy*& last, Copy* copy, std::size_t bytes) {
        sent.bytes += bytes;
        if (last) copy->handle = last->handle;
        const scene::Handle handle = copy->handle;
        last = copy;
        if (handle) drawing.link.Change(handle, copy, bytes);
        else copy->handle = drawing.link.Insert(copy, bytes);
    }
    void SendQuadrant(SC4QuadGrid& grid, std::uint32_t dimension, std::uint32_t at) {
        const int x = static_cast<int>(at / dimension), z = static_cast<int>(at % dimension);
        SC4QuadGridQuadrant& quadrant = grid.Quadrant(x, z);
        quadrant.changed &= 1;
        list_.clear();
        for (SC4GridElement* base : quadrant.elements) {
            auto& element = static_cast<SC43DGridElement&>(*base);
            if ((element.flags & 0x8) == 0) continue;
            list_.push_back((Number(element) - 1) << 2 | (x <= element.x0 ? 1u : 0u) | (z <= element.z0 ? 2u : 0u));
        }
        const scene::StaticQuadrant*& last = quadrants_[at];
        if (last ? last->things == list_ : list_.empty()) return;   // only what moves came or went
        if (list_.empty()) return Remove(last);
        ++sent.quadrants;
        Send(last, new scene::StaticQuadrant(at, list_), sizeof(scene::StaticQuadrant) + list_.size() * sizeof(std::uint32_t));
    }
    void SendPage(std::uint32_t number) {
        Page& page = pages_[number];
        auto* copy = page.last ? new scene::StaticPage(*page.last) : new scene::StaticPage(number);
        for (std::uint64_t marked = std::exchange(page.marked, 0); marked != 0; marked &= marked - 1) {
            const auto place = static_cast<std::uint32_t>(std::countr_zero(marked));
            if (const SC43DGridElement* element = elements_[number * scene::kThingsPerPage + place]) copy->boxes[place] = element->Box();
        }
        ++sent.pages;
        Send(page.last, copy, sizeof *copy);
    }
    void FreeReturned() {
        drawing.link.FreeReturned([](scene::StaticResource* resource) {
            if (resource->kind == scene::StaticResource::Kind::Page) delete static_cast<scene::StaticPage*>(resource);
            else if (resource->kind == scene::StaticResource::Kind::Quadrant) delete static_cast<scene::StaticQuadrant*>(resource);
            else delete static_cast<scene::StaticRedraws*>(resource);
        });
    }

    SC4QuadGrid* grid_ = nullptr;                  // whose lists were sent; null: all are to be sent
    std::vector<SC43DGridElement*> elements_;      // by number; null: none
    std::vector<std::uint32_t> free_, left_;       // numbers without a thing; those that lost theirs since the last Extract
    std::vector<Page> pages_;
    std::vector<std::uint32_t> markedPages_, marked_, list_;
    std::vector<const scene::StaticQuadrant*> quadrants_;   // as Page::last
    std::vector<scene::Redraw> redraws_;
    bool everything_ = false;
    scene::Handle redrawHandle_;
};
