#include "app/NativeMods.h"
#include "app/NativeFigures.h"
#include "app/NativeSearch.h"
#include "app/UiScriptText.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "app/BuiltinModList.h"
#include "app/NativeAutoSave.h"
#include "app/NativeBoot.h"
#include "app/NativeCheetahSpeed.h"
#include "app/NativeCity.h"
#include "app/NativeTutorial.h"
#include "app/NativeUi.h"
#include "app/NativeWinMgr.h"
#include "app/UiPlaces.h"
#include "gz/ScriptTerp.h"
#include "gz/WinBtn.h"
#include "gz/WinGen.h"
#include "gz/WinProc.h"
#include "gz/WinScrollbar.h"
#include "gz/WinSlider.h"
#include "gz/WinText.h"
#include "gz/cIGZPersistResourceKeyList.h"
#include "gz/cGZPersistResourceManager.h"
#include "rz/cRZString.h"
#include "sc4/AppResources.h"
#include "sc4/AutomataManager.h"
#include "sc4/cSC4City.h"
#include "sc4/BudgetUIWinProc.h"
#include "sc4/Exemplar.h"
#include "sc4/SCProperty.h"
#include "sc4/Parking.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/DialogWinProcs.h"
#include "sc4/ServiceLocator.h"
#include "sc4/VideoPreferencesWinProc.h"
#include "sc4/WinRegionScreen.h"

