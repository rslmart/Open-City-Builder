// The "Search" window (ours). The window is a child of the city view that does not stop the city; its line has the keys while it is
// open, its list shows kSearchRows of the matches at once. Only what is shown is made into controls' contents, so a key costs the same
// for any number of buildings but for the matching.
#include "app/NativeSearch.h"
#include "app/UiScriptText.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include "gz/WinBMP.h"
#include "gz/WinGen.h"
#include "gz/WinInterfaces.h"
#include "gz/WinLineInput.h"
#include "gz/WinMgrBase.h"
#include "gz/WinProc.h"
#include "gz/WinScrollbar.h"
#include "gz/WinSlider.h"
#include "gz/WinText.h"
#include "gz/WinTextEdit.h"
#include "platform/MainSide.h"
#include "platform/ToolEvents.h"
#include "rz/cRZAutoRefCount.h"
#include "rz/cRZString.h"
#include "rz/TextEncoding.h"
#include "sc4/DialogWinProcs.h"
#include "sc4/SC4Utilities.h"
#include "sc4/SLBuffer.h"
#include "sc4/View3DWin.h"

namespace native {
namespace {

// The letters of U+00C0..U+017F without their accents, lower case ("*": as it is).
constexpr const char* kPlain[] = {
    "a", "a", "a", "a", "a", "a", "ae", "c", "e", "e", "e", "e", "i", "i", "i", "i", "d", "n", "o", "o", "o", "o", "o", "*", "o", "u", "u", "u",
    "u", "y", "th", "ss", "a", "a", "a", "a", "a", "a", "ae", "c", "e", "e", "e", "e", "i", "i", "i", "i", "d", "n", "o", "o", "o", "o", "o", "*",
    "o", "u", "u", "u", "u", "y", "th", "y"};   // U+00C0..U+00FF
// U+0100..U+017F: how many code points in turn have the letter.
constexpr std::pair<const char*, unsigned> kExtended[] = {{"a", 6}, {"c", 8}, {"d", 4},  {"e", 10}, {"g", 8}, {"h", 4},  {"i", 10}, {"ij", 2},
                                                     {"j", 2}, {"k", 3}, {"l", 10}, {"n", 9},  {"o", 6}, {"oe", 2}, {"r", 6},  {"s", 8},
                                                     {"t", 6}, {"u", 12}, {"w", 2}, {"y", 3},  {"z", 6}, {"s", 1}};

constexpr std::uint32_t kSearchMore = 0x0cbc4f26u;   // posted to the window: read the next part, in a later frame

struct Item {
    sc4::BuildingRow row;
    std::string folded;
};

class SearchProc final : public gz::cIGZWinProc, public platform::HearsInput {
public:
    SearchProc(sc4::cSC4View3DWin& view, cIGZWin& window)
        : view_(view), window_(window), rewards_(view.Host() && view.Host()->RewardsUnlocked()) {}

    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 1 && iid != gz::kGZIID_cIGZWinProc) return false;
        *out = static_cast<gz::cIGZWinProc*>(this);
        AddRef();
        return true;
    }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override {
        if (--refs_ == 0) { delete this; return 0; }
        return refs_;
    }
    bool HearsFree(const cGZMessage&) const override { return true; }   // it touches its windows; the city by CityCall

    void Start() {
        Read();
        Render();
    }

