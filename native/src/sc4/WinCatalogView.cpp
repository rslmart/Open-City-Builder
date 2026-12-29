#include <algorithm>

#include "gz/RZDraw.h"
#include "sc4/Submenus.h"
#include "sc4/WinCatalogView.h"
#include "sc4/WinTertiaryMenuFrame.h"

namespace sc4 {

namespace {
ICatalogViewHost* g_host = nullptr;
void Sound(std::uint32_t id) {
    if (g_host) g_host->PlaySound(id);
}
}  // namespace

ICatalogViewHost* CatalogViewHost() { return g_host; }
void SetCatalogViewHost(ICatalogViewHost* host) { g_host = host; }

cSC4WinCatalogView::cSC4WinCatalogView(cIGZWinMgr* mgr) : cGZWin(mgr) {}

cSC4WinCatalogView::~cSC4WinCatalogView() {
    cSC4WinCatalogView::Shutdown();
    if (unknown1a0_) unknown1a0_->Release();
    if (callout_) callout_->Release();
    if (font_) font_->Release();
    // flashTimer_ and the item vector go with the members (the vector is not cleared of references here, as in the original)
}

bool cSC4WinCatalogView::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cISC4WinCatalogView) {
        *out = static_cast<cISC4WinCatalogView*>(this);
        AddRef();
        return true;
    }
    return cGZWin::QueryInterface(iid, out);
}

bool cSC4WinCatalogView::Init() {
    if (!get_init_flag()) {
        SetFlag(0x10000, false);
        SetFlag(4, true);
        cGZWin::Init();
        if (!font_) SetTextFontStyle(kCatalogDefaultFontStyle);
        SetScrollPosition(0);
    }
    return true;
}

bool cSC4WinCatalogView::Shutdown() {
    if (!get_init_flag()) return true;
    if (flashTimer_.IsRunning()) flashTimer_.Stop();
    Clear();
    if (gz::IWinFont* font = font_) {
        font_ = nullptr;
        font->Release();
    }
    if (callout_) {
        ChildDelete(callout_->AsIGZWin());
        if (cISC4WinCalloutBox* box = callout_) {
            callout_ = nullptr;
            box->Release();
        }
    }
    if (cIGZUnknown* u = unknown1a0_) {
        unknown1a0_ = nullptr;
        u->Release();
    }
    return cGZWin::Shutdown();
}

void cSC4WinCatalogView::SetCalloutBox(cISC4WinCalloutBox* box) {
    cISC4WinCalloutBox* old = nullptr;
    if (callout_) {
        ChildDelete(callout_->AsIGZWin());
        old = callout_;
    }
    cISC4WinCalloutBox* current = old;
    if (old != box) {
        if (box) box->AddRef();
        callout_ = box;
        current = box;
        if (old) {
            old->Release();
            current = callout_;
        }
    }
    if (current) ChildAdd(current->AsIGZWin());
}

void cSC4WinCatalogView::Clear() {
    for (cISC4CatalogItem* item : items_) item->Release();
    items_.clear();
    count_ = 0;
}

void cSC4WinCatalogView::AddItem(cISC4CatalogItem* item) {
    item->AddRef();
    items_.push_back(item);
    ++count_;
}

cISC4CatalogItem* cSC4WinCatalogView::GetItemByID(int id) {
    for (cISC4CatalogItem* item : items_) {
        if (static_cast<int>(item->GetItemID()) == id) return item;
    }
    return nullptr;
}

bool cSC4WinCatalogView::SetEnabledAllItemsExceptItemWithID(std::uint32_t id, bool enabled) {
    bool found = false;
    for (cISC4CatalogItem* item : items_) {
        if (item->GetItemID() == id) {
            found = true;
        } else {
            item->SetEnabled(enabled);
        }
    }
    return found;
}