namespace native {

namespace {
using namespace uiscript;

using mods::BuiltinMod;
using mods::BuiltinMods;

// ---- the player's choices: <documents>/mods.conf, "key=1" per mod that is on and "key.amount=N" per slider -------------
std::string ChoicesPath() { return SettingsDirectory() + "/mods.conf"; }

mods::Choices LoadChoices() {
    std::ifstream in(ChoicesPath());
    std::stringstream text;
    text << in.rdbuf();
    return mods::ParseChoices(text.str());
}

bool gChoicesCached = false;   // BuiltinModOn's copy of the choices; the Mods window's save drops it
mods::Choices gCachedChoices;
BuildingCheats gBuildingCheats;
int gSpareLimit = -1;   // NativeSpareLimit's copy
int gSpareRules = -1;   // NativeSpareRules' copy

void SaveChoices(const mods::Choices& choices) {
    std::ofstream(ChoicesPath(), std::ios::trunc) << mods::FormatChoices(choices);
    gChoicesCached = false;
    gBuildingCheats.read = false;
    gSpareLimit = gSpareRules = -1;
}

// ---- the packed file of the mods that are on ------------------------------------------------------------------------
std::string PackedFilePath() { return SettingsDirectory() + "/builtin-mods.dat"; }

void WritePackedFile(const std::map<mods::Key, std::vector<std::uint8_t>>& records, const std::string& path) {
    std::vector<std::uint8_t> file(96, 0);
    std::memcpy(file.data(), "DBPF", 4);
    const std::uint32_t major = 1, indexMajor = 7;
    std::memcpy(&file[4], &major, 4);
    std::memcpy(&file[0x20], &indexMajor, 4);
    struct Entry { std::uint32_t type, group, instance, offset, size; };
    std::vector<Entry> index;
    for (const auto& [key, bytes] : records) {
        index.push_back({std::get<0>(key), std::get<1>(key), std::get<2>(key), static_cast<std::uint32_t>(file.size()),
                         static_cast<std::uint32_t>(bytes.size())});
        file.insert(file.end(), bytes.begin(), bytes.end());
    }
    const auto count = static_cast<std::uint32_t>(index.size()), indexOffset = static_cast<std::uint32_t>(file.size()),
               indexSize = count * 20;
    for (const Entry& e : index) {
        const std::uint32_t words[5] = {e.type, e.group, e.instance, e.offset, e.size};
        file.insert(file.end(), reinterpret_cast<const std::uint8_t*>(words), reinterpret_cast<const std::uint8_t*>(words) + 20);
    }
    std::memcpy(&file[0x24], &count, 4);
    std::memcpy(&file[0x28], &indexOffset, 4);
    std::memcpy(&file[0x2c], &indexSize, 4);
    std::ofstream(path, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
}

std::map<std::pair<mods::Key, std::uint32_t>, mods::PairChange> gPairChanges;   // of the mods that are on in this run
bool gSliderOn = false, gGameCapacities = false, gModernBaseOn = false;
std::set<mods::Key> gReadOnce;                        // records in it the demand simulator reads once (mods::ReadOnce)
const cIGZPersistDBSegment* gModsSegment = nullptr;   // our packed file, compared only

const cIGZPersistDBSegment* SegmentOf(const cGZPersistResourceKey& key) {
    cIGZPersistDBSegment* segment = nullptr;
    if (SL::spRM && SL::spRM->FindDBSegment(key, &segment) && segment) segment->Release();
    return segment;
}

// Called by cSC4App::SetupResources after the shipped data: the records the chosen mods change, read from the player's
// game data, patched by the mods' rules, and registered as one more packed file.
void RegisterChosenMods() {
    const mods::Choices choices = LoadChoices();
    sc4::AutomataTuning().useRoadTypeForCarDensity = choices.on.count("busierstreets") != 0;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::vector<std::uint32_t>> listed;   // (type, group) -> instances
    mods::RecordSource source;
    source.load = [](const mods::Key& key, std::vector<std::uint8_t>& bytes) {
        return LoadResourceBytes(std::get<0>(key), std::get<1>(key), std::get<2>(key), bytes);
    };
    source.list = [&listed](std::uint32_t type, std::uint32_t group) {
        auto it = listed.find({type, group});
        if (it != listed.end()) return it->second;
        std::vector<std::uint32_t> instances;
        cIGZPersistResourceKeyList* list = nullptr;
        if (SL::spRM) SL::spRM->GetAvailableResourceListForType(&list, type);
        if (list) {
            for (std::uint32_t i = 0; i < list->Size(); ++i)
                if (const cGZPersistResourceKey* key = list->GetKey(i); key->group == group) instances.push_back(key->instance);
            list->Release();
        }
        std::sort(instances.begin(), instances.end());
        instances.erase(std::unique(instances.begin(), instances.end()), instances.end());
        return listed[{type, group}] = instances;
    };
    std::vector<std::string> log;
    std::map<mods::Key, mods::Record> records = mods::BuildRecords(choices, source, &log);
    gModernBaseOn = choices.on.count("modernbase") != 0;
    gSliderOn = choices.on.count("realistic") && choices.AmountOf(*mods::FindBuiltinMod("realistic")) > 0.0;
    gPairChanges = mods::PairChanges(choices, source, records);
    gReadOnce = mods::ReadOnce(choices, source, records);
    for (const std::string& line : log) std::fprintf(stderr, "mods: %s\n", line.c_str());
    if (std::getenv("SC4_DEBUG"))
        for (const BuiltinMod& mod : BuiltinMods())
            if (choices.on.count(mod.key)) std::fprintf(stderr, "mods: %s on\n", mod.key);
    const std::string path = PackedFilePath();
    std::error_code error;
    if (records.empty()) {
        std::filesystem::remove(path, error);
        return;
    }
    std::map<mods::Key, std::vector<std::uint8_t>> encoded;
    for (const auto& [key, record] : records) encoded[key] = mods::Encode(record);
    WritePackedFile(encoded, path);
    SetupPackedFileSegment(cRZString(path.c_str()), false, false);
    const auto& [type, group, instance] = records.begin()->first;
    gModsSegment = SegmentOf({type, group, instance});   // no plugin folder is registered yet: ours
}

// ---- the UI scripts -------------------------------------------------------------------------------------------------
constexpr std::uint32_t kOptionsScript = 0x0a7df315;
constexpr std::uint32_t kModsScript = 0x4f43b0d5;            // the Mods window's script: no package holds this instance
constexpr std::uint32_t kModsButton = 0x4f43b0d6;            // the Play Options dialog's Mods button
constexpr std::uint32_t kModsRoot = 0x4f43b0d7, kModsOk = 0x4f43b0d8, kModsCancel = 0x4f43b0d9;
constexpr std::uint32_t kModsCheckBoxBase = 0x4f43b100;      // + mod
constexpr std::uint32_t kModsLabelBase = 0x4f43b200;         // + mod
constexpr std::uint32_t kModsAmountTextBase = 0x4f43b300;    // + mod
constexpr std::uint32_t kModsSliderBase = 0x4f43b400;        // + mod
constexpr std::uint32_t kModsCategoryBase = 0x4f43b0e0;      // + category
constexpr std::uint32_t kModsFrame = 0x4f43b0da;
constexpr std::uint32_t kModsListFrame = 0x4f43b0db, kModsList = 0x4f43b0dc, kModsScroll = 0x4f43b0dd;
constexpr std::uint32_t kBridgeChooserScript = 0xebd0d36c;   // its list frame and scroll bar are the model of the Mods list's
constexpr std::uint32_t kBridgeListFrame = 0x00001000, kBridgeList = 0x00001001, kBridgeScrollBar = 0x00003001;
constexpr std::uint32_t kAudioOptionsScript = 0xca53f06e;    // its Sound slider is the model of the amount sliders
constexpr std::uint32_t kAudioSoundSlider = 0x8a550c53;
constexpr std::uint32_t kGraphsScript = 0xea2871aa;          // its graph buttons are the model of the category buttons
constexpr std::uint32_t kGraphsCrimeButton = 0x0000400c;
constexpr int kRow = 32;                                     // one button row: Reset Tutorials to Credits in the shipped layout
constexpr int kLine = 20;                                    // one setting row of the Play Options page
constexpr int kFirstLine = 47;                               // under the category buttons and the On heading

std::string ScriptLine(std::uint32_t group, std::uint32_t script, std::uint32_t id);

// The Play Options dialog with Auto Save under Expanded Tooltips and a Mods button above Credits. Auto Save = two setting
// rows (kAutoSaveRows): the Expanded Tooltips label and check box lines with our ids, then the interval caption and the
// Audio Options dialog's Sound slider line (as a Mods window amount row). The separator, Reset Tutorials and Credits move
// down under them; the Mods button is the Credits button's own line with a new id and caption, one button row (the 32
// pixels between Reset Tutorials and Credits) above the moved Credits. The page grows by both, the frame by both around
// its middle, the Accept / Cancel bar moves down by both.
constexpr int kAutoSaveRows = 4 * kLine;   // Auto Save + its interval, Intro Videos, then Smaller saves for large cities
constexpr int kOptionsGrowth = kRow + kAutoSaveRows;
bool PatchOptionsScript(std::uint32_t group, std::string& text) {
    std::vector<std::string> lines = Lines(text);
    const int frame = FindLine(lines, "id=0x2a57db84"), page = FindLine(lines, "area=(15,36,387,244)"),
              credits = FindLine(lines, "id=0x0a57da65"), bar = FindLine(lines, "area=(9,248,398,278)"),
              reset = FindLine(lines, "id=0xea5e99d9"), separator = FindLine(lines, "area=(7,137,366,138)"),
              tipsLabel = FindLine(lines, "caption=\"Expanded Tooltips\""), tipsBox = FindLine(lines, "id=0x4a7f19f6");
    const std::string slider = ScriptLine(group, kAudioOptionsScript, kAudioSoundSlider);
    if (frame < 0 || page < 0 || credits < 0 || bar < 0 || reset < 0 || separator < 0 || tipsLabel < 0 || tipsBox < 0 ||
        slider.empty() || FindLine(lines, Hex(kModsButton)) >= 0)
        return false;
    lines[frame] = SetKey(lines[frame], "area", Area(176, 51 - kOptionsGrowth / 2, 579, 337 + kOptionsGrowth / 2));
    lines[page] = SetKey(lines[page], "area", Area(15, 36, 387, 244 + kOptionsGrowth));
    lines[bar] = SetKey(lines[bar], "area", Area(9, 248 + kOptionsGrowth, 398, 278 + kOptionsGrowth));
    lines[separator] = SetKey(lines[separator], "area", Area(7, 137 + kAutoSaveRows, 366, 138 + kAutoSaveRows));
    lines[reset] = SetKey(lines[reset], "area", Area(0, 142 + kAutoSaveRows, 270, 172 + kAutoSaveRows));
    // the Auto Save rows, under Expanded Tooltips (its label at 105..125, its check box at 108..124)
    const int top = 125, below = top + kLine;
    std::string label = DropKey(SetKey(lines[tipsLabel], "caption", "\"" + Spaced("Auto Save") + "\""), "captionres");
    label = SetKey(SetKey(label, "id", Hex(kAutoSaveLabelId)), "area", Area(0, top, 275, top + kLine));
    std::string box = SetKey(SetKey(lines[tipsBox], "id", Hex(kAutoSaveCheckBoxId)), "area", Area(279, top + 3, 295, top + 19));
    box = SetKey(SetKey(box, "tips", "yes"), "tiptext", "\"Saves the city every few minutes of play, as Save does.\"");
    std::string amount = DropKey(SetKey(lines[tipsLabel], "caption", "\"" + AutoSaveCaption(kAutoSaveDefaultMinutes) + "\""), "captionres");
    amount = SetKey(SetKey(amount, "id", Hex(kAutoSaveAmountId)), "area", Area(16, below, 175, below + kLine));
    std::string bar2 = SetKey(SetKey(slider, "id", Hex(kAutoSaveSliderId)), "area", Area(175, below + 1, 295, below + 19));
    bar2 = SetKey(bar2, "minmaxvalue", "(1," + std::to_string(kAutoSaveMaxMinutes / kAutoSaveStepMinutes) + ")");
    bar2 = SetKey(bar2, "initvalue", std::to_string(kAutoSaveDefaultMinutes / kAutoSaveStepMinutes));
    // Intro Videos (native: the -intro:off switch as a setting), under the interval
    const int intro = below + kLine;
    std::string introLabel = DropKey(SetKey(lines[tipsLabel], "caption", "\"" + Spaced("Intro Videos") + "\""), "captionres");
    introLabel = SetKey(SetKey(introLabel, "id", Hex(kIntroVideosLabelId)), "area", Area(0, intro, 275, intro + kLine));
    std::string introBox = SetKey(SetKey(lines[tipsBox], "id", Hex(kIntroVideosCheckBoxId)), "area", Area(279, intro + 3, 295, intro + 19));
    introBox = SetKey(SetKey(introBox, "tips", "yes"), "tiptext", "\"Plays the intro movies at start-up. Off is the same as the -intro:off switch.\"");
    const int smaller = intro + kLine;
    std::string smallerLabel = DropKey(SetKey(lines[tipsLabel], "caption", "\"" + Spaced("Smaller saves for large cities") + "\""), "captionres");
    smallerLabel = SetKey(SetKey(smallerLabel, "id", Hex(kSmallerSavesLabelId)), "area", Area(0, smaller, 275, smaller + kLine));
    std::string smallerBox = SetKey(SetKey(lines[tipsBox], "id", Hex(kSmallerSavesCheckBoxId)), "area", Area(279, smaller + 3, 295, smaller + 19));
    smallerBox = SetKey(SetKey(smallerBox, "tips", "yes"), "tiptext", "\"Cities larger than 256 only. Other programs and older versions show such a city's square as empty.\"");
    std::string mods = lines[credits];
    mods = SetKey(mods, "id", Hex(kModsButton));
    mods = SetKey(mods, "caption", "\"Mods\"");
    mods = DropKey(mods, "captionres");
    mods = SetKey(mods, "area", Area(-1, 174 + kAutoSaveRows, 269, 204 + kAutoSaveRows));
    lines[credits] = SetKey(lines[credits], "area", Area(-1, 174 + kOptionsGrowth, 269, 204 + kOptionsGrowth));
    lines.insert(lines.begin() + credits, mods);
    lines.insert(lines.begin() + tipsBox + (tipsBox >= credits ? 1 : 0) + 1, {label, box, amount, bar2, introLabel, introBox, smallerLabel, smallerBox});
    text = Join(lines);
    return true;
}


// The Mods window's layout: each mod's first line in its category's list (a mod with an amount takes a second line, for
// its slider).
struct ModPlace { int line = 0; };
std::vector<ModPlace> Places();
// The lines a category's rows take in the Mods list.
int CategoryLines(int category) {
    int lines = 0;
    for (const BuiltinMod& mod : BuiltinMods())
        if (mod.category == category) lines += mod.amount.Present() ? 2 : 1;
    return lines;
}
std::vector<ModPlace> Places() {
    std::vector<ModPlace> places(BuiltinMods().size());
    int next[mods::kCategoryCount] = {};
    for (std::size_t m = 0; m < BuiltinMods().size(); ++m) {
        const BuiltinMod& mod = BuiltinMods()[m];
        places[m].line = next[mod.category];
        next[mod.category] += mod.amount.Present() ? 2 : 1;
    }
    return places;
}

// The id of one of a mod's controls: the base plus the mod's fixed slot.
std::uint32_t ControlId(std::uint32_t base, std::size_t m) { return base + static_cast<std::uint32_t>(mods::ModSlot(BuiltinMods()[m].key)); }

int SliderValue(const BuiltinMod& mod, double amount) { return static_cast<int>(std::lround(mod.amount.Clamp(amount) * mod.amount.scale)); }
double AmountFromSlider(const BuiltinMod& mod, int value) { return mod.amount.Clamp(value / mod.amount.scale); }
std::string AmountCaption(const BuiltinMod& mod, double amount) {
    return Spaced(std::string(mod.amount.label) + ": " + mod.amount.Text(amount));
}

// The Mods window: the Play Options dialog's script with its own ids, the title "Mods", one category button per category
// (the Graphs window's graph buttons), the On heading over the check boxes, one row per mod in the setting rows' places
// (the label line and the check box line of the first setting), a second row under a mod with an amount (its value and
// the Audio Options dialog's Sound slider), a note where Reset Tutorials and Credits were, and the Accept / Cancel bar.
// The rows sit in a list inside a frame that shows kModsVisibleLines of them, scrolled by a scroll bar beside the check
// boxes: the Select A Bridge chooser's list frame and scroll bar lines (the only shipped vertical scroll bar); the frame
// keeps its own buffer, and the list (a flat rectangle) fills it with the page's color under the rows at every paint. The window grows as the Play Options dialog PatchOptionsScript
// lays out, so it covers it. The Reset Tutorials warning page is left out. Only the first category's rows start visible.
constexpr int kModsVisibleLines = 9;   // whole rows over the note (which starts at 212 + kOptionsGrowth - 38)
constexpr int kModsListTop = kFirstLine, kModsListBottom = kModsListTop + kModsVisibleLines * kLine;
constexpr int kModsListWidth = 300;
bool BuildModsScript(const std::string& options, const std::string& slider, const std::string& button, const std::string& frameModel,
                     const std::string& listModel, const std::string& scrollModel, std::string& out) {
    std::vector<std::string> in = Lines(options);
    const int title = FindLine(in, "caption=\"Play Options\""), label = FindLine(in, "caption=\"Auto Go To Disaster\""),
              box = FindLine(in, "id=0x4a7f19f2"), on = FindLine(in, "caption=\"On\""), ok = FindLine(in, "id=0xea57da59"),
              cancel = FindLine(in, "id=0x6a57da48"), warning = FindLine(in, "id=0x2a57dc83");
    if (title < 0 || label < 0 || box < 0 || on < 0 || ok < 0 || cancel < 0 || warning < 0 || slider.empty() || button.empty() ||
        frameModel.empty() || listModel.empty() || scrollModel.empty()) {
        if (std::getenv("SC4_DEBUG"))
            std::fprintf(stderr, "mods: script pieces: title %d label %d box %d on %d ok %d cancel %d warning %d slider %d button %d frame %d list %d scroll %d\n",
                         title, label, box, on, ok, cancel, warning, int(!slider.empty()), int(!button.empty()), int(!frameModel.empty()),
                         int(!listModel.empty()), int(!scrollModel.empty()));
        return false;
    }
    const std::vector<ModPlace> places = Places();
    std::vector<std::string> lines;
    int depth = 0;
    bool skipping = false;
    int skipDepth = 0;
    for (int i = 0; i < static_cast<int>(in.size()); ++i) {
        std::string l = in[i];
        const bool opens = l.find("<CHILDREN>") != std::string::npos, closes = l.find("</CHILDREN>") != std::string::npos;
        if (i == warning) { skipping = true; skipDepth = depth; continue; }   // the warning page and its children
        if (skipping) {
            if (opens) { ++depth; continue; }
            if (closes) {
                --depth;
                if (depth == skipDepth) skipping = false;   // the warning page's own children end here
                continue;
            }
            if (depth > skipDepth) continue;               // inside the warning page
            skipping = false;                              // a sibling right after it (it had no children)
        }
        if (opens) ++depth;
        if (closes) --depth;
        if (l.find("<LEGACY") == std::string::npos) { lines.push_back(l); continue; }
        if (i == title) l = DropKey(SetKey(l, "caption", "\"Mods\""), "captionres");
        if (i == on) l = SetKey(l, "area", Area(224, kFirstLine - 21, 346, kFirstLine));
        if (l.find("id=0x2a57db84") != std::string::npos)
            l = SetKey(SetKey(l, "id", Hex(kModsFrame)), "area", Area(176, 51 - kOptionsGrowth / 2, 579, 337 + kOptionsGrowth / 2));
        if (l.find("area=(15,36,387,244)") != std::string::npos) l = SetKey(l, "area", Area(15, 36, 387, 244 + kOptionsGrowth));
        if (l.find("area=(9,248,398,278)") != std::string::npos) l = SetKey(l, "area", Area(9, 248 + kOptionsGrowth, 398, 278 + kOptionsGrowth));
        if (l.find("id=0x2a57db82") != std::string::npos) l = SetKey(l, "id", Hex(kModsRoot));
        if (i == ok) l = SetKey(l, "id", Hex(kModsOk));
        if (i == cancel) l = SetKey(l, "id", Hex(kModsCancel));
        // the setting rows, Reset Tutorials, Credits and the separator give way to the categories, the mod rows and the note
        const bool settingRow = l.find("clsid=GZWinText") != std::string::npos && i != on && i != title;
        const bool settingBox = l.find("style=radiocheck") != std::string::npos;
        const bool pageButton = l.find("id=0x0a57da65") != std::string::npos || l.find("id=0xea5e99d9") != std::string::npos;
        if (settingRow || settingBox || pageButton) {
            if (i == label) {   // the new rows go where the first setting row was
                // packed by caption, so more categories fit on the row: the radio mark and its gap, then the caption in
                // the Graphs buttons' font (lower case about 5 pixels a letter, "Transportation" is 70; capitals up to 8),
                // then a gap before the next button
                int left = 0;
                for (int c = 0; c < mods::kCategoryCount; ++c) {
                    int text = 0;   // in half pixels
                    for (const char* p = mods::CategoryName(static_cast<mods::Category>(c)); *p; ++p) text += (*p >= 'A' && *p <= 'Z') ? 16 : 11;
                    const int width = 24 + (text + 1) / 2;
                    std::string category = SetKey(SetKey(button, "id", Hex(kModsCategoryBase + static_cast<std::uint32_t>(c))), "area", Area(left, 4, left + width, 22));
                    left += width + 8;
                    lines.push_back(DropKey(SetKey(category, "caption", Quoted(Spaced(mods::CategoryName(static_cast<mods::Category>(c))))), "captionres"));
                }
                // the list frame (as shipped: buffered, filled with the page's own color 218,224,229) and the list it scrolls
                const std::string frame = SetKey(SetKey(frameModel, "id", Hex(kModsListFrame)), "area", Area(0, kModsListTop, kModsListWidth, kModsListBottom));
                const std::string list = SetKey(SetKey(listModel, "id", Hex(kModsList)), "area", Area(0, 0, kModsListWidth, std::max(kLine * CategoryLines(0), kModsVisibleLines * kLine)));
                lines.push_back(frame);
                lines.push_back("<CHILDREN>");
                lines.push_back(list);
                lines.push_back("<CHILDREN>");
                for (std::size_t m = 0; m < BuiltinMods().size(); ++m) {
                    const BuiltinMod& mod = BuiltinMods()[m];
                    const int top = kLine * places[m].line;
                    const std::string visible = mod.category == 0 ? "yes" : "no";
                    std::string text = DropKey(SetKey(in[label], "caption", Quoted(Spaced(mod.name))), "captionres");
                    text = SetKey(SetKey(SetKey(text, "id", Hex(ControlId(kModsLabelBase, m))), "area", Area(mod.with ? 16 : 0, top, 273, top + kLine)), "winflag_visible", visible);   // an option of the mod above is indented
                    lines.push_back(text);
                    std::string check = SetKey(in[box], "area", Area(279, top + 3, 295, top + 19));
                    check = SetKey(SetKey(check, "id", Hex(ControlId(kModsCheckBoxBase, m))), "winflag_visible", visible);
                    lines.push_back(SetKey(SetKey(check, "tips", "yes"), "tiptext", Quoted(mod.tip)));
                    if (!mod.amount.Present()) continue;
                    const int below = top + kLine;
                    std::string amount = DropKey(SetKey(in[label], "caption", Quoted(AmountCaption(mod, mod.amount.def))), "captionres");
                    amount = SetKey(SetKey(SetKey(amount, "id", Hex(ControlId(kModsAmountTextBase, m))), "area", Area(16, below, 175, below + kLine)), "winflag_visible", visible);
                    lines.push_back(amount);
                    std::string bar = SetKey(SetKey(slider, "id", Hex(ControlId(kModsSliderBase, m))), "area", Area(175, below + 1, 295, below + 19));
                    bar = SetKey(bar, "minmaxvalue", "(" + std::to_string(SliderValue(mod, mod.amount.min)) + "," + std::to_string(SliderValue(mod, mod.amount.max)) + ")");
                    bar = SetKey(SetKey(bar, "initvalue", std::to_string(SliderValue(mod, mod.amount.def))), "winflag_visible", visible);
                    lines.push_back(bar);
                }
                lines.push_back("</CHILDREN>");
                lines.push_back("</CHILDREN>");
                std::string scroll = SetKey(SetKey(scrollModel, "id", Hex(kModsScroll)), "area", Area(348, kModsListTop, 364, kModsListBottom));
                lines.push_back(SetKey(scroll, "winflag_visible", "no"));   // shown for a category with more rows than fit
                std::string note = DropKey(SetKey(in[label], "caption", "\"" + Spaced("Changes take effect the next time the game starts.") + "\""), "captionres");
                note = SetKey(SetKey(note, "area", Area(0, 212 + kOptionsGrowth - 38, 360, 212 + kOptionsGrowth - 14)), "wrapped", "yes");
                lines.push_back(note);
            }
            continue;
        }
        if (l.find("id=0xea7e0475") != std::string::npos && l.find("area=(7,137,366,138)") != std::string::npos) continue;   // separator
        lines.push_back(l);
    }
    out = Join(lines);
    return true;
}

// One control's line of another shipped dialog's script (the model of a control of ours).
std::string ScriptLine(std::uint32_t group, std::uint32_t script, std::uint32_t id) {
    std::vector<std::uint8_t> bytes;
    if (!LoadResourceBytes(0, group, script, bytes) && !LoadResourceBytes(0, sc4::kUIScriptGroup, script, bytes)) return {};
    const std::vector<std::string> lines = Lines(std::string(bytes.begin(), bytes.end()));
    const int at = FindLine(lines, "id=" + Hex(id));
    if (at < 0) return {};
    const std::string& line = lines[static_cast<std::size_t>(at)];
    return line.substr(0, line.find_last_not_of("\r") + 1);
}

// The region signposts with the 512x512 Cities mod on (phase 14): the root one button row taller and, under the sign, the Play
// Options dialog's Credits button line as the Combine / Split button (sc4::kSignpostHugeTileButtonId), hidden; the region screen
// shows it with its caption when the selected tile can be combined or split. With the 1024x1024 Cities mod on, a second row holds
// that size's Combine button (sc4::kSignpostGiantTileButtonId). With the mods off the signposts stay as shipped.
constexpr std::uint32_t kSignpostEmptyScript = 0x0a8cd184, kSignpostCityScript = 0xca539340;
constexpr std::uint32_t kToolbarScript = 0xc973b411;   // the city toolbar (sc4::kPanelWindowInstance)
constexpr int kHugeTileRow = 30;
bool PatchSignpostScript(std::uint32_t group, std::string& text) {
    std::vector<std::string> lines = Lines(text);
    const int root = FindLine(lines, "<LEGACY ");
    const int close = [&] {
        for (int i = static_cast<int>(lines.size()) - 1; i >= 0; --i)
            if (lines[std::size_t(i)].find("</CHILDREN>") != std::string::npos) return i;
        return -1;
    }();
    std::string button = ScriptLine(group, kOptionsScript, 0x0a57da65);   // Credits
    int l = 0, t = 0, r = 0, b = 0;
    if (root < 0 || close < 0 || button.empty() || FindLine(lines, Hex(sc4::kSignpostHugeTileButtonId)) >= 0) return false;
    const std::string& rootLine = lines[std::size_t(root)];
    const auto areaAt = rootLine.find(" area=(");
    if (areaAt == std::string::npos || std::sscanf(rootLine.c_str() + areaAt, " area=(%d,%d,%d,%d)", &l, &t, &r, &b) != 4) return false;
    const int rows = BuiltinModOn("giantcities") ? 2 : 1;
    lines[std::size_t(root)] = SetKey(rootLine, "area", Area(l, t, r, b + rows * kHugeTileRow));
    const int width = r - l, height = b - t;
    button = SetKey(button, "caption", "\"Combine\"");
    button = DropKey(button, "captionres");
    button = SetKey(button, "winflag_visible", "no");
    const std::uint32_t ids[] = {sc4::kSignpostHugeTileButtonId, sc4::kSignpostGiantTileButtonId};
    for (int row = 0; row < rows; ++row) {
        button = SetKey(SetKey(button, "id", Hex(ids[row])), "area", Area(12, height + row * kHugeTileRow + 2, width - 12, height + (row + 1) * kHugeTileRow - 2));
        lines.insert(lines.begin() + close + row, button);
    }
    text = Join(lines);
    return true;
}

// The new-region dialog with the 512x512 Cities mod on (phase 14): the Water button's line again under the terrain buttons, as
// the "512x512 tiles" check box (sc4::kNewRegionHugeTilesId, unchecked) with the Play Options check boxes' picture, and beside
// it, as radio buttons of the Water button's own kind, the region's size (sc4::kNewRegionSideId; the first checked).
constexpr std::uint32_t kNewRegionScript = 0x8a5ab1cb;
bool PatchNewRegionScript(std::string& text) {
    std::vector<std::string> lines = Lines(text);
    const int water = FindLine(lines, "id=0x00001001");
    if (water < 0 || FindLine(lines, "id=0x00001002") >= 0) return false;
    std::string box = lines[std::size_t(water)];
    box = SetKey(box, "id", "0x00001002");
    box = SetKey(box, "caption", "\"" + Spaced("512x512 tiles") + "\"");
    box = DropKey(box, "captionres");
    box = SetKey(box, "area", Area(14, 78, 134, 96));
    box = SetKey(box, "toggle", "off");
    box = SetKey(box, "image", "{1abe787d,14416245}");   // the Play Options dialog's check box picture
    std::vector<std::string> added{box};
    for (int i = 0; i < 3; ++i) {
        std::string size = SetKey(lines[std::size_t(water)], "id", Hex(sc4::kNewRegionSideId + i));
        size = DropKey(SetKey(size, "caption", "\"" + std::to_string(sc4::kNewRegionSides[i]) + "\""), "captionres");
        size = SetKey(size, "area", Area(140 + 48 * i, 78, 184 + 48 * i, 96));
        added.push_back(SetKey(size, "toggle", i == 0 ? "on" : "off"));
    }
    lines.insert(lines.begin() + water + 1, added.begin(), added.end());
    text = Join(lines);
    return true;
}

// The Graphic Options dialog with the Display group (phase 15) where the Color Quality group was (its 16-bit / 32-bit buttons are
// hidden: the renderer is always 32-bit): the heading and the two labels re-captioned, the two radio buttons with port ids, a
// third row copied from the second for Fullscreen, and under it the Pick Sim dialog's sign combo line (not editable) as the
// fullscreen size list, without its twelve signs. The window procedure hides the group when the platform offers no display modes.
constexpr std::uint32_t kGraphicOptionsScript = 0x8a7e052f;
constexpr std::uint32_t kPickSimScript = 0x0a243d80, kPickSimSignCombo = 0xaa243f5e;
bool PatchGraphicOptionsScript(std::uint32_t group, std::string& text) {
    std::vector<std::string> lines = Lines(text);
    const int heading = FindLine(lines, "captionres={0a554ae8,0ab6c441}"), label16 = FindLine(lines, "captionres={0a554ae8,0ab6c442}"),
              label32 = FindLine(lines, "captionres={0a554ae8,0ab6c443}"), button16 = FindLine(lines, "id=0x2ab6c376"),
              button32 = FindLine(lines, "id=0x2ab6c377");
    std::string combo = ScriptLine(group, kPickSimScript, kPickSimSignCombo);
    if (heading < 0 || label16 < 0 || label32 < 0 || button16 < 0 || button32 < 0 || combo.empty() ||
        FindLine(lines, Hex(sc4::kDisplaySizeComboId)) >= 0)
        return false;
    auto caption = [](const std::string& line, std::uint32_t id, const std::string& text) {
        return SetKey(DropKey(SetKey(line, "caption", "\"" + Spaced(text) + "\""), "captionres"), "id", Hex(id));
    };
    const std::string labelLine = lines[std::size_t(label32)], buttonLine = lines[std::size_t(button32)];
    lines[std::size_t(heading)] = caption(lines[std::size_t(heading)], sc4::kDisplayHeadingId, "Display");
    lines[std::size_t(label16)] = caption(lines[std::size_t(label16)], sc4::kDisplayLabelIds[0], "Windowed");
    lines[std::size_t(label32)] = caption(labelLine, sc4::kDisplayLabelIds[1], "Borderless fullscreen");
    lines[std::size_t(button16)] = SetKey(lines[std::size_t(button16)], "id", Hex(sc4::kDisplayModeIds[0]));
    lines[std::size_t(button32)] = SetKey(buttonLine, "id", Hex(sc4::kDisplayModeIds[1]));
    const std::string fullscreenLabel = SetKey(caption(labelLine, sc4::kDisplayLabelIds[2], "Fullscreen"), "area", Area(293, 209, 465, 230));
    const std::string fullscreenButton = SetKey(SetKey(buttonLine, "id", Hex(sc4::kDisplayModeIds[2])), "area", Area(269, 209, 285, 225));
    while (combo.find(" listelement=") != std::string::npos) combo = DropKey(combo, "listelement");
    combo = SetKey(SetKey(SetKey(combo, "id", Hex(sc4::kDisplaySizeComboId)), "area", Area(293, 230, 457, 250)), "initselection", "-1");
    lines.insert(lines.begin() + std::max(button16, button32) + 1, {fullscreenLabel, fullscreenButton, combo});
#if !defined(OCB_NO_VULKAN)
    // The Renderer group (phase 20): Hardware becomes Vulkan, an OpenGL row is copied from it, Software moves one row down.
    const int hardwareLabel = FindLine(lines, "captionres={0a554ae8,ca7e17d6}"), softwareLabel = FindLine(lines, "captionres={0a554ae8,ca7e17d5}"),
              hardwareButton = FindLine(lines, "id=0x6a57da57"), softwareButton = FindLine(lines, "id=0x6a57da58");
    int hl = 0, ht = 0, hr = 0, hb = 0, bl = 0, bt = 0, br = 0, bb = 0;
    const auto areaOf = [&](int at, int& l, int& t, int& r, int& b) {
        const std::string& line = lines[std::size_t(at)];
        const auto a = line.find(" area=(");
        return a != std::string::npos && std::sscanf(line.c_str() + a, " area=(%d,%d,%d,%d)", &l, &t, &r, &b) == 4;
    };
    if (hardwareLabel >= 0 && softwareLabel >= 0 && hardwareButton >= 0 && softwareButton >= 0 && areaOf(hardwareLabel, hl, ht, hr, hb) &&
        areaOf(hardwareButton, bl, bt, br, bb)) {
        const int row = 20;   // the rows' pitch (Hardware 275 -> Software 295 in the shipped script)
        const std::string label = lines[std::size_t(hardwareLabel)], button = lines[std::size_t(hardwareButton)];
        lines[std::size_t(hardwareLabel)] = caption(label, sc4::kRendererVulkanLabelId, "Vulkan");
        lines[std::size_t(softwareLabel)] = SetKey(lines[std::size_t(softwareLabel)], "area", Area(hl, ht + 2 * row, hr, hb + 2 * row));
        lines[std::size_t(softwareButton)] = SetKey(lines[std::size_t(softwareButton)], "area", Area(bl, bt + 2 * row, br, bb + 2 * row));
        const std::string openglLabel = SetKey(caption(label, sc4::kRendererOpenGLLabelId, "OpenGL"), "area", Area(hl, ht + row, hr, hb + row));
        const std::string openglButton = SetKey(SetKey(button, "id", Hex(sc4::kRendererOpenGLId)), "area", Area(bl, bt + row, br, bb + row));
        lines.insert(lines.begin() + std::max(hardwareButton, softwareButton) + 1, {openglLabel, openglButton});
    }
#endif
    // The Effects group (phase 21): the options page and its background grow by one section, the button bar moves down with them,
    // and under the Resolution / Renderer rows come a separator, the heading and five check boxes in two columns, each copied from
    // the shipped lines (the separator, the Renderer heading, the Clouds/Fog check box and its caption).
    {
        constexpr int kLookRow = 26;           // the Interface row under them; the page grows upwards by it, its foot stays on the screen
        constexpr int kGrow = 88 + kLookRow;
        const int page = FindLine(lines, "area=(88,85,583,520)"), panel = FindLine(lines, "area=(15,37,479,393)"),
                  bar = FindLine(lines, "area=(9,397,487,427)"), separator = FindLine(lines, "area=(9,252,457,253)"),
                  rendererHeading = FindLine(lines, "captionres={0a554ae8,0ab6c444}"), cloudsBox = FindLine(lines, "id=0x6a57da54"),
                  cloudsLabel = FindLine(lines, "area=(29,149,243,170)"), lastBox = FindLine(lines, "id=0x0a8b7e00");
        if (page >= 0 && panel >= 0 && bar >= 0 && separator >= 0 && rendererHeading >= 0 && cloudsBox >= 0 && cloudsLabel >= 0 && lastBox >= 0 &&
            FindLine(lines, Hex(sc4::kEffectIds[0])) < 0) {
            lines[std::size_t(page)] = SetKey(lines[std::size_t(page)], "area", Area(88, 73 - kLookRow, 583, 508 + kGrow - kLookRow));
            lines[std::size_t(panel)] = SetKey(lines[std::size_t(panel)], "area", Area(15, 37, 479, 393 + kGrow));
            lines[std::size_t(bar)] = SetKey(lines[std::size_t(bar)], "area", Area(9, 397 + kGrow, 487, 427 + kGrow));
            std::vector<std::string> added;
            added.push_back(SetKey(lines[std::size_t(separator)], "area", Area(9, 359, 457, 360)));
            added.push_back(SetKey(caption(lines[std::size_t(rendererHeading)], sc4::kEffectsHeadingId, "Effects"), "area", Area(4, 362, 246, 383)));
            static const char* const kNames[5] = {"Ambient Occlusion", "Sharpening", "Color Grading", "Bloom", "Anti-Aliasing"};
            for (int i = 0; i < 5; ++i) {
                const int column = i % 2 == 0 ? 0 : 262, row = 384 + 20 * (i / 2);
                added.push_back(SetKey(caption(lines[std::size_t(cloudsLabel)], sc4::kEffectLabelIds[i], kNames[i]), "area",
                                       Area(29 + column, row - 2, 243 + column, row + 19)));
                added.push_back(SetKey(SetKey(SetKey(lines[std::size_t(cloudsBox)], "id", Hex(sc4::kEffectIds[i])), "area",
                                              Area(8 + column, row, 24 + column, row + 16)), "toggle", "off"));
            }
            // Interface: Original, Faithful or Modern (app/UiLook.h), from the next start; the page's radio buttons.
            added.push_back(SetKey(lines[std::size_t(separator)], "area", Area(9, 447, 457, 448)));
            added.push_back(SetKey(caption(lines[std::size_t(rendererHeading)], sc4::kLookHeadingId, "Interface"), "area", Area(4, 450, 148, 471)));
            static const char* const kLooks[sc4::kLookCount] = {"Original", "Faithful", "Modern"};
            for (int i = 0; i < sc4::kLookCount; ++i) {
                const int left = 150 + 103 * i;
                added.push_back(SetKey(caption(lines[std::size_t(cloudsLabel)], sc4::kLookLabelIds[i], kLooks[i]), "area", Area(left + 21, 450, left + 101, 471)));
                added.push_back(SetKey(SetKey(SetKey(buttonLine, "id", Hex(sc4::kLookIds[i])), "area", Area(left, 452, left + 16, 468)), "toggle", "off"));
            }
            added.back() = SetKey(SetKey(added.back(), "tips", "yes"), "tiptext",
                                  Quoted("One low bar along the bottom of the city. On a screen smaller than 1280 x 720 the city looks Faithful."));
            lines.insert(lines.begin() + lastBox + 1, added.begin(), added.end());
        }
    }
    text = Join(lines);
    return true;
}

// The budget script with the Realistic City mod on: under the homes', the shops' and the industry rows of the Taxes dialog,
// in the blank band over the next heading or the buttons, a line for the accepted rates (the R-$ label's line, no text).
bool PatchTaxesScript(std::string& text) {
    std::vector<std::string> lines = Lines(text);
    const int label = FindLine(lines, "captionres={6a3ff01c,cc05b999}");
    if (label < 0 || FindLine(lines, Hex(sc4::kBudgetUITaxLimitIds[0])) >= 0) return false;
    static constexpr int kTops[3] = {122, 270, 399};
    const std::string model = DropKey(SetKey(lines[std::size_t(label)], "caption", "\"\""), "captionres");
    std::vector<std::string> added;
    for (int i = 0; i < 3; ++i)
        added.push_back(SetKey(SetKey(model, "id", Hex(sc4::kBudgetUITaxLimitIds[i])), "area", Area(28, kTops[i], 496, kTops[i] + 16)));
    lines.insert(lines.begin() + label + 1, added.begin(), added.end());
    text = Join(lines);
    return true;
}

bool PatchedScript(std::uint32_t group, std::uint32_t instance, bool found, std::string& text) {
    if (instance == kGraphicOptionsScript && found) {
        const bool patched = PatchGraphicOptionsScript(group, text);
        if (const char* dump = std::getenv("SC4_GFXDUMP")) {   // dev: the patched Graphic Options script, to read its layout
            if (FILE* f = std::fopen(dump, "wb")) { std::fwrite(text.data(), 1, text.size(), f); std::fclose(f); }
        }
        return patched;
    }
    if (instance == sc4::kBudgetUIWindowScript && found && BuiltinModOn("realistic")) return PatchTaxesScript(text);
    if (instance == kNewRegionScript && found && BuiltinModOn("hugecities")) return PatchNewRegionScript(text);
    if ((instance == kSignpostEmptyScript || instance == kSignpostCityScript) && found && BuiltinModOn("hugecities"))
        return PatchSignpostScript(group, text);
    if (instance == kToolbarScript && found && BuiltinModOn("fastcheetah")) {   // the city toolbar: the speed selector
        const bool tutorial = NativeTutorialStartsWithCity();   // a tutorial asks for clicks on the shipped speed buttons
        const bool patched = !tutorial && PatchSpeedSelectorScript(text);
        if (std::getenv("SC4_SIMDEBUG"))
            std::fprintf(stderr, "speed selector: toolbar %s\n", patched ? "patched" : tutorial ? "as shipped (tutorial)" : "as shipped (script not as expected)");
        return patched;
    }
    if (instance == kOptionsScript && found) return PatchOptionsScript(group, text);
    if ((instance == kSearchScript || instance == kFiguresScript) && !found) {
        const auto source = [group](std::uint32_t script) {
            std::vector<std::uint8_t> bytes;
            if (!LoadResourceBytes(0, group, script, bytes)) LoadResourceBytes(0, sc4::kUIScriptGroup, script, bytes);
            return std::string(bytes.begin(), bytes.end());
        };
        const bool built = instance == kSearchScript ? SearchScript(source(kBridgeChooserScript), source(kNewRegionScript), text)
                                                     : FiguresScript(source(kBridgeChooserScript), source(kOptionsScript), text);
        if (const char* dump = std::getenv("SC4_SEARCHDUMP"); dump && instance == kSearchScript) {   // dev: the window's script
            if (FILE* f = std::fopen(dump, "wb")) { std::fwrite(text.data(), 1, text.size(), f); std::fclose(f); }
        }
        return built;
    }
    if (instance == kModsScript && !found) {
        std::vector<std::uint8_t> bytes;
        const bool loaded = LoadResourceBytes(0, group, kOptionsScript, bytes) || LoadResourceBytes(0, sc4::kUIScriptGroup, kOptionsScript, bytes);
        if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "mods: script source group %08x: options script %s (%zu bytes)\n", group, loaded ? "loaded" : "missing", bytes.size());
        if (!loaded) return false;
        const bool built = BuildModsScript(std::string(bytes.begin(), bytes.end()), ScriptLine(group, kAudioOptionsScript, kAudioSoundSlider),
                               ScriptLine(group, kGraphsScript, kGraphsCrimeButton), ScriptLine(group, kBridgeChooserScript, kBridgeListFrame),
                               ScriptLine(group, kBridgeChooserScript, kBridgeList),
                               ScriptLine(group, kBridgeChooserScript, kBridgeScrollBar), text);
        if (const char* dump = std::getenv("SC4_MODSDUMP")) {
            if (FILE* f = std::fopen(dump, "wb")) { std::fwrite(text.data(), 1, text.size(), f); std::fclose(f); }
        }
        return built;
    }
    return false;
}

bool ScriptSource(std::uint32_t type, std::uint32_t group, std::uint32_t instance, bool found, std::string& text) {
    if (type != 0) return false;
    const bool patched = PatchedScript(group, instance, found, text);
    const bool placed = UiPlaces(group, instance, text);   // last: also the windows a mod added
    return UiLookScript(text) || placed || patched;
}

// The open city's width in cells; 0 without one (the region screen).
int OpenCityCells() {
    const sc4::cSC4City* city = HostCity();
    return city ? city->CellCountX() : 0;
}

// ---- the Mods window ------------------------------------------------------------------------------------------------
class ModsWinProc final : public gz::cIGZWinProc {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 1 && iid != gz::kGZIID_cIGZWinProc) return false;
        *out = this;
        AddRef();
        return true;
    }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override {
        if (--refs_ == 0) { delete this; return 0; }
        return refs_;
    }
    bool DoWinProcMessage(cIGZWin* window, cGZMessage& message) override {
        if (!dialog_ || dialog_->AsIGZWin() != window || message.type != kGZMsgCommand) return false;
        const auto id = static_cast<std::uint32_t>(message.param2);
        if (message.param1 == gz::kGZSliderValueChanged) {
            if (id == kModsScroll) ScrollList();
            for (std::size_t m = 0; m < BuiltinMods().size(); ++m)
                if (id == ControlId(kModsSliderBase, m)) ShowAmount(m);
            return true;
        }
        if (message.param1 != gz::kBtnCmdActivated) return false;
        if (id >= kModsCategoryBase && id < kModsCategoryBase + mods::kCategoryCount) {
            SelectCategory(static_cast<int>(id - kModsCategoryBase));
        } else if (id == kModsOk) {
            mods::Choices choices;
            const mods::Choices saved = LoadChoices();
            for (std::size_t m = 0; m < BuiltinMods().size(); ++m) {
                const BuiltinMod& mod = BuiltinMods()[m];
                if (gz::cIGZWinBtn* box = Child<gz::cIGZWinBtn>(ControlId(kModsCheckBoxBase, m), gz::kGZIID_cIGZWinBtn))
                    mods::TakeBox(choices, saved, mod, box->IsOn(), OpenCityCells());
                if (gz::cIGZWinSlider* slider = Child<gz::cIGZWinSlider>(ControlId(kModsSliderBase, m), gz::kGZIID_cIGZWinSlider))
                    choices.amounts[mod.key] = AmountFromSlider(mod, slider->GetValue());
            }
            SaveChoices(choices);
            done_ = true;
        } else if (id == kModsCancel) {
            done_ = true;
        }
        if (done_) Close();
        return true;
    }

