// Platform glue of the native Metal application (no recovered counterpart on macOS); derived from the early host.
#include "platform/GameDataPath.h"
#include "app/NativeUi.h"
#include "gz/GZCOM.h"
#include "sc4/WinText.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "app/NativeBoot.h"
#include "app/NativeWinMgr.h"
#include "gz/Buffer.h"
#include "gz/GZCOMDirector.h"
#include "gz/GZFramework.h"
#include "gz/LegacyControl.h"
#include "gz/ScriptTerp.h"
#include "gz/ScriptVocab.h"
#include "gz/ScriptableControlSet.h"
#include "gz/UIScriptService.h"
#include "gz/SmallObjects.h"
#include "gz/WinBMP.h"
#include "platform/CityLock.h"
#include "gz/cIGZPersistDBSegment.h"
#include "gz/cIGZPersistResourceManager.h"
#include "sc4/ServiceLocator.h"
#include "gz/WinBtn.h"
#include "gz/WinFlatRect.h"
#include "gz/WinFolders.h"
#include "gz/WinGen.h"
#include "rz/LanguageManager.h"
#include "rz/cRZSysServPtr.h"
#include "gz/WinStyle.h"
#include "gz/WinCtrlFactory.h"
#include "gz/RZServices.h"
#include "gz/WinCtrlMgr.h"
#include "gz/WinFont.h"
#include "gz/WinGrid.h"
#include "gz/WinKnob.h"
#include "gz/WinLineInput.h"
#include "gz/WinTextEdit.h"
#include "gz/WinListBox.h"
#include "gz/WinSlider.h"
#include "gz/WinText.h"
#include "rz/COMDirectors.h"
#include "sc4/SLString.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/StringDetokenizer.h"
#include "sc4/WinAuraAlert.h"
#include "sc4/WinMapView.h"
#include "sc4/WinRCI.h"
#include "sc4/WinMiniMap.h"
#include "sc4/WinTrendBar.h"
#include "sc4/WinSmallViews.h"
#include "rz/cRZString.h"

#include "dbpf/DBPFReader.h"