bool cSC4WinCatalogView::GetItemPositionByID(std::uint32_t id, int& x, int& y) {
    int index = 0;
    for (cISC4CatalogItem* item : items_) {
        if (item->GetItemID() == id) {
            x = static_cast<int>(itemWidth_) + 0x10;
            y = static_cast<int>(itemHeight_) / 2 + static_cast<int>(itemSpacing_ + itemHeight_) * (index - scroll_);
            WindowToScreenCoordinates(x, y);   // vslot 0x1e0
            return true;
        }
        ++index;
    }
    return false;
}

bool cSC4WinCatalogView::FlashItemByID(std::uint32_t id, std::uint32_t count, std::uint32_t period) {
    if (id == 0xffffffffu) {
        if (flashTimer_.IsRunning()) flashTimer_.Stop();
        flashIndex_ = 0;
        flashCount_ = static_cast<int>(count);
        return false;
    }
    int index = 0;
    for (cISC4CatalogItem* item : items_) {
        if (item->GetItemID() == id) {
            if (flashTimer_.IsRunning()) flashTimer_.Stop();
            flashIndex_ = index;
            flashCount_ = static_cast<int>(count);
            flashTimer_.SetCallbackFunction(&FlashTimerCallback, this);
            flashTimer_.SetSide(cRZCallbackTimer::kWindow);
            flashTimer_.StartPeriodic(period, nullptr);
            return true;
        }
        ++index;
    }
    return false;
}

void cSC4WinCatalogView::FlashTimerCallback(void* view) {
    auto* self = static_cast<cSC4WinCatalogView*>(view);
    cGZWin* window = self;
    window->PostMsg(window, kCatalogMsgFlashTick, 0, 0, 0);
}

cISC4CatalogItem* cSC4WinCatalogView::GetHighlightedItem() {
    return (highlighted_ < 0 || count_ <= highlighted_) ? nullptr : items_[highlighted_];
}

cISC4CatalogItem* cSC4WinCatalogView::GetSelectedItem() {
    return (selected_ < 0 || count_ <= selected_) ? nullptr : items_[selected_];
}

std::uint32_t cSC4WinCatalogView::GetSelectedItemID() {
    return (selected_ < 0 || selected_ >= count_) ? 0 : items_[selected_]->GetItemID();
}

void cSC4WinCatalogView::SetSelectedItemByID(std::uint32_t id) {
    int found = -1;
    for (int i = 0; i < count_; ++i) {
        if (items_[i]->GetItemID() == id) {
            found = i;
            break;
        }
    }
    selected_ = found;
}

void cSC4WinCatalogView::SetItemSize(std::uint32_t width, std::uint32_t height, std::uint32_t spacing) {
    itemWidth_ = width;
    itemHeight_ = height;
    itemSpacing_ = spacing;
}

cRZPoint cSC4WinCatalogView::CalcPreferredSize(std::uint32_t itemCount) {
    cRZPoint size;
    size.x = static_cast<std::int32_t>(itemWidth_);
    size.y = itemCount == 0 ? 0 : static_cast<std::int32_t>((itemHeight_ + itemSpacing_) * itemCount - itemSpacing_);
    return size;
}

void cSC4WinCatalogView::SetShelf(const CatalogShelf& shelf) {
    shelf_ = shelf;
    SetTextFontStyle(kCatalogShelfFontStyle);
}

cRZRect cSC4WinCatalogView::EntryRect(int index) const {
    const int width = (area_.right - area_.left) / shelf_.columns, row = RowOf(index) - scroll_, left = index % shelf_.columns * width;
    if (index < 0 || index >= count_ || row < 0 || row >= VisibleRows()) return {};
    return {left, row * shelf_.entryHeight, left + width, (row + 1) * shelf_.entryHeight};
}

int cSC4WinCatalogView::VisibleRows() const {
    if (IsShelf()) return (area_.bottom - area_.top) / shelf_.entryHeight;
    return ((area_.bottom - area_.top) + static_cast<int>(itemSpacing_)) / static_cast<int>(itemSpacing_ + itemHeight_);
}

