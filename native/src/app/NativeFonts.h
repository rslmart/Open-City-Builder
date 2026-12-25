// Platform glue of the native Metal application (no recovered counterpart on macOS); derived from the early host.
// The FreeType adapter behind the recovered cGZFont's seams (IFontHost / IFontRasterizer / IFontFace / IFontGlyph).
// The game links its own 2.0-era FreeType; this wraps the system one (Homebrew), one call per seam method.
#pragma once
#include <memory>
#include <mutex>
#include <string>

#include "platform/PerfLog.h"
#include "rz/LanguageManager.h"
#include "gz/RZServices.h"
#include "gz/FontServices.h"

namespace gz { class IWinFont; }

namespace native {

// The font of a style (RZ::WCM() vslot 0x28) for a picture of the city, borrowed. On the simulation thread (built-in mod "simthread") its own copy: a
// font keeps the glyphs and the texts it works with, and the windows draw with theirs at any time.
gz::IWinFont* CityFont(std::uint32_t styleId);   // linux/game_main_linux.cpp

// FreeType's library guards nothing itself. The simulation thread's fonts (CityFont) have a library of their own that no other thread uses, so
// neither side waits while the other opens a font file or draws a glyph; this is the lock of the other library, the windows' fonts'.
inline platform::CountedMutex<std::mutex, platform::CountedLockId::Fonts> g_freeType;

class FreeTypeFontHost final : public IFontHost, public IFontRasterizer {
public:
    FreeTypeFontHost();
    ~FreeTypeFontHost() override;
    bool Ok() const { return library_ != nullptr; }

    IFontRasterizer* Rasterizer() override { return this; }
    std::unique_ptr<IFontFace> NewFace(const std::string& utf8Path) override;
    bool FileExists(const cIGZString& path) override;
    bool GetPathExtension(const cIGZString& path, cIGZString& extension) override;
    // RZ::LM() vslot 0x38 GetCurrentLanguage (English, 9, before the language manager exists)
    std::uint32_t GetCurrentLanguage() override { cIGZLanguageManager* lm = RZ::LM(); return lm ? static_cast<std::uint32_t>(lm->GetCurrentLanguage()) : 9; }
    // XRGB8888, the host's display format
    void NativeColorToRGB(std::uint32_t n, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override { r = n >> 16; g = n >> 8; b = n; }
    std::uint32_t RGBToNativeColor(std::uint8_t r, std::uint8_t g, std::uint8_t b) override { return std::uint32_t(r) << 16 | std::uint32_t(g) << 8 | b; }

private:
    void* library_ = nullptr;   // FT_Library
    void* cityLibrary_ = nullptr;   // the simulation thread's, made with its first font; both are freed with this host
};

}  // namespace native