namespace native { void RegisterScriptControlMakers(cIGZWinMgr* mgr); bool CreateStockControl(std::uint32_t classId, std::uint32_t iid, void** out); }
namespace native {
namespace {

WinMgr* g_mgr = nullptr;
cIGZUIScriptService* g_service = nullptr;

// ---- the image loader: PNG resources of the game data (read with the recovered DBPF reader; the engine's own path
// goes through cGZPersistResourceManager + the Gimex factory, which is not wired in the host yet) -------------------
std::string GameDataDir() { return platform::GameDataDir(); }

PngDecoder g_decodePng = nullptr;   // set by host_main.mm (ImageIO lives there)

}  // namespace

// The standard bitmap resources (type 0x856ddbac, PNG) of the game data, searched in the engine's package order; one counted reference.
// The packages in lookup order: the language's SimCityLocale.dat first (its strings and art override the base ones), then
// the expansion and the base packages, the later-loaded package first as the game's resource manager resolves them. Names match without regard to case (the PC data spells some ".DAT"); the language folder is
// the language manager's current one.
std::string FindDataFile(const std::string& relative) {
    std::error_code error;
    if (std::filesystem::exists(GameDataDir() + relative, error)) return GameDataDir() + relative;
    std::filesystem::path dir = GameDataDir();
    for (const auto& part : std::filesystem::path(relative)) {
        std::string want = part.string(), found;
        for (char& c : want) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (const auto& entry : std::filesystem::directory_iterator(dir, error)) {
            std::string name = entry.path().filename().string();
            for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (name == want) { found = entry.path().filename().string(); break; }
        }
        if (found.empty()) return {};
        dir /= found;
    }
    return dir.string();
}

// A record's bytes (decompressed). Once the game's resource manager is up it answers, the way every resource of the
// original is found: the segments in their registration order, so a plugin's record replaces the shipped one (and loose
// plugin records are found at all). Before that (early start-up) the shipped packages are read directly.
bool LoadResourceBytes(std::uint32_t type, std::uint32_t group, std::uint32_t instance, std::vector<std::uint8_t>& bytes) {
    if (SL::spRM) {
        const cGZPersistResourceKey key{type, group, instance};
        cIGZPersistDBSegment* segment = nullptr;
        if (!SL::spRM->FindDBSegment(key, &segment) || !segment) return false;
        bool ok = false;
        cIGZPersistDBRecord* record = nullptr;
        if (segment->OpenRecord(key, &record, 1) && record) {
            const std::uint32_t size = record->GetSize();
            bytes.resize(size);
            ok = size == 0 || record->GetFieldVoid(bytes.data(), size);
            segment->CloseRecord(record);
            record->Release();
        }
        segment->Release();
        if (!ok) bytes.clear();
        return ok;
    }
    static std::vector<std::unique_ptr<dbpf::Package>> packages;
    static std::vector<std::string> names;
    // The current language's folder, as cSC4App::GetDataDirectory(out, 0) appends it; this can run before the start-up
    // picks the language, so a later change reopens the packages.
    cRZString folder("English");
    cRZSysServPtr<cIGZLanguageManager, kGZSID_cRZLanguageManager, kGZIID_cIGZLanguageManager> languages;
    if (languages) languages->GetLanguageDirectoryName(folder, 0);
    const std::string locale = std::string(folder.ToChar()) + "/SimCityLocale.dat";
    if (!names.empty() && names.front() != locale) {
        names.clear();
        packages.clear();
    }
    if (names.empty()) {
        names.push_back(locale);
        // later packages override earlier ones in the game's resource manager: the expansion first, then the base set newest first
        for (const char* name : {"EP1.dat", "SimCity_5.dat", "SimCity_4.dat", "SimCity_3.dat", "SimCity_2.dat", "SimCity_1.dat", "Intro.dat"})
            names.push_back(name);
    }
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i == packages.size()) {   // open the next one only when the earlier ones do not have it
            auto package = std::make_unique<dbpf::Package>();
            const std::string path = FindDataFile(names[i]);
            if (!path.empty()) package->Open(path);
            packages.push_back(std::move(package));
        }
        const dbpf::Entry* entry = packages[i]->Find(type, group, instance);
        if (entry && packages[i]->Read(*entry, bytes)) return true;
    }
    return false;
}

cGZBuffer* LoadBitmapResource(std::uint32_t group, std::uint32_t instance) {
    if (!g_decodePng) return nullptr;
    std::vector<std::uint8_t> bytes;
    if (!LoadResourceBytes(0x856ddbac, group, instance, bytes)) return nullptr;
    return g_decodePng(bytes);
}

PngDecoder DecodeFunction() { return g_decodePng; }

namespace {

class HostScriptServices final : public IVocabularyServices, public IScriptControlHost, public IScriptTerpHost {
public:
    // ---- IVocabularyServices (spLocalVocab)
    IVocabulary* Cached() override { return cached_; }
    void AddRefCached() override { if (cached_) cached_->AddRef(); }
    void ReleaseCached() override { if (cached_ && cached_->Release() == 0) cached_ = nullptr; }
    bool CreateCached() override {
        void* object = nullptr;
        if (!GZCOM() || !GZCOM()->CreateInstance(0xba2e7954, kGZIID_cIGZScriptVocab, &object) || !object) return false;
        cached_ = reinterpret_cast<IVocabulary*>(static_cast<IScriptVocab*>(static_cast<cIGZUnknown*>(object)));
        return true;
    }
    // ---- IScriptTerpHost
    IScriptVocab* CreateVocabulary() override { auto* v = new cGZScriptVocab(); v->AddRef(); return v; }
    // ---- IScriptControlHost
    cIGZWin* CreateControl(std::uint32_t clsid, std::uint32_t iid) override {
        void* object = nullptr;
        if (!GZCOM() || !GZCOM()->CreateInstance(clsid, iid, &object) || !object) {
            if (std::getenv("HOST_DEBUG")) std::printf("ui: no class for control clsid %08x (iid %08x)\n", clsid, iid);
            return nullptr;
        }
        void* window = nullptr;
        const bool ok = static_cast<cIGZUnknown*>(object)->QueryInterface(0x22ba0121, &window);
        static_cast<cIGZUnknown*>(object)->Release();
        return ok ? static_cast<cIGZWin*>(window) : nullptr;
    }
    cIGZWin* GetMainWindow() override { return g_mgr->GetMainWindow(); }
    bool UnscriptWindow(cIGZWin*, cIGZString&) override { return false; }   // unscript_IGZWin is not recovered
    bool LoadScriptString(std::uint32_t group, std::uint32_t instance, cIGZString& out) override { return LoadLocalizedString(group, instance, out); }
    cIGZBuffer* LoadScriptBuffer(std::uint32_t group, std::uint32_t instance) override { return LoadBitmapResource(group, instance); }
    // the colour manager's font mapping: a style name of the [Font Styles] table -> its style id
    std::uint32_t FontStyleFromName(const cIGZString& name) override {
        gz::IWinFontSource* fonts = gz::WinFontSource();
        return fonts ? fonts->StyleId(name.ToChar()) : 0;
    }
    // the Graphic Options' four resolution labels: the logical resolutions this window offers (ResolutionChoice)
    void GetNativeResolution(int index, int& width, int& height) override { ResolutionChoice(index, width, height); }
private:
    IVocabulary* cached_ = nullptr;
} g_services;

template <class T>
cIGZUnknown* MakeWin() { return static_cast<cIGZUnknown*>(static_cast<cIGZWin*>(new T(g_mgr))); }

}  // namespace