void cSC4WinCatalogView::SetScrollPosition(int position) {
    const int visible = VisibleRows();
    const int rows = count_ == 0 ? 0 : RowOf(count_ - 1) + 1;
    const int limit = rows - visible;
    const int clampedHigh = position < limit ? position : limit;
    const int clamped = clampedHigh >= 0 ? clampedHigh : 0;
    if (scroll_ != clamped) {
        scroll_ = clamped;
        InvalidateSelfAndParents();
    }
    if (cIGZWin* parent = GetParentWin()) {
        void* target = nullptr;
        if (parent->QueryInterface(kCatalogViewScrollTargetIID, &target) && target) {
            // Windows 0x0079a6c8..0x0079a6f8: the parent menu frame's EnableScrollArrow (interface vslot 0x1c)
            auto* frame = static_cast<cISC4WinTertiaryMenuFrame*>(target);
            frame->EnableScrollArrow(clampedHigh > 0, clamped < rows - visible);
            frame->Release();
        }
    }
}

void cSC4WinCatalogView::ChangeScrollPos(int delta) {
    const int before = scroll_;
    SetScrollPosition(delta + before);
    if (before != scroll_) Sound(kCatalogSoundScroll);
}

bool cSC4WinCatalogView::DoMessage(cGZMessage& message) {
    if (message.type == kCatalogMsgFlashTick) {
        if (flashCount_ == 0) {
            if (flashTimer_.IsRunning()) flashTimer_.Stop();
        } else {
            --flashCount_;
        }
        return true;
    }
    if (message.type == kCatalogMsgScroll) {
        ChangeScrollPos(static_cast<int>(message.param1));
        return true;
    }
    return cGZWin::DoMessage(message);
}

void cSC4WinCatalogView::SetTextFontStyle(std::uint32_t style) {
    gz::IWinFontSource* source = gz::WinFontSource();
    gz::IWinFont* font = source ? source->Font(style) : nullptr;
    gz::IWinFont* old = font_;
    if (old != font) {
        if (font) font->AddRef();
        font_ = font;
        if (old) old->Release();
    }
}

void cSC4WinCatalogView::SetHighlightedItem(int index) {
    if (highlighted_ == index) return;
    highlighted_ = index;
    InvalidateSelfAndParents();
    if (!callout_) return;
    cIGZWin* calloutWindow = callout_->AsIGZWin();
    if (highlighted_ < 0) {
        calloutWindow->HideWindow();
        return;
    }
    cISC4CatalogItem* item = items_[highlighted_];
    cRZRect constraint = callout_->GetConstraintRect();
    cRZString title(item->GetName());
    if (item->GetCost() != 0 && font_) {
        title.AppendChars(" - ", 3);
        const std::string money = g_host ? g_host->MakeMoneyString(item->GetCost()) : std::string();
        title.AppendChars(money.data(), static_cast<std::uint32_t>(money.size()));
    }
    cRZPoint at;
    cRZRect avoid{0, 0, 0, 0};
    if (IsShelf()) {   // over the shelf, above its middle: beside an entry it would lie on the next one
        const cRZRect entry = EntryRect(highlighted_);
        at.x = (entry.left + entry.right) / 2;
        at.y = entry.top;
        avoid.top = -entry.top - shelf_.clear;
    } else {
        at.x = static_cast<int>(itemWidth_) + 0x10;
        at.y = static_cast<int>(itemHeight_) / 2 + static_cast<int>(itemSpacing_ + itemHeight_) * (highlighted_ - scroll_);
    }
    WindowToScreenCoordinates(at.x, at.y);
    if (!IsShelf()) constraint.left = at.x;
    callout_->SetTitle(title);
    callout_->SetText(item->GetDescription());
    callout_->SetPointOfInterest(at);
    callout_->SetAvoidanceRect(avoid);
    callout_->SetConstraintRect(constraint);
    calloutWindow->ShowWindow();
}