    bool DoWinProcMessage(cIGZWin* window, cGZMessage& m) override {
        if (closed_) return false;
        const bool onList = window->GetID() == kSearchList;
        switch (m.type) {
            case gz::kWinMgrMsgKeyPreview:
                if (UnderDialog()) return false;   // a dialog that is a child of the city view: its keys are its own
                return Key(reinterpret_cast<cIGZWin*>(m.param1), *reinterpret_cast<cGZMessage*>(m.param3));
            case gz::kWinMgrMsgKeyUnhandled: return true;   // a key that the line did not want starts nothing above
            case gz::kTextEditMsgChanged: Typed(); return true;
            case kSearchMore: Read(); return true;
            case kGZMsgCommand:
                if (m.param1 != gz::kGZSliderValueChanged || m.param2 != kSearchScroll) return false;
                if (auto* bar = As<gz::cIGZWinSlider>(kSearchScroll, gz::kGZIID_cIGZWinSlider)) ScrollTo(bar->GetValue());
                return true;
            case kGZMsgMouseWheel: ScrollTo(top_ - static_cast<std::int16_t>(m.param3 & 0xffff) / 120); return true;
            case kGZMsgMouseDownL:
                if (onList) pressed_ = RowAt(static_cast<int>(static_cast<std::int16_t>(m.param2)));
                return onList;
            case kGZMsgMouseUpL: {
                if (!onList) return false;
                const int at = RowAt(static_cast<int>(static_cast<std::int16_t>(m.param2)));
                if (at >= 0 && at == std::exchange(pressed_, -1)) {
                    mark_ = at, moved_ = true;
                    Render();
                    Take();
                }
                return true;
            }
            default: return false;
        }
    }

private:
    cIGZWin* Child(std::uint32_t id) const { return window_.GetChildWindowFromIDRecursive(id); }
    template <class T>
    T* As(std::uint32_t id, std::uint32_t iid) const {
        cIGZWin* const child = Child(id);
        void* out = nullptr;
        if (!child || !child->QueryInterface(iid, &out) || !out) return nullptr;
        child->Release();   // borrowed: the window keeps it
        return static_cast<T*>(out);
    }
    std::string Line() const {
        cIGZWin* const line = Child(kSearchLine);
        return line ? std::string(line->GetCaption().ToChar()) : std::string();
    }
    bool UnderDialog() const {
        const auto* const mgr = dynamic_cast<gz::cGZWinMgrBase*>(window_.GetWindowManager());
        return mgr && mgr->ModalWindow();
    }
    int Count() const { return static_cast<int>(shown_.size()); }
    int RowAt(int y) const {
        const int at = top_ + y / kSearchRowHeight;
        return y >= 0 && y < kSearchRows * kSearchRowHeight && at < Count() ? at : -1;
    }

    // A key or a character, before the window that has the keys hears of it. That is the line, or the city after a click there.
    bool Key(cIGZWin* target, cGZMessage& m) {
        cIGZWin* const line = Child(kSearchLine);
        if (!line) return false;
        const bool stray = target != line;
        if (stray) {
            for (const std::uint32_t iid : {gz::kGZIID_cIGZWinTextEdit, gz::kGZIID_cIGZWinLineInput})
                if (void* out = nullptr; target->QueryInterface(iid, &out)) {   // another's line: its keys are its own
                    target->Release();
                    return false;
                }
            line->GetWindowManager()->GZSetFocus(line);
        }
        if (m.type == kGZMsgKeyDown) {
            const bool repeat = (m.param2 & 0x40000000u) != 0;
            if (!repeat) eat_ = 0;
            switch (m.param1) {
                case 0x26: Move(-1); return true;
                case 0x28: Move(1); return true;
                case 0x0d:
                    if (!repeat) read_ ? Take() : void(enter_ = true);   // before the whole list is there, the first may not be in it yet
                    return true;
                case 0x1b: Close(); return true;
                default: break;
            }
        } else if (m.type == kGZMsgCharacter) {
            // The letter of the key that opened it is not typed: an O, or what a keyboard of other letters has there, all its bytes.
            if (eat_ > 0) return --eat_, true;
            if (std::exchange(eat_, 0) < 0 && (m.param1 >= 0x80 || (m.param1 | 0x20) == 'o'))
                return eat_ = UTF8GetFollowByteCount(static_cast<unsigned char>(m.param1)), true;
            if (m.param1 < 0x20) return true;                                          // Return, Escape
        } else if (m.type == kGZMsgKeyUp) {
            eat_ = 0;   // that key gave no letter: the next is typed (an input method's)
        }
        if (stray) line->DoMessage(m);
        return stray;
    }

    void Read() {
        if (!view_.Host()) return;
        platform::CityCall(list_, [host = view_.Host(), part = reading_, rewards = rewards_] {
            host->SearchRows(*part, rewards);
            return part;
        }, [this](const std::shared_ptr<sc4::SearchRead>& part) { Add(*part); });
    }
    void Add(sc4::SearchRead& part) {
        for (sc4::BuildingRow& row : part.rows)
            if (ids_.insert(row.id).second) {
                std::string folded = SearchFold(row.name);
                items_.push_back({std::move(row), std::move(folded)});
            }
        read_ = part.Done();
        if (!read_) window_.PostMsg(&window_, kSearchMore, 0, 0, 0);
        Filter();
        if (read_ && std::exchange(enter_, false)) Take();
    }