void SetPngDecoder(PngDecoder decoder) { g_decodePng = decoder; }

namespace {
int g_windowW = 1024, g_windowH = 768, g_gameH = 768;
}  // namespace
void SetDisplayGeometry(int windowWidth, int windowHeight, int gameHeight) {
    g_windowW = windowWidth; g_windowH = windowHeight; g_gameH = gameHeight;
}
// The four logical resolutions on offer: the largest four of the usual heights that fit the window (so the UI never
// shrinks below its drawn size), each as wide as the window's aspect ratio makes it. The height the game runs at is always
// one of them (a --scale or an earlier window size can give a height off the list), so one button shows the current choice.
bool ResolutionChoice(int index, int& width, int& height) {
    static constexpr int kHeights[] = {600, 720, 768, 900, 1080, 1200, 1440, 1600, 2160};
    std::vector<int> fit;
    for (int h : kHeights) if (h <= g_windowH) fit.push_back(h);
    if (g_gameH >= 480 && std::find(fit.begin(), fit.end(), g_gameH) == fit.end()) {
        fit.push_back(g_gameH);
        std::sort(fit.begin(), fit.end());
    }
    if (fit.empty()) fit.push_back(g_windowH);
    while (fit.size() > 4) fit.erase(fit.front() == g_gameH ? fit.begin() + 1 : fit.begin());
    if (index < 0 || index >= int(fit.size())) { width = height = 0; return false; }
    height = fit[std::size_t(index)];
    width = int(std::lround(double(height) * g_windowW / std::max(1, g_windowH)));
    return true;
}
int CurrentGameHeight() { return g_gameH; }