    void Run() {
        cIGZWinMgr* manager = static_cast<cIGZWinMgr*>(ActiveWinMgr());
        if (!manager) return;
        const cGZPersistResourceKey key{0, sc4::kUIScriptGroup, kModsScript};
        if (!sc4::SC4CreateWindowFromScript(key, nullptr, kModsRoot, gz::kGZIID_cIGZWinGen, reinterpret_cast<void**>(&dialog_)) || !dialog_) {
            std::fprintf(stderr, "mods: the Mods window could not be built\n");
            return;
        }
        cIGZWin* window = dialog_->AsIGZWin();
        cIGZWin* parent = window->GetParentWin();
        window->SetW(parent ? parent->GetW() : 0x280);
        window->SetH(parent ? parent->GetH() : 0x1e0);
        const mods::Choices choices = LoadChoices();
        for (std::size_t m = 0; m < BuiltinMods().size(); ++m) {
            const BuiltinMod& mod = BuiltinMods()[m];
            if (gz::cIGZWinBtn* box = Child<gz::cIGZWinBtn>(ControlId(kModsCheckBoxBase, m), gz::kGZIID_cIGZWinBtn)) {
                if (mods::ModOnIn(choices, mod, OpenCityCells())) box->ToggleOn(); else box->ToggleOff();
            }
            if (gz::cIGZWinSlider* slider = Child<gz::cIGZWinSlider>(ControlId(kModsSliderBase, m), gz::kGZIID_cIGZWinSlider)) {
                slider->SetValue(SliderValue(mod, choices.AmountOf(mod)));
                slider->AsIGZWin()->SetNotificationTarget(window);
                ShowAmount(m);
            }
        }
        for (int c = 0; c < mods::kCategoryCount; ++c)
            if (cIGZWin* category = window->GetChildWindowFromIDRecursive(kModsCategoryBase + static_cast<std::uint32_t>(c)))
                category->SetNotificationTarget(window);
        for (std::uint32_t id : {kModsOk, kModsCancel, kModsScroll})
            if (cIGZWin* control = window->GetChildWindowFromIDRecursive(id)) control->SetNotificationTarget(window);
        SelectCategory(0);
        dialog_->SetWinProc(this);
        cIGZWin* focus = manager->GZGetFocus();
        manager->GZSetFocus(window);
        manager->RunPopup(window);
        if (manager->IsWindowValid(focus)) manager->GZSetFocus(focus);
        Close();
    }

private:
    template <typename T>
    T* Child(std::size_t id, std::uint32_t iid) {
        T* child = nullptr;
        cIGZWin* window = dialog_ ? dialog_->AsIGZWin() : nullptr;
        if (!window || !window->GetChildAsRecursive(static_cast<std::uint32_t>(id), iid, reinterpret_cast<void**>(&child)) || !child)
            return nullptr;
        child->Release();   // borrowed: the window keeps it
        return child;
    }
    // The value beside a mod's slider, as the slider stands.
    void ShowAmount(std::size_t m) {
        const BuiltinMod& mod = BuiltinMods()[m];
        gz::cIGZWinSlider* slider = Child<gz::cIGZWinSlider>(ControlId(kModsSliderBase, m), gz::kGZIID_cIGZWinSlider);
        gz::cIGZWinText* text = Child<gz::cIGZWinText>(ControlId(kModsAmountTextBase, m), gz::kGZIID_cIGZWinText);
        if (!slider || !text) return;
        text->SetCaption(cRZString(AmountCaption(mod, AmountFromSlider(mod, slider->GetValue())).c_str()));
    }
    // Moves the list so the row at the scroll bar's value is the first in view.
    void ScrollList() {
        gz::cIGZWinSlider* scroll = Child<gz::cIGZWinSlider>(kModsScroll, gz::kGZIID_cIGZWinSlider);
        cIGZWin* window = dialog_->AsIGZWin();
        cIGZWin* frame = window->GetChildWindowFromIDRecursive(kModsListFrame);
        cIGZWin* list = window->GetChildWindowFromIDRecursive(kModsList);
        if (!scroll || !frame || !list) return;
        const int row = (scroll->GetValue() + kLine / 2) / kLine;   // whole rows: no half row under the On heading
        list->GZWinMoveTo(0, -row * kLine);
        frame->InvalidateSelfAndParents();
    }
    // Shows one category's rows and lights its button; the list takes the category's height (at least the frame's, as it
    // fills the frame's buffer under the rows: a shorter one leaves the last category's rows below it), back at its top, and the
    // scroll bar shows when the rows do not fit the frame (its range = the hidden part, a line per step of the arrows).
    void SelectCategory(int category) {
        cIGZWin* window = dialog_->AsIGZWin();
        if (cIGZWin* list = window->GetChildWindowFromIDRecursive(kModsList)) {
            cRZRect area = list->GetArea();
            area.top = 0;
            area.bottom = std::max(kLine * CategoryLines(category), kModsVisibleLines * kLine);   // it paints the frame's whole buffer
            list->SetArea(area);
        }
        if (gz::cIGZWinSlider* scroll = Child<gz::cIGZWinSlider>(kModsScroll, gz::kGZIID_cIGZWinSlider)) {
            const int hidden = kLine * CategoryLines(category) - (kModsListBottom - kModsListTop);
            scroll->SetMinimumValue(0);
            scroll->SetMaximumValue(hidden > 0 ? hidden : 0);
            scroll->SetValue(0);
            // the arrows move a row, a click on the track a frame's height: the bar steps by counts across its range
            if (gz::cIGZWinScrollbar* bar = Child<gz::cIGZWinScrollbar>(kModsScroll, gz::kGZIID_cIGZWinScrollbar); bar && hidden > 0) {
                const int frame = kModsListBottom - kModsListTop;
                bar->SetLineAndPageCount(static_cast<std::uint32_t>((hidden + kLine - 1) / kLine), static_cast<std::uint32_t>((hidden + frame - 1) / frame));
            }
            if (hidden > 0) scroll->AsIGZWin()->ShowWindow(); else scroll->AsIGZWin()->HideWindow();
        }
        ScrollList();
        for (int c = 0; c < mods::kCategoryCount; ++c)
            if (gz::cIGZWinBtn* button = Child<gz::cIGZWinBtn>(kModsCategoryBase + static_cast<std::uint32_t>(c), gz::kGZIID_cIGZWinBtn)) {
                if (c == category) button->ToggleOn(); else button->ToggleOff();
            }
        for (std::size_t m = 0; m < BuiltinMods().size(); ++m) {
            const bool show = BuiltinMods()[m].category == category;
            for (std::uint32_t base : {kModsLabelBase, kModsCheckBoxBase, kModsAmountTextBase, kModsSliderBase})
                if (cIGZWin* child = window->GetChildWindowFromIDRecursive(ControlId(base, m))) {
                    if (show) child->ShowWindow(); else child->HideWindow();
                }
        }
    }
    void Close() {
        if (!dialog_) return;
        cIGZWin* window = dialog_->AsIGZWin();
        if (cIGZWinMgr* manager = window->GetWindowManager()) {
            manager->EndDialog(0xf, window, 1);
            manager->DestroyWindow(window);
        }
        gz::cIGZWinGen* dialog = dialog_;
        dialog_ = nullptr;
        dialog->Release();
    }

