// display.conf: the player's Graphic Options that are the port's own (NativeUi.h, DisplaySettings).
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "app/NativeBoot.h"
#include "app/NativeUi.h"

namespace native {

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
        } else if (line.rfind("interface=", 0) == 0) {
            settings.look = line.substr(10) == "faithful" ? UiLook::Faithful : line.substr(10) == "modern" ? UiLook::Modern : UiLook::Original;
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
           "# (opengl or vulkan; none: Vulkan where it runs the game, else OpenGL), the visual effects on (ao, sharpen, grade, bloom, aa) and\n"
           "# the interface's look (faithful, modern; none: the original's)\n"
           "# figures: the Figures panel (open, left, top, ticked figures)\n";
    if (settings.gameHeight > 0) out << "game-height=" << settings.gameHeight << "\n";
    out << "display-mode=" << kModes[static_cast<int>(settings.mode)] << "\n";
    if (settings.size.width > 0 && settings.size.height > 0) {
        char size[64];
        std::snprintf(size, sizeof size, "%dx%d@%g", settings.size.width, settings.size.height, double(settings.size.refresh));
        out << "fullscreen-size=" << size << "\n";
    }
    if (!settings.effects.empty()) out << "effects=" << settings.effects << "\n";
    if (settings.renderer != RendererChoice::Automatic) out << "renderer=" << (settings.renderer == RendererChoice::OpenGL ? "opengl" : "vulkan") << "\n";
    if (!settings.figures.empty()) out << "figures=" << settings.figures << "\n";
    if (settings.look != UiLook::Original) out << "interface=" << (settings.look == UiLook::Modern ? "modern" : "faithful") << "\n";
}
int LoadDisplayHeight() { return LoadDisplaySettings().gameHeight; }
void SaveDisplayHeight(int height) {
    DisplaySettings settings = LoadDisplaySettings();
    settings.gameHeight = height;
    SaveDisplaySettings(settings);
}

}  // namespace native