DisplaySettings LoadDisplaySettings() {
    DisplaySettings settings;
    std::ifstream in(SettingsDirectory() + "/display.conf");
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("game-height=", 0) == 0) settings.gameHeight = std::atoi(line.c_str() + 12);
        else if (line.rfind("display-mode=", 0) == 0) {
            const std::string mode = line.substr(13);
            settings.mode = mode == "borderless" ? DisplayMode::Borderless : mode == "fullscreen" ? DisplayMode::Fullscreen : DisplayMode::Windowed;
        } else if (line.rfind("figures=", 0) == 0) {
            settings.figures = line.substr(8);
        } else if (line.rfind("effects=", 0) == 0) {
            settings.effects = line.substr(8);
        } else if (line.rfind("renderer=", 0) == 0) {
            const std::string renderer = line.substr(9);
            settings.renderer = renderer == "opengl" ? RendererChoice::OpenGL : renderer == "vulkan" ? RendererChoice::Vulkan : RendererChoice::Automatic;
        } else if (line.rfind("fullscreen-size=", 0) == 0) {
            FullscreenSize size;
            if (std::sscanf(line.c_str() + 16, "%dx%d@%f", &size.width, &size.height, &size.refresh) >= 2 && size.width > 0 && size.height > 0)
                settings.size = size;
        }
    }
    return settings;
}
void SaveDisplaySettings(const DisplaySettings& settings) {
    std::error_code error;
    std::filesystem::create_directories(SettingsDirectory(), error);
    static constexpr const char* kModes[] = {"windowed", "borderless", "fullscreen"};
    std::ofstream out(SettingsDirectory() + "/display.conf");
    out << "# Graphic Options: the game's logical height (Resolution; --scale overrides it), the display mode\n"
           "# (windowed, borderless or fullscreen; --fullscreen overrides it), the fullscreen mode's size and the renderer\n"
           "# (opengl or vulkan; none: Vulkan where it runs the game, else OpenGL) and the visual effects on (ao, sharpen, grade, bloom)\n"
           "# figures: the Figures panel (open, left, top, ticked figures)\n";
    if (settings.gameHeight > 0) out << "game-height=" << settings.gameHeight << "\n";
    out << "display-mode=" << kModes[static_cast<int>(settings.mode)] << "\n";
    if (settings.size.width > 0 && settings.size.height > 0) {
        char size[64];
        std::snprintf(size, sizeof size, "%dx%d@%g", settings.size.width, settings.size.height, double(settings.size.refresh));
        out << "fullscreen-size=" << size << "\n";
    }
    if (!settings.effects.empty()) out << "effects=" << settings.effects << "\n";
    if (!settings.figures.empty()) out << "figures=" << settings.figures << "\n";
    if (settings.renderer != RendererChoice::Automatic) out << "renderer=" << (settings.renderer == RendererChoice::OpenGL ? "opengl" : "vulkan") << "\n";
}
int LoadDisplayHeight() { return LoadDisplaySettings().gameHeight; }
void SaveDisplayHeight(int height) {
    DisplaySettings settings = LoadDisplaySettings();
    settings.gameHeight = height;
    SaveDisplaySettings(settings);
}

namespace {
DisplayModeHost g_displayModeHost;
}  // namespace
void SetDisplayModeHost(DisplayModeHost host) { g_displayModeHost = std::move(host); }
const DisplayModeHost& GetDisplayModeHost() { return g_displayModeHost; }

// The game's string resources (LTEXT, type 0x2026960b): a u16 character count, the marker 0x1000, then that many UTF-16LE
// characters; a record without the marker is plain 8-bit text. Stored as UTF-8, the encoding the native fonts read.
bool LoadLocalizedString(std::uint32_t group, std::uint32_t instance, cIGZString& out) {
    std::vector<std::uint8_t> bytes;
    if (!LoadResourceBytes(0x2026960b, group, instance, bytes) || bytes.empty()) return false;
    std::string text;
    if (bytes.size() >= 4 && bytes[2] == 0x00 && bytes[3] == 0x10) {
        const std::size_t count = std::min<std::size_t>(std::size_t(bytes[0]) | std::size_t(bytes[1]) << 8, (bytes.size() - 4) / 2);
        for (std::size_t i = 0; i < count; ++i) {
            std::uint32_t c = std::uint32_t(bytes[4 + 2 * i]) | std::uint32_t(bytes[5 + 2 * i]) << 8;
            if (c >= 0xd800 && c < 0xdc00 && i + 1 < count) {   // a surrogate pair
                const std::uint32_t low = std::uint32_t(bytes[6 + 2 * i]) | std::uint32_t(bytes[7 + 2 * i]) << 8;
                if (low >= 0xdc00 && low < 0xe000) { c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00); ++i; }
            }
            if (c < 0x80) text += char(c);
            else if (c < 0x800) { text += char(0xc0 | c >> 6); text += char(0x80 | (c & 0x3f)); }
            else if (c < 0x10000) { text += char(0xe0 | c >> 12); text += char(0x80 | (c >> 6 & 0x3f)); text += char(0x80 | (c & 0x3f)); }
            else { text += char(0xf0 | c >> 18); text += char(0x80 | (c >> 12 & 0x3f)); text += char(0x80 | (c >> 6 & 0x3f)); text += char(0x80 | (c & 0x3f)); }
        }
    } else {
        text.assign(bytes.begin(), bytes.end());
    }
    out.AssignFromChars(text.c_str(), static_cast<std::uint32_t>(text.size()));
    return true;
}