bool cSC4WinCatalogView::MakeItemVisible(std::uint32_t id) {
    const int visible = VisibleRows();
    int index = 0;
    for (cISC4CatalogItem* item : items_) {
        if (item->GetItemID() == id) {
            index = RowOf(index);
            const auto position = static_cast<std::uint32_t>(index);
            if (position < static_cast<std::uint32_t>(scroll_)) {
                SetScrollPosition(index);
            } else if (position >= static_cast<std::uint32_t>(scroll_ + visible)) {
                SetScrollPosition(1 - visible + index);
            }
            return true;
        }
        ++index;
    }
    return false;
}

bool cSC4WinCatalogView::GZOnMouseMove(int x, int y, std::uint32_t) {
    if (IsShelf()) {
        const int end = std::min(count_, (scroll_ + VisibleRows()) * shelf_.columns);
        int hit = scroll_ * shelf_.columns;
        for (; hit < end; ++hit)
            if (const cRZRect at = EntryRect(hit); x >= at.left && x < at.right && y >= at.top && y < at.bottom) break;
        SetHighlightedItem(hit < end ? hit : -1);
        return true;
    }
    int row = (y - static_cast<int>(itemSpacing_) / 2) / static_cast<int>(itemHeight_ + itemSpacing_);
    if (row < 0 || (row += scroll_, count_ <= row)) row = -1;
    SetHighlightedItem(row);
    return true;
}

bool cSC4WinCatalogView::GZOnMouseExit(cIGZWin*) {
    SetHighlightedItem(-1);
    return true;
}

// Port (built-in mod "simthread"): a click needs the city if what the notification target does with it does: a submenu's button goes to its
// toolbar window.
bool cSC4WinCatalogView::InputFree(const cGZMessage& m) const {
    if (!IsMouse(m)) return m.type == kCatalogMsgScroll || m.type == kCatalogMsgFlashTick;
    if (m.type != kGZMsgMouseUpL || highlighted_ < 0 || !items_[highlighted_]->GetEnabled()) return true;   // nothing is chosen
    cISC4CatalogItem* item = items_[highlighted_];
    if (submenus::On() && item->GetItemType() == submenus::kSubmenuItemType && submenus::Current().lastTarget)
        return TakesFree(submenus::Current().lastTarget, cGZMessage{kGZMsgCommand, 0x287259f6u, submenus::kVirtualSubmenuButton, item->GetItemID()});
    return TakesFree(notify_, cGZMessage{kGZMsgCommand, kCatalogMsgItemChosen, item->GetItemType(), item->GetItemID()});
}

bool cSC4WinCatalogView::GZOnMouseUpL(int, int, std::uint32_t) {
    if (highlighted_ < 0 || !items_[highlighted_]->GetEnabled()) {
        Sound(kCatalogSoundDisabled);
        return true;
    }
    cISC4CatalogItem* item = items_[highlighted_];
    // memo.submenus.dll (Windows 0079a984): a submenu button is sent to the toolbar window it was opened from as that window's
    // button click, with the submenu as its id.
    if (submenus::On() && item->GetItemType() == submenus::kSubmenuItemType && submenus::Current().lastTarget)
        PostMsg(submenus::Current().lastTarget, kGZMsgCommand, 0x287259f6u, submenus::kVirtualSubmenuButton, item->GetItemID());
    else
        PostMsg(notify_, kGZMsgCommand, kCatalogMsgItemChosen, item->GetItemType(), item->GetItemID());
    selected_ = highlighted_;
    Sound(kCatalogSoundScroll);
    return true;
}

bool cSC4WinCatalogView::GZOnMouseWheel(int x, int y, std::uint32_t modifiers, int delta) {
    // delta * -0x1b4e81b5 >> 32, then >> 5 rounding towards zero: about -delta / 300 rows
    const int high = static_cast<int>((static_cast<std::int64_t>(delta) * -0x1b4e81b5LL) >> 32);
    // The game's wheel sends 120 a notch, nothing by that rule; the shelf takes a row for each.
    ChangeScrollPos(IsShelf() ? -delta / 120 : (high >> 5) - (high >> 31));
    return GZOnMouseMove(x, y, modifiers);
}