    std::uint32_t refs_ = 0;
    gz::cIGZWinGen* dialog_ = nullptr;
    bool done_ = false;
};

}  // namespace

// NAM's Java installer (and others built on it) installs into "<default folder>/SimCity 4/Plugins", the default folder
// being the home folder on Linux; that folder loads too, so an installer run with its defaults needs no other step. Left out
// when SC4_DOCUMENTS points the game at another documents folder (kits), so a test never reads the real home's plugins.
static std::string InstallerPluginsFolder() {
    if (const char* forced = std::getenv("SC4_DOCUMENTS"); forced && *forced) return {};
    const char* home = std::getenv("HOME");
    return home && *home ? std::string(home) + "/SimCity 4/Plugins" : std::string();
}

void InstallBuiltinMods() {
    g_scriptSourceHook = &ScriptSource;
    g_builtinModsHook = &RegisterChosenMods;
    g_installerPluginsHook = &InstallerPluginsFolder;
}

void RunModsDialog() {
    auto* proc = new ModsWinProc();
    proc->AddRef();
    proc->Run();
    proc->Release();
}

bool ModernBaseOn() { return gModernBaseOn; }

bool BuiltinModOn(const char* key, int cells) {
    if (!gChoicesCached) {
        gCachedChoices = LoadChoices();
        gChoicesCached = true;
    }
    const mods::BuiltinMod* mod = mods::FindBuiltinMod(key);
    if (!mod || !mods::ModOnIn(gCachedChoices, *mod, cells)) return false;
    return !mod->with || gCachedChoices.on.count(mod->with) != 0;
}