    void Typed() {
        const std::string words = SearchFold(Line());
        if (words == words_) return;
        words_ = words;
        mark_ = top_ = 0, moved_ = enter_ = false;
        note_.clear();
        choice_.Cancel();
        Filter();
    }

    // The matches: every word somewhere in the name; a name that starts with one first, then by name. The mark stays on its building
    // once the player has moved it.
    void Filter() {
        std::vector<std::string_view> words;
        for (std::size_t at = 0; (at = words_.find_first_not_of(' ', at)) != std::string::npos;) {
            const std::size_t end = std::min(words_.find(' ', at), words_.size());
            words.push_back(std::string_view(words_).substr(at, end - at));
            at = end;
        }
        const std::uint32_t marked = moved_ && mark_ < Count() ? items_[shown_[mark_].second].row.id : 0;
        shown_.clear();
        for (std::size_t i = 0; i < items_.size(); ++i) {
            const std::string& name = items_[i].folded;
            bool all = true, start = false;
            for (const std::string_view word : words) {
                const std::size_t at = name.find(word);
                all = all && at != std::string::npos;
                start = start || at == 0;
            }
            if (all) shown_.push_back({start ? 0 : 1, i});
        }
        std::sort(shown_.begin(), shown_.end(), [this](const auto& a, const auto& b) {
            const Item &x = items_[a.second], &y = items_[b.second];
            return std::tie(a.first, x.folded, x.row.id) < std::tie(b.first, y.folded, y.row.id);
        });
        if (marked) {
            mark_ = 0;
            for (int i = 0; i < Count(); ++i)
                if (items_[shown_[i].second].row.id == marked) { mark_ = i; break; }
        }
        mark_ = std::clamp(mark_, 0, std::max(0, Count() - 1));
        KeepMarkInView();
        Render();
    }

    void KeepMarkInView() { top_ = std::clamp(std::clamp(top_, mark_ - kSearchRows + 1, mark_), 0, std::max(0, Count() - kSearchRows)); }
    void Move(int by) {
        if (shown_.empty()) return;
        mark_ = std::clamp(mark_ + by, 0, Count() - 1);
        moved_ = true;
        note_.clear();
        KeepMarkInView();
        Render();
    }
    void ScrollTo(int top) {
        top = std::clamp(top, 0, std::max(0, Count() - kSearchRows));
        if (top == top_) return;
        top_ = top;
        Render();
    }

    // The marked row is chosen: its state is asked again, and then its tool is taken if it can still be built.
    // (With the city beside, a step may come before the tool is made: known limit, as in the menus, whose open palette is not asked again.)
    void Take() {
        if (mark_ >= Count() || !view_.Host()) return;
        const sc4::BuildingRow& row = items_[shown_[mark_].second].row;
        auto ask = std::make_shared<sc4::SearchRead>();
        ask->types = {row.type};
        choice_.Cancel();
        platform::CityCall(choice_, [host = view_.Host(), ask, rewards = view_.Host()->RewardsUnlocked()] {   // the cheat as it is now
            host->SearchRows(*ask, rewards);
            return ask;
        }, [this, id = row.id](const std::shared_ptr<sc4::SearchRead>& answer) { Chosen(id, *answer); }, true);
    }
    void Chosen(std::uint32_t id, sc4::SearchRead& answer) {
        const auto item = std::find_if(items_.begin(), items_.end(), [id](const Item& i) { return i.row.id == id; });
        if (item == items_.end()) return;
        if (answer.rows.empty()) {
            note_ = item->row.name + " is no longer offered.";
            items_.erase(item);
            shown_.clear();   // its places in the list are stale
            return Filter();
        }
        item->row = std::move(answer.rows.front());
        // Grey now, with its reason; or a dialog came up before the answer: it keeps the keys, and the window stays for after it.
        if (!item->row.enabled || UnderDialog()) return Render();
        sc4::cSC4View3DWin& view = view_;
        const std::uint32_t lot = item->row.id;
        Close();
        view.InvokeCatalogItemCommand(0x6a2b245fu, lot, true);   // as a menu's item: the place-lot tool
    }