// SC4LoadExemplarString (Mac i386 0x000d5d94) + SC4LoadString (0x000d5adc). Deviation: the Mac build then turns every
// U+2022 bullet into a U+200B zero-width space (its fonts lacked the glyph); the native fonts draw it, so it stays.
bool LoadExemplarString(cIGZString& out, sc4::cISCPropertyHolder* holder, std::uint32_t property,
                        sc4::cSCStringDetokenizer* detokenizer) {
    cGZPersistResourceKey key{0, 0, 0};
    if (!holder || !sc4::cSCPropertyHelp::GetPropertyValue(holder, property, key) ||
        !LoadLocalizedString(key.group, key.instance, out)) {
        out.AssignFromCString(nullptr);
        return false;
    }
    if (!detokenizer) detokenizer = NativeDetokenizer();
    if (detokenizer) return detokenizer->Detokenize(out, out);
    return true;
}

// RZ::WCM()'s control entries for the composite controls (the grid's and list box's scroll bars, the option groups'
// children) and its stock images: built from the recovered classes. Nothing answered them natively, so a grid never got
// its scroll bar.

// The stock images cSC4App::SetupWinCtrlMgr (Mac i386 0x0000d190) registers under the window control manager's ids: UI art
// {0x856ddbac, 0x46a006b0, instance}. {instance, stock id}.
constexpr std::pair<std::uint32_t, std::uint32_t> kStock[] = {
    {0x46a006a2, 0xa8963eb8}, {0x46a006a2, 0xe8963ef1}, {0x144161ea, 0x68963ebe}, {0x144161ea, 0xa8963ef3},
    {0x0000000a, 0xc8963ef6}, {0x82b99d9d, 0x68963ed6}, {0x62b99d31, 0x68963ed8}, {0x42e55fd4, 0x48963eee},
    {0xe78ffc90, 0xe8963edf}, {0xc2b66daa, 0xe8963ee5}, {0x46a006a4, 0xc8963ed3}, {0x46a006a6, 0xe8963ec7},
    {0x46a006a7, 0x88963ec1}, {0x46a006a8, 0xa8963ec4}, {0x46a006a5, 0xa8963eea}, {0xe2b14588, 0xe2b14588},
    {0x62b19ce9, 0xe2b14589}};

void ForEachStockControlImage(const std::function<void(std::uint32_t stockId, cGZBuffer* image)>& use) {
    for (const auto& [instance, stock] : kStock) {
        cGZBuffer* image = LoadBitmapResource(0x46a006b0, instance);   // one reference
        if (!image) continue;
        use(stock, image);
        image->Release();
    }
}