const BuildingCheats& ChosenBuildingCheats() {
    if (!gBuildingCheats.read) gBuildingCheats = {true, BuiltinModOn("nowater"), BuiltinModOn("nopower")};
    return gBuildingCheats;
}

bool NativeModsChangePairs() { return !gPairChanges.empty(); }
bool NativeSliderOn() { return gSliderOn; }
bool NativeKeepsGameCapacities() { return gGameCapacities; }
bool NativeSetOldCity(bool foundedWithoutSlider) {
    const bool before = gGameCapacities;
    gGameCapacities = gSliderOn && foundedWithoutSlider;
    return gGameCapacities != before;
}
bool NativeEmptyBuildingsOn() {   // realistic.noempty=1: a setting for test runs (WithLabSettings in BuiltinModList.cpp has the others)
    if (!BuiltinModOn("realistic")) return false;
    const auto setting = gCachedChoices.amounts.find("realistic.noempty");
    return setting == gCachedChoices.amounts.end() || setting->second != 1;
}
bool NativeCountLowerOn() {   // realistic.countlower=1, likewise: "Out of work" also counts the workers a lower-paid job would take
    if (!BuiltinModOn("realistic")) return false;
    const auto setting = gCachedChoices.amounts.find("realistic.countlower");
    return setting != gCachedChoices.amounts.end() && setting->second == 1;
}
float NativeTruckWeight() {
    if (!BuiltinModOn("realistic")) return 1.0f;
    const auto setting = gCachedChoices.amounts.find("realistic.truckweight");
    return setting == gCachedChoices.amounts.end() || !std::isfinite(setting->second)
               ? 2.0f : static_cast<float>(std::clamp(setting->second, 1.0, 4.0));
}
float NativeParkingMinutes() {   // realistic.parking=MINUTES, likewise: the whole time to park where jobs are dense
    if (!BuiltinModOn("realistic")) return 0.0f;
    const auto setting = gCachedChoices.amounts.find("realistic.parking");
    const float minutes = setting == gCachedChoices.amounts.end() ? sc4::ParkingTable::kDefaultMinutes
                                                             : static_cast<float>(std::max(setting->second, 0.0));
    return std::isfinite(minutes) ? minutes : 0.0f;   // inf x 0 would be no number
}
float NativeSlowCarFloor() {   // realistic.slowcars=0 and realistic.slowfloor=PERCENT, likewise: 15 when not given
    if (!BuiltinModOn("realistic")) return -1.0f;
    const auto& amounts = gCachedChoices.amounts;
    if (const auto on = amounts.find("realistic.slowcars"); on != amounts.end() && on->second == 0) return -1.0f;
    const auto floor = amounts.find("realistic.slowfloor");
    return floor == amounts.end() ? 0.15f : static_cast<float>(std::clamp(floor->second, 0.0, 100.0) / 100.0);
}
float NativeShoppers() {   // realistic.shoppers=N, likewise: shopping trips for ten drivers, 3 when not given; 0: none
    if (!BuiltinModOn("realistic")) return 0.0f;
    const auto setting = gCachedChoices.amounts.find("realistic.shoppers");
    if (setting == gCachedChoices.amounts.end() || !std::isfinite(setting->second)) return 3.0f;
    return static_cast<float>(std::clamp(setting->second, 0.0, 100.0));
}
int NativeShopGroups() {   // realistic.shopgroups=N, likewise: in how many groups the homes search anew; 0: by the city's size
    const auto setting = gCachedChoices.amounts.find("realistic.shopgroups");
    return setting == gCachedChoices.amounts.end() ? 0 : static_cast<int>(std::clamp(setting->second, 0.0, 100000.0));
}
int NativeSpareLimit() {   // realistic.sparelimit=PERCENT, likewise: 25 when not given, 0 for the game's rule; asked for every lot
    if (gSpareLimit >= 0) return gSpareLimit;
    if (!BuiltinModOn("realistic")) return gSpareLimit = 0;
    const auto setting = gCachedChoices.amounts.find("realistic.sparelimit");
    return gSpareLimit = setting == gCachedChoices.amounts.end() ? 25 : static_cast<int>(std::clamp(setting->second, 0.0, 100.0));
}
unsigned NativeSpareRules() {
    if (gSpareRules >= 0) return unsigned(gSpareRules);
    static constexpr const char* kSettings[] = {"realistic.secondsearch", "realistic.failedfirst",
                                                 "realistic.unnumbered"};   // in the order of SpareRule's bits
    gSpareRules = 0;
    for (int i = 0; i < int(std::size(kSettings)) && NativeSpareLimit() > 0; ++i) {
        const auto setting = gCachedChoices.amounts.find(kSettings[i]);
        if (setting == gCachedChoices.amounts.end() || setting->second != 0) gSpareRules |= 1 << i;
    }
    return unsigned(gSpareRules);
}
bool NativeModsReadOnce(const cGZPersistResourceKey& key) { return gReadOnce.count({key.type, key.group, key.instance}) != 0; }
bool NativeModsChangeCapacities() {   // the slider replaces the only other mod that does
    return !gGameCapacities && std::any_of(gPairChanges.begin(), gPairChanges.end(), [](const auto& change) { return change.first.second == 0x27812834; });
}