    // The window is hidden at once and deleted after this message: a click's window has to live through it.
    void Close() {
        closed_ = true;
        list_.Cancel();
        choice_.Cancel();
        window_.HideWindow();
        window_.SetID(0);
        cIGZWin* const view = view_.AsIGZWin();
        window_.GetWindowManager()->GZSetFocus(view);
        window_.PostMsg(view, kGZMsgDeleteChild, reinterpret_cast<std::uintptr_t>(&window_), 0, 0);
    }

    void Show(std::uint32_t id, bool show) const {
        if (cIGZWin* const child = Child(id)) show ? child->ShowWindow() : child->HideWindow();
    }
    void Say(std::uint32_t id, const std::string& text, std::uint32_t color) const {
        if (auto* line = As<gz::cIGZWinText>(id, gz::kGZIID_cIGZWinText)) {
            line->SetTextColor(color);
            line->SetCaption(cRZString(text.c_str()));
        }
    }
    cIGZBuffer* Icon(std::uint32_t icon) {
        auto [at, added] = icons_.try_emplace(icon);
        if (added) {
            cSLBuffer bitmap(cGZPersistResourceKey{0x856ddbac, 0x6a386d26, icon}, 1, false);
            if (cIGZBuffer* buffer = bitmap.GetBuffer()) {
                buffer->SetTransparency(window_.MakeFillColor(0xff, 0, 0xff));
                at->second = buffer;
            }
        }
        return at->second.get();
    }

    void Render() {
        const std::uint32_t ink = window_.MakeFillColor(63, 73, 103), grey = window_.MakeFillColor(128, 128, 128);
        for (int i = 0; i < kSearchRows; ++i) {
            const int at = top_ + i;
            const bool has = at < Count();
            Show(kSearchMark + i, has && at == mark_);
            for (const std::uint32_t id : {kSearchIcon, kSearchName, kSearchPrice}) Show(id + i, has);
            if (!has) continue;
            const sc4::BuildingRow& row = items_[shown_[at].second].row;
            const std::uint32_t color = row.enabled ? ink : grey;
            Say(kSearchName + i, row.name, color);
            cRZString money;
            if (row.cost) sc4::SC4MakeMoneyString(row.cost, money);
            Say(kSearchPrice + i, money.ToChar(), color);
            if (auto* picture = As<gz::cIGZWinBMP>(kSearchIcon + i, gz::kGZIID_cIGZWinBMP)) {
                const int frame = !row.enabled ? 0 : at == mark_ ? 3 : 1;   // the menu's strip: greyed, shown, -, lit
                picture->SetBMP(Icon(row.icon));
                picture->SetImageArea(cRZRect(frame * 44, 0, frame * 44 + 44, 44));
            }
        }
        const int hidden = std::max(0, Count() - kSearchRows);
        if (auto* bar = As<gz::cIGZWinSlider>(kSearchScroll, gz::kGZIID_cIGZWinSlider)) {
            bar->SetMinimumValue(0);
            bar->SetMaximumValue(hidden);
            bar->SetValue(top_);
            if (auto* scroll = As<gz::cIGZWinScrollbar>(kSearchScroll, gz::kGZIID_cIGZWinScrollbar); scroll && hidden)
                scroll->SetLineAndPageCount(hidden, (hidden + kSearchRows - 1) / kSearchRows);
            Show(kSearchScroll, hidden > 0);
        }
        // Under the list: why the marked one cannot be taken, else what there is to say.
        const sc4::BuildingRow* const marked = mark_ < Count() ? &items_[shown_[mark_].second].row : nullptr;
        Say(kSearchNote, !note_.empty()                ? note_
                         : marked && !marked->enabled  ? marked->reason
                         : !marked && !read_           ? "Listing the buildings..."
                         : !marked                     ? "No building has these words."
                                                       : "",
            ink);
        if (cIGZWin* const list = Child(kSearchList)) list->InvalidateSelfAndParents();   // it keeps its own picture
    }