class CtrlFactory final : public gz::IWinCtrlFactory {
public:
    // RZ::WCM()->CreateCtrl: the control manager's creators and its stock classes (the option group's radio buttons
    // 0xa8963e4b, the list box 0x28963e36, ...), then the COM classes.
    bool CreateCtrl(std::uint32_t classId, std::uint32_t iid, void** out) override {
        if (CreateStockControl(classId, iid, out)) return true;   // app/NativeUiMakers.cpp
        return GZCOM() && GZCOM()->CreateInstance(classId, iid, out) && *out;
    }
    // cGZWinCtrlMgr::CreateScrollbar (Mac i386 0x0016a9f2): the id, the direction, the stock scroll bar skin, the range
    // and the value.
    gz::cIGZWinScrollbar* CreateScrollbar(std::uint32_t id, int direction, int low, int high, int value) override {
        auto* bar = new gz::cGZWinScrollbar(g_mgr);
        auto* view = static_cast<gz::cIGZWinScrollbar*>(bar);
        view->AddRef();
        gz::cIGZWinSlider* slider = view->AsIGZWinSlider();
        view->AsIGZWin()->SetID(id);
        slider->SetDirection(static_cast<gz::tSliderWindowDirection>(direction));
        slider->SetImage(Image(0xe8963ec7), nullptr);
        slider->SetMinimumValue(low);
        slider->SetMaximumValue(high);
        view->SetValue(value);
        return view;
    }
    // RZ::WCM() vslot 0xf8 DefaultColor: the manager's color table (the combo boxes' fill, outline and highlight colors).
    std::uint32_t DefaultColor(int id) override {
        gz::cIGZWinCtrlMgr* manager = RZ::WCM();
        return manager ? manager->DefaultColor(id) : 0xff000000u;
    }
    std::uint32_t DoubleClickMilliseconds() override {   // RZ::WCM() [40]
        gz::cIGZWinCtrlMgr* manager = RZ::WCM();
        return manager ? manager->GetDoubleClickTimeMilliseconds() : 500;
    }
    // RZ::WCM() vslot 0x48 CreateButton(style, ...): the generic window title bar's system buttons (style 2), one reference.
    gz::cIGZWinBtn* CreateButton(std::uint32_t style, std::uint32_t id, const char* caption, cIGZBuffer* image, const cRZRect* area,
                                 std::uint32_t key) override {
        gz::cIGZWinCtrlMgr* manager = RZ::WCM();
        return manager ? manager->CreateButton(style, id, cRZString(caption ? caption : ""), image, area, key) : nullptr;
    }
    // RZ::WCM() vslot 0x28: the system font of an id (borrowed), as the font itself.
    cIGZUnknown* Font(std::uint32_t id) override {
        gz::cIGZWinCtrlMgr* manager = RZ::WCM();
        gz::IWinFont* font = manager ? manager->SystemFont(static_cast<int>(id)) : nullptr;
        return font ? font->AsFont() : nullptr;
    }
    // The stock images cSC4App::SetupWinCtrlMgr (Mac i386 0x0000d190) registers: UI art {0x856ddbac, 0x46a006b0, instance}
    // under the window control manager's ids. Loaded on first use, kept for the session (borrowed pointers).
    cIGZBuffer* Image(std::uint32_t id) override {
        auto cached = images_.find(id);
        if (cached != images_.end()) return cached->second;
        cIGZBuffer* image = nullptr;
        for (const auto& [instance, stock] : kStock)
            if (stock == id) { image = LoadBitmapResource(0x46a006b0, instance); break; }
        images_[id] = image;   // the table keeps the reference
        return image;
    }

private:
    std::map<std::uint32_t, cIGZBuffer*> images_;
};

void InstallWinHtmlHosts();   // app/NativeWinHtml.cpp
void RegisterWinHtmlMakers(cIGZWinMgr* mgr);