bool NativePairsWithoutMods(const cGZPersistResourceKey& key, std::uint32_t property, std::vector<std::uint32_t>& pairs) {
    void* raw = nullptr;
    if (gPairChanges.empty() || !SL::spRM || !SL::spRM->GetResource(key, 0xa52160f5, &raw, 0, nullptr) || !raw) return false;
    auto* exemplar = static_cast<sc4::cISCResExemplar*>(raw);
    bool changed = false;
    // From the record that supplies the property: the exemplar, else its nearest cohort that has it. It is a mod's while our file
    // supplies that record and the value is the one we wrote; a property the mod added comes from the next cohort without it.
    const auto supplied = [&](auto* record) {
        if (!record->IsPropertyLocal(property)) return false;
        sc4::cSCPropertyHelp::GetPropertyValue(record->AsISCPropertyHolder(), property, pairs);
        cGZPersistResourceKey at;
        record->GetKey(at);
        const auto ours = gPairChanges.find({{at.type, at.group, at.instance}, property});
        if (ours == gPairChanges.end() || SegmentOf(at) != gModsSegment ||
            !std::equal(pairs.begin(), pairs.end(), ours->second.with.begin(), ours->second.with.end())) return true;
        changed = true;
        pairs.assign(ours->second.without.begin(), ours->second.without.end());
        return !pairs.empty();
    };
    if (!supplied(exemplar))
        for (sc4::cISCResExemplarCohort* cohort = exemplar->GetCohort(); cohort && !supplied(cohort); cohort = cohort->GetParent()) {}
    exemplar->Release();
    return changed;
}