void cSC4WinCatalogView::DrawIcon(int index, int left, int top) {
    cISC4CatalogItem* item = items_[index];
    int sourceLeft;
    const int width = static_cast<int>(itemWidth_);
    if (!item->GetEnabled()) {
        sourceLeft = 0;
    } else if (index == highlighted_ || (index == flashIndex_ && (flashCount_ & 1))) {
        sourceLeft = width * 3;
    } else {
        sourceLeft = width << (index == selected_ ? 1 : 0);
    }
    const cRZRect source{sourceLeft, 0, sourceLeft + width, static_cast<int>(itemHeight_)};
    const cRZRect dest{left, top, left + width, top + static_cast<int>(itemHeight_)};
    if (drawBuffer_ && drawBuffer_->Lock(0x8010)) {
        ICatalogViewHost* host = CatalogViewHost();
        if (!host || !host->BlitIcon(drawBuffer_, item->GetIcon(), source, dest))
            drawBuffer_->Blt(static_cast<IWinBuffer*>(item->GetIcon()), source, dest);   // vslot 0xf8; the icon is a buffer
        drawBuffer_->Unlock(0x8010);
    }
}

void cSC4WinCatalogView::DrawEntry(int index) {
    cISC4CatalogItem* item = items_[index];
    cRZRect at = EntryRect(index);
    at = {at.left + drawArea_.left, at.top + drawArea_.top, at.right + drawArea_.left, at.bottom + drawArea_.top};
    cIGZBuffer* ground = index == selected_ ? shelf_.marked : index == highlighted_ && item->GetEnabled() ? shelf_.pointed : nullptr;
    if (auto* context = static_cast<gz::cIGZDrawContext*>(drawContext_); context && ground)
        RZDrawBltEdge(context, ground, {0, 0, static_cast<int>(ground->Width()) / 3, static_cast<int>(ground->Height()) / 3},
                      {at.left + 1, at.top, at.right - 1, at.bottom}, true);
    if (item->GetIcon()) DrawIcon(index, at.left + 4, at.top + (shelf_.entryHeight - static_cast<int>(itemHeight_)) / 2);
    if (!font_) return;
    // the name's words on one line, or on two with what is too much cut off (the callout has it whole), and the price
    const int left = at.left + static_cast<int>(itemWidth_) + 8, width = at.right - 4 - left, height = font_->GlyphHeight();
    const cIGZString& name = item->GetName();
    const std::uint32_t first = font_->WordsToFitInWidth(name.Data(), name.Strlen(), width, nullptr, 2);
    cRZString lines[3];
    int count = 0;
    lines[count++].AssignFromChars(name.Data(), first);
    if (first < name.Strlen()) {
        cRZString& rest = lines[count++];
        rest.AssignFromChars(name.Data() + first, name.Strlen() - first);
        font_->FormatForEllipsis(rest, cRZString("..."), {0, 0, width, height}, false);
    }
    if (item->GetCost() != 0 && g_host) lines[count++] = cRZString(g_host->MakeMoneyString(item->GetCost()).c_str());
    const std::uint32_t ink = ConvertPackedRGBToNative(item->GetEnabled() ? 0x17283b : 0x808a94);
    int y = at.top + (shelf_.entryHeight - count * height) / 2;
    for (int i = 0; i < count; ++i, y += height) font_->DrawText(drawBuffer_, left, y, lines[i].Data(), lines[i].Strlen(), ink, gz::kWinUnsetTextColor, nullptr, 0);
}

bool cSC4WinCatalogView::GZPaint() {
    const int rows = VisibleRows();
    if (IsShelf()) {
        for (int i = scroll_ * shelf_.columns; i < std::min(count_, (scroll_ + rows) * shelf_.columns); ++i) DrawEntry(i);
        return true;
    }
    int y = drawArea_.top;
    for (int i = 0; i < rows; ++i) {
        const int index = scroll_ + i;
        if (count_ <= index) return true;
        if (items_[index]->GetIcon()) {
            DrawIcon(index, drawArea_.left, y);
            y += static_cast<int>(itemHeight_ + itemSpacing_);
        }
    }
    return true;
}

}  // namespace sc4