bool InitUiScripts(WinMgr* mgr) {
    g_mgr = mgr;
    static CtrlFactory ctrlFactory;
    gz::SetWinCtrlFactory(&ctrlFactory);
    // cSLString: the strings come straight from the packages (the resource manager has no string factory natively)
    static struct : sc4::ISLStringHost {
        int LanguageOffset() override {   // Mac i386 cSLString::Load: RZ::LM() vslot 0x1c GetCurrentLanguage, added to the group first
            cIGZLanguageManager* languages = RZ::LM();
            return languages ? static_cast<int>(languages->GetCurrentLanguage()) : 0;
        }
        sc4::cSCStringDetokenizer* Detokenizer() override { return NativeDetokenizer(); }
        bool LoadText(const cGZPersistResourceKey& key, cIGZString& out) override { return LoadLocalizedString(key.group, key.instance, out); }
    } stringHost;
    sc4::SetSLStringHost(&stringHost);
    cGZFramework* framework = BootFramework();
    if (!framework || !GZCOM()) { std::printf("ui: no framework (run the boot first)\n"); return false; }

    // GZCOM class makers: the recovered classes the scripts create (constructors take the window manager)
    gz::RegisterDirectorMaker("cGZUIScriptService", +[]() -> cIGZUnknown* { return static_cast<cIGZUIScriptService*>(new cGZUIScriptService()); });
    gz::RegisterDirectorMaker("cGZScriptableControlSet", +[]() -> cIGZUnknown* { return static_cast<cIGZScriptableControlSet*>(new cGZScriptableControlSet()); });
    gz::RegisterDirectorMaker("cGZLegacyControl", +[]() -> cIGZUnknown* { return static_cast<cIGZScriptableControl*>(new cGZLegacyControl()); });
    gz::RegisterDirectorMaker("cGZScriptVocab", +[]() -> cIGZUnknown* { return static_cast<IScriptVocab*>(new cGZScriptVocab()); });
    gz::RegisterDirectorMaker("cGZScriptTerp", +[]() -> cIGZUnknown* { return static_cast<cIGZScriptTerp*>(new cGZScriptTerp()); });
    gz::RegisterDirectorMaker("cGZWinGen", +[]() -> cIGZUnknown* { return MakeWin<gz::cGZWinGen>(); });
    gz::RegisterDirectorMaker("cGZWinText", +[]() -> cIGZUnknown* { return MakeWin<gz::cGZWinText>(); });
    gz::RegisterDirectorMaker("cGZWinBtn", +[]() -> cIGZUnknown* { return MakeWin<gz::cGZWinBtn>(); });
    gz::RegisterDirectorMaker("cGZWinBMP", +[]() -> cIGZUnknown* { return MakeWin<gz::cGZWinBMP>(); });
    gz::RegisterDirectorMaker("cGZWinCustom", +[]() -> cIGZUnknown* { return MakeWin<gz::cGZWinCustom>(); });
    gz::RegisterDirectorMaker("cSC4WinGenTransparent", +[]() -> cIGZUnknown* { return MakeWin<sc4::cSC4WinGenTransparent>(); });
    // cSC4WinText (clsid 0xaa7cecfd): the game's text window, a cGZWinText that wraps and ellipsizes its caption itself
    gz::RegisterDirectorMaker("cSC4WinText", +[]() -> cIGZUnknown* { return MakeWin<sc4::cSC4WinText>(); });
    gz::RegisterDirectorMaker("cGZWinFlatRect", +[]() -> cIGZUnknown* { return MakeWin<gz::cGZWinFlatRect>(); });
    // The folder tab strip (clsid 0x78e8055): the script view's tabs.
    gz::RegisterDirectorMaker("cGZWinFolders", +[]() -> cIGZUnknown* { return MakeWin<gz::cGZWinFolders>(); });
    gz::RegisterDirectorMaker("cSC4WinMapView", +[]() -> cIGZUnknown* { return MakeWin<sc4::cSC4WinMapView>(); });   // clsid 0x28c5a41f
    // the data views' custom views (GZCOM 0x6a19bdd8, 0x4a19bde3, 0x4b8ea424)
    gz::RegisterDirectorMaker("cSC4PipeCustomView", +[]() -> cIGZUnknown* { return static_cast<cIGZUnknown*>(gzcom::GZCOM_CreatecSC4PipeCustomView()); });
    gz::RegisterDirectorMaker("cSC4SubwayCustomView", +[]() -> cIGZUnknown* { return static_cast<cIGZUnknown*>(gzcom::GZCOM_CreatecSC4SubwayCustomView()); });
    gz::RegisterDirectorMaker("cSC4NetworkLayoutCustomView", +[]() -> cIGZUnknown* {
        return static_cast<cIGZUnknown*>(gzcom::GZCOM_CreatecSC4NetworkLayoutCustomView());
    });
    gz::RegisterDirectorMaker("cSC4WinMiniMap", +[]() -> cIGZUnknown* { return MakeWin<sc4::cSC4WinMiniMap>(); });   // the city view's corner minimap
    // The city toolbar's gauges (clsids 0xc7a0e17e RCI bar, 0xaa5c2f86 trend bar, mayor rating bar): without makers the script
    // built bare windows in their place, so the RCI meter and the opinion polls never showed anything.
    gz::RegisterDirectorMaker("cSC4WinRCI", +[]() -> cIGZUnknown* { return MakeWin<sc4::cSC4WinRCI>(); });
    gz::RegisterDirectorMaker("cSC4WinTrendBar", +[]() -> cIGZUnknown* { return MakeWin<sc4::cSC4WinTrendBar>(); });
    gz::RegisterDirectorMaker("cSC4WinAuraBar", +[]() -> cIGZUnknown* { return MakeWin<sc4::cSC4WinAuraBar>(); });
    // The city view's alert border (clsid 0xca5d3294): the frame over the whole view that a disaster, a city situation or the pause shows.
    gz::RegisterDirectorMaker("cSC4WinAlertBorder", +[]() -> cIGZUnknown* { return MakeWin<sc4::cSC4WinAlertBorder>(); });
    // The slider (clsid 0x21325208) and the grid (0xdaa6b9bf): without makers the scripts built bare windows in their place
    // (the audio options' volume sliders drew as filled boxes and its playlist took no rows).
    gz::RegisterDirectorMaker("cGZWinSlider", +[]() -> cIGZUnknown* { return MakeWin<gz::cGZWinSlider>(); });
    // The knob (clsid 0xcbcbf1e0): the drive dashboard's dials (speed, throttle, altitude); without a maker they were bare
    // windows, so the dashboard's dials drew as grey squares and took no images or values.
    gz::RegisterDirectorMaker("cGZWinKnob", +[]() -> cIGZUnknown* { return MakeWin<gz::cGZWinKnob>(); });
    // The list box (clsid 0x598) and the line input (0x21335c5a): the region dialogs' region list and name field.
    gz::RegisterDirectorMaker("cGZWinListBox", +[]() -> cIGZUnknown* {
        return static_cast<cIGZUnknown*>(static_cast<cIGZWin*>(new gz::cGZWinListBox(g_mgr, false)));
    });
    gz::RegisterDirectorMaker("cGZWinLineInput", +[]() -> cIGZUnknown* {
        return static_cast<cIGZUnknown*>(static_cast<cIGZWin*>(new gz::cGZWinLineInput(g_mgr, true)));
    });
    // The edit box (clsid 0x231a1c58): the establish-city dialog's city and mayor names.
    gz::RegisterDirectorMaker("cGZWinTextEdit", +[]() -> cIGZUnknown* { return MakeWin<gz::cGZWinTextEdit>(); });
    // The HTML viewer (clsid 0xaa12e5f5) and the news ticker's advice lists (0xca1492a2 view): without makers the ticker
    // script built bare windows and the advice lists never got their page.
    RegisterWinHtmlMakers(g_mgr);
    InstallWinHtmlHosts();
    RegisterScriptControlMakers(g_mgr);   // app/NativeUiMakers.cpp
    gz::RegisterDirectorMaker("cGZWinGrid", +[]() -> cIGZUnknown* {   // the director's default flags (Mac i386 CreateGZWinGrid 0x0073c2ee)
        return static_cast<cIGZUnknown*>(static_cast<cIGZWin*>(new gz::cGZWinGrid(g_mgr, 0x19bff)));
    });

    // seams
    SetVocabularyServices(&g_services);
    SetScriptControlHost(&g_services);
    SetScriptTerpHost(&g_services);

    // the window manager is a framework service (the script service reads the main window size from it)
    framework->AddSystemService(static_cast<cIGZSystemService*>(mgr));

    void* service = nullptr;
    if (!GZCOM()->CreateInstance(0xfa3562fb, kGZIID_cIGZUIScriptService, &service) || !service) {
        std::printf("ui: GZCOM could not create the UI script service\n");
        return false;
    }
    g_service = static_cast<cIGZUIScriptService*>(service);
    // ... and a framework service too (system service 0x5a356e15): SC4CreateWindowFromScript and the recovered dialogs find it there.
    framework->AddSystemService(static_cast<cIGZSystemService*>(static_cast<cGZUIScriptService*>(g_service)));
    return true;
}

cIGZWin* CreateWindowFromScript(const cGZPersistResourceKey& key, cIGZWin* parent, std::uint32_t id) {
    platform::AssertMainSide("CreateWindowFromScript");
    if (!g_service) return nullptr;
    return g_service->CreateWindowFromScript(key, parent, id);
}

}  // namespace native