// Kit verb exemplarprop: one exemplar property as the resource manager serves it (with the mods' packed file in front).
void NativeExemplarPropertyReport(std::uint32_t group, std::uint32_t instance, std::uint32_t property) {
    const cGZPersistResourceKey key{0x6534284a, group, instance};
    void* raw = nullptr;
    if (!SL::spRM || !SL::spRM->GetResource(key, 0xa52160f5, &raw, 0, nullptr) || !raw) {
        std::printf("exemplarprop %08x %08x %08x: no record\n", group, instance, property);
        return;
    }
    auto* exemplar = static_cast<sc4::cISCResExemplar*>(raw);
    const sc4::cISCPropertyHolder* holder = exemplar->AsISCPropertyHolder();
    std::string text;
    const sc4::cISCProperty* prop = holder->GetProperty(property);
    const cIGZVariant* v = prop ? prop->GetPropertyValue() : nullptr;
    if (!v) {
        text = " absent";
    } else {
        // the stored type: an array's elements, or the scalar
        const bool array = (v->GetType() & cIGZVariant::kTypeArrayFlag) != 0;
        const std::uint16_t type = v->GetType() & 0x7fff;
        const std::uint32_t count = array ? v->GetCount() : 1;
        char value[48];
        for (std::uint32_t i = 0; i < count; ++i) {
            switch (type) {
                case cIGZVariant::kTypeBool: std::snprintf(value, sizeof value, " %d", array ? v->RefBool()[i] : v->GetValBool()); break;
                case cIGZVariant::kTypeUint8: std::snprintf(value, sizeof value, " %u", array ? v->RefUint8()[i] : v->GetValUint8()); break;
                case cIGZVariant::kTypeUint16: std::snprintf(value, sizeof value, " %u", array ? v->RefUint16()[i] : v->GetValUint16()); break;
                case cIGZVariant::kTypeUint32: std::snprintf(value, sizeof value, " %u", array ? v->RefUint32()[i] : v->GetValUint32()); break;
                case cIGZVariant::kTypeSint32: std::snprintf(value, sizeof value, " %d", array ? v->RefSint32()[i] : v->GetValSint32()); break;
                case cIGZVariant::kTypeSint64:
                    std::snprintf(value, sizeof value, " %lld", static_cast<long long>(array ? v->RefSint64()[i] : v->GetValSint64()));
                    break;
                case cIGZVariant::kTypeFloat32: std::snprintf(value, sizeof value, " %g", array ? v->RefFloat32()[i] : v->GetValFloat32()); break;
                default: std::snprintf(value, sizeof value, " (type %u)", type); i = count; break;
            }
            text += value;
        }
    }
    std::printf("exemplarprop %08x %08x %08x:%s\n", group, instance, property, text.c_str());
    exemplar->Release();
}

}  // namespace native