    std::uint32_t refs_ = 0;
    sc4::cSC4View3DWin& view_;
    cIGZWin& window_;
    const bool rewards_;                                  // as a menu's click would ask
    std::vector<Item> items_;                             // every building read
    std::unordered_set<std::uint32_t> ids_;
    std::vector<std::pair<int, std::size_t>> shown_;      // the matches in order: rank, item
    std::string words_, note_;                            // what is typed, folded
    int mark_ = 0, top_ = 0, pressed_ = -1;               // rows of shown_
    bool moved_ = false, enter_ = false, read_ = false, closed_ = false;
    int eat_ = -1;                                        // -1: the O's own letter may still come; else its bytes still to come
    std::shared_ptr<sc4::SearchRead> reading_ = std::make_shared<sc4::SearchRead>();
    std::map<std::uint32_t, cRZAutoRefCount<cIGZBuffer>> icons_;
    platform::CityToken list_, choice_;
};

}  // namespace

std::string SearchFold(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            out += static_cast<char>(c >= 'A' && c <= 'Z' ? c + 0x20 : c);
            continue;
        }
        const auto next = i + 1 < text.size() ? static_cast<unsigned char>(text[i + 1]) : 0;
        if (c >= 0xd0 && c <= 0xd3 && (next & 0xc0) == 0x80) {   // Cyrillic, U+0400..U+04FF: lower case
            unsigned point = (c & 0x1fu) << 6 | (next & 0x3fu);
            if (point < 0x410) point += 0x50;
            else if (point < 0x430) point += 0x20;
            else if (((point >= 0x460 && point < 0x4c0) || point >= 0x4d0) && !(point & 1)) ++point;   // in pairs
            if (point == 0x451) point = 0x435;   // e with two dots, as the other accents
            out += static_cast<char>(0xc0 | point >> 6), out += static_cast<char>(0x80 | (point & 0x3f)), ++i;
            continue;
        }
        if (c < 0xc3 || c > 0xcd || (next & 0xc0) != 0x80) {   // outside U+00C0..U+036F: as it is
            out += static_cast<char>(c);
            continue;
        }
        const unsigned point = (c & 0x1fu) << 6 | (next & 0x3fu);
        ++i;
        const char* plain = point < 0x100 ? kPlain[point - 0xc0] : nullptr;
        if (point >= 0x100 && point < 0x180) {
            unsigned left = point - 0x100;
            for (const auto& [letter, count] : kExtended) {
                if (left < count) { plain = letter; break; }
                left -= count;
            }
        }
        if (plain && *plain != '*') out += plain;
        else if (point < 0x300 || point > 0x36f) out.append(text.substr(i - 1, 2));   // an accent of its own goes
    }
    return out;
}

// The panel apart from what is in it: the chooser's frame and title lines, `w` by `h`, with its children to follow.
static std::vector<std::string> PanelLines(const std::vector<std::string>& chooser, std::uint32_t id, const std::string& title, int w, int h) {
    using namespace uiscript;
    const int root = FindLine(chooser, "id=0x0c525b9e"), caption = FindLine(chooser, "caption=\"Select A Bridge\"");
    if (root < 0 || caption < 0) return {};
    return {SetKey(SetKey(chooser[root], "id", Hex(id)), "area", Area(0, 0, w, h)), "<CHILDREN>",
            DropKey(SetKey(chooser[caption], "caption", Quoted(title)), "captionres")};
}

bool SearchScript(const std::string& chooser, const std::string& newRegion, std::string& out) {
    using namespace uiscript;
    const std::vector<std::string> from = Lines(chooser), region = Lines(newRegion);
    std::vector<std::string> lines = PanelLines(from, kSearchWindow, "Search", kSearchWidth, kSearchHeight);
    const auto model = [](const std::vector<std::string>& in, const std::string& needle) {
        const int at = FindLine(in, needle);
        return at < 0 ? std::string() : in[at].substr(0, in[at].find_last_not_of('\r') + 1);
    };
    const std::string field = model(region, "id=0x00002000"), label = model(region, "caption=\"Initial Terrain\""),
                      frame = model(from, "id=0x00001000"), plate = model(from, "id=0x00001001"), bar = model(from, "id=0x00003001"),
                      picture = model(from, "id=0x00005000");
    if (lines.empty() || field.empty() || label.empty() || frame.empty() || plate.empty() || bar.empty() || picture.empty()) return false;
    // A control: a model line with our id and place. What is in the list leaves the mouse to it.
    const auto put = [](const std::string& line, std::uint32_t id, int l, int t, int r, int b, bool mouse) {
        const std::string placed = DropKey(SetKey(SetKey(line, "id", Hex(id)), "area", Area(l, t, r, b)), "captionres");
        return SetKey(placed, "winflag_ignoremouse", mouse ? "no" : "yes");
    };
    const std::string word = SetKey(SetKey(label, "caption", "\"\""), "wrapped", "no");
    constexpr int kTop = 62, kHeight = kSearchRows * kSearchRowHeight;
    lines.push_back(put(SetKey(SetKey(field, "caption", "\"\""), "initvalue", "\"\""), kSearchLine, 22, 33, 399, 55, true));
    lines.push_back(put(frame, kSearchList, 22, kTop, 383, kTop + kHeight, true));
    lines.push_back("<CHILDREN>");
    lines.push_back(put(plate, kSearchPlate, 0, 0, 361, kHeight, false));
    for (int i = 0; i < kSearchRows; ++i) {
        const int y = i * kSearchRowHeight;
        lines.push_back(put(SetKey(plate, "fillcolor", "(156,178,194)"), kSearchMark + i, 0, y, 361, y + kSearchRowHeight, false));
        lines.push_back(put(DropKey(SetKey(picture, "imagerect", "(0,0,44,44)"), "image"), kSearchIcon + i, 2, y + 1, 46, y + 45, false));
        lines.push_back(put(word, kSearchName + i, 52, y + 4, 358, y + 24, false));
        lines.push_back(put(word, kSearchPrice + i, 52, y + 24, 358, y + 43, false));
    }
    lines.push_back("</CHILDREN>");
    lines.push_back(put(bar, kSearchScroll, 383, kTop, 399, kTop + kHeight, true));
    lines.push_back(put(SetKey(word, "wrapped", "yes"), kSearchNote, 22, kTop + kHeight + 6, 399, kSearchHeight - 8, false));
    lines.push_back("</CHILDREN>");
    out = "# Generated by UI editor\n" + Join(lines);
    return true;
}

void AttachSearch(sc4::cSC4View3DWin& view, cIGZWin& window) {
    auto* proc = new SearchProc(view, window);
    proc->AddRef();
    for (cIGZWin* gen : {&window, window.GetChildWindowFromIDRecursive(kSearchList)}) {
        void* out = nullptr;
        if (!gen || !gen->QueryInterface(gz::kGZIID_cIGZWinGen, &out) || !out) continue;
        static_cast<gz::cIGZWinGen*>(out)->SetWinProc(proc);
        gen->Release();
    }
    if (cIGZWin* scroll = window.GetChildWindowFromIDRecursive(kSearchScroll)) scroll->SetNotificationTarget(&window);
    if (cIGZWin* line = window.GetChildWindowFromIDRecursive(kSearchLine)) {
        line->SetNotificationTarget(&window);
        void* out = nullptr;
        if (line->QueryInterface(gz::kGZIID_cIGZWinTextEdit, &out) && out) {
            static_cast<gz::cIGZWinTextEdit*>(out)->SetFlag(0x800);   // tell of every change
            line->Release();
        }
        window.GetWindowManager()->GZSetFocus(line);
    }
    proc->Start();
    proc->Release();
}

void OpenSearch(sc4::cSC4View3DWin& view) {
    const cGZPersistResourceKey key{0, sc4::kUIScriptGroup, kSearchScript};
    cIGZWin* const window = sc4::SC4CreateWindowFromScript(key, view.AsIGZWin(), kSearchWindow);
    if (!window) {
        std::fprintf(stderr, "search: the window could not be built\n");
        return;
    }
    window->GZWinMoveTo(std::max(0, (view.AsIGZWin()->GetW() - kSearchWidth) / 2), std::max(0, (view.AsIGZWin()->GetH() - kSearchHeight) / 3));
    AttachSearch(view, *window);
    window->Release();
}

}  // namespace native
