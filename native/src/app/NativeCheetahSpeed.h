// NativeCheetahSpeed — the Faster Cheetah mod's speed selector (not game code). With the mod on the city toolbar shows
// "< xN (xA) >" in place of the four speed buttons: seven positions, each a multiple of turtle speed (x0 paused, x1 turtle,
// x2 llama, x40 cheetah, then cheetah with the simulator's live factor 2..4: x80, x120, x160). The arrows and Control+= /
// Control+- move one position; A is the speed the city really runs at, measured from the simulator's day messages, and
// "(…)" from a change of position until the first measurement at the new one.
// The position is read from the simulator each time and nothing is saved.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "sc4/Simulator.h"

namespace native {

constexpr std::uint32_t kCommandCheetahFaster = 0x0cbc4f01, kCommandCheetahSlower = 0x0cbc4f02;   // our own ids
constexpr std::uint32_t kKeyCheetahFaster = 0x200bb, kKeyCheetahSlower = 0x200bd;                 // Control + '=' / '-'
// the toolbar windows of the selector (our own ids): '<', the readout's "xN" and "(xA)" texts, '>', and the inset that holds
// the two texts
constexpr std::uint32_t kSelectorSlowerId = 0x0cbc4f11, kSelectorReadoutId = 0x0cbc4f12, kSelectorFasterId = 0x0cbc4f13;
constexpr std::uint32_t kSelectorMeasuredId = 0x0cbc4f14, kSelectorInsetId = 0x0cbc4f15;

constexpr int kSelectorTop = 6;
constexpr int kSelectorLabels[kSelectorTop + 1] = {0, 1, 2, 40, 80, 120, 160};   // x120 and x160 are nominal (17 and 12 ms)
constexpr double kSelectorNotMeasured = -1;   // no measurement yet at this position: the bracket shows an ellipsis

inline int SelectorPosition(bool paused, int speed, int cheetahFactor) { return paused ? 0 : speed < 2 ? speed + 1 : 2 + cheetahFactor; }
inline int SelectorPosition(const sc4::cSC4Simulator& simulator) {
    return SelectorPosition(simulator.IsPaused(), simulator.GetSimSpeed(), simulator.GetCheetahFactor());
}

// The readout's two texts: the set multiplier, and the measured speed in brackets, always with one decimal ("(x0.0)"
// while paused, "(…)", U+2026, while there is no measurement). SelectorCaption is the two as one line.
inline std::string SelectorSetCaption(int position) { return "x" + std::to_string(kSelectorLabels[position]); }
inline std::string SelectorMeasuredCaption(int position, double measured) {
    if (position != 0 && measured < 0) return "(\xe2\x80\xa6)";
    char text[32];
    std::snprintf(text, sizeof text, "(x%.1f)", position == 0 ? 0.0 : measured);
    return text;
}
inline std::string SelectorCaption(int position, double measured) {
    return SelectorSetCaption(position) + " " + SelectorMeasuredCaption(position, measured);
}

// One position up or down, clamped: down from turtle pauses, up from paused resumes at turtle. Nothing when there is
// no city. True when the position changed (it does not while the game holds its own pause, as in a disaster).
inline bool StepSelector(sc4::cSC4Simulator* simulator, int step) {
    if (!simulator) return false;
    const int before = SelectorPosition(*simulator), wanted = before + step;
    const int target = wanted < 0 ? 0 : wanted > kSelectorTop ? kSelectorTop : wanted;
    if (target == before) return false;
    if (target == 0) {
        simulator->Pause();
    } else {
        if (before == 0) simulator->Resume();
        simulator->SetSimSpeed(target < 3 ? target - 1 : 2);
        if (target >= 3) simulator->SetCheetahFactor(target - 2);
    }
    return SelectorPosition(*simulator) != before;
}

// The measured speed as a multiple of turtle (a day every 2 s is 1.0), from the day numbers and a clock in milliseconds:
// the first day after a Reset is the anchor; a day at least kWindowMs later gives the pace since the anchor and becomes
// the next anchor.
struct SelectorRate {
    static constexpr std::uint32_t kWindowMs = 1500;
    bool anchored = false;
    std::uint32_t day0 = 0, ms0 = 0;
    void Reset() { anchored = false; }
    bool OnDay(std::uint32_t day, std::uint32_t ms, double& measured) {
        if (anchored && ms - ms0 < kWindowMs) return false;
        const bool full = anchored;
        if (full) measured = (day - day0) * 2000.0 / (ms - ms0);
        anchored = true;
        day0 = day;
        ms0 = ms;
        return full;
    }
};

// The city toolbar's script with the selector in place of the pause, turtle, llama and cheetah buttons, drawn with the
// toolbar's own art: '<' and '>' are the turtle and cheetah button lines with the game's navy arrow pictures (the 10 x 13
// strips {46a006b0,13f15259} and {46a006b0,13f15258} of the shipped arrow buttons, script abfaef15: disabled, normal,
// pressed, hover), and the readout is an inset like the date's, below it, with the date text's line twice inside. All or
// nothing: a script without one of those lines, or one that already has our ids, is left as it is (false).
// The inset is built from the panel's image ({46a006b0,13d14ca0}, which the toolbar's frame and the date's background
// show; image rows are window rows - 1): a bitmap window over the old buttons shows the panel at its own place (so it
// matches the panel exactly), and four crops of the date box on it make a box 20 rows high (the date box is 23 and the
// row has 22 between the date box and the city name box): its top 6 rows (image rows 134-139) and its bottom 14
// (143-156), each as a left part (columns 90-159) and a right part (156-169 at the top, 156-175 below) moved 8 columns
// right, so the box is 90 wide. The right parts stop short of the panel's slanted edge, which runs 3 to 6 columns right
// of the date box; the speed pictures in the panel's image (rows 164-175, columns 96-183) all lie under the crops.
// The readout keeps its place as the figures change: "xN" ends at a fixed column (right-aligned in the first window)
// and "(xA)" starts at a fixed one (left-aligned in the second, 2 pixels in), and the date font's digits all have one
// width (6 pixels; 'x' 5, the brackets, the point and a space 3, the ellipsis 10), so within a number of digits nothing
// moves. The widest texts, "x160" (23 pixels) and "(x166.7)" (38), leave 6 or more pixels spare in each window, inside
// the box's light area (columns 100-175); a text wider than its window would wrap.
inline bool PatchSpeedSelectorScript(std::string& text) {
    std::vector<std::string> lines;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t end = text.find('\n', at);
        lines.push_back(text.substr(at, end == std::string::npos ? end : end + 1 - at));
        at = end == std::string::npos ? text.size() : end + 1;
    }
    auto find = [&](const char* needle) {
        for (std::size_t i = 0; i < lines.size(); ++i)
            if (lines[i].find(needle) != std::string::npos) return static_cast<int>(i);
        return -1;
    };
    // sets key=value in a line (an empty value drops the key); the values here are quoted, bracketed or bare words
    auto set = [](std::string line, const std::string& key, const std::string& value) {
        const std::string tag = " " + key + "=";
        const std::size_t at = line.find(tag);
        if (at == std::string::npos) return value.empty() ? line : line.insert(line.rfind('>'), tag.substr(1) + value + " ");
        std::size_t end = at + tag.size();
        const char open = end < line.size() ? line[end] : ' ';
        if (open == '"' || open == '(' || open == '{') end = line.find(open == '"' ? '"' : open == '(' ? ')' : '}', end + 1) + 1;
        else end = line.find_first_of(" >", end);
        return line.substr(0, at) + (value.empty() ? "" : tag + value) + line.substr(end);
    };
    const int pause = find("id=0xc998bb81"), turtle = find("id=0x6a4fbb31"), llama = find("id=0x4a4fbb60"), cheetah = find("id=0x8998bbdf");
    const int date = find("font=PUckDate");
    if (pause < 0 || turtle < 0 || llama < 0 || cheetah < 0 || date < 0 || find("id=0x0cbc4f1") >= 0) return false;
    // supports the shipped, line-oriented toolbar script: the lines copied below must be closed on their own line
    for (int model : {turtle, cheetah, date})
        if (lines[std::size_t(model)].rfind('>') == std::string::npos) return false;
    const std::string& pauseLine = lines[std::size_t(pause)];
    const std::string eol = pauseLine.size() >= 2 && pauseLine.compare(pauseLine.size() - 2, 2, "\r\n") == 0 ? "\r\n" : "\n";
    auto arrow = [&](int model, const char* id, const char* area, const char* image, const char* tip) {
        std::string line = set(set(set(set(lines[std::size_t(model)], "id", id), "area", area), "caption", ""), "image", image);
        line = set(set(set(set(line, "tipres", ""), "style", "standard"), "showcaption", "no"), "winflag_alphablend", "yes");
        return set(line, "tiptext", tip);
    };
    // a window showing a part of the panel's image (the date background's line, with our area, crop and buffering)
    auto bitmap = [&](const char* indent, const char* id, const char* area, const char* crop, const char* buffered) {
        return std::string(indent) + "<LEGACY clsid=GZWinBMP iid=IGZWinBMP " + id + "area=" + area
               + " fillcolor=(0,0,0) winflag_visible=yes winflag_enabled=yes winflag_moveable=no winflag_sizeable=no"
                 " winflag_sortable=no winflag_pbuff=" + buffered + " winflag_pbufftrans=no winflag_pbufferase=no winflag_pbuffvid=no"
                 " winflag_alphablend=no winflag_acceptfocus=yes winflag_mousetrans=no winflag_ignoremouse=no"
                 " image={46a006b0,13d14ca0} imagerect=" + crop + " notify=no transparentbkg=yes edgeimage=no >" + eol;
    };
    auto label = [&](const char* id, const char* area, const char* caption, const char* align) {
        return set(set(set(set(lines[std::size_t(date)], "id", id), "area", area), "caption", caption), "align", align);
    };
    const std::string readout = bitmap("   ", "id=0x0cbc4f15 ", "(94,159,184,179)", "(94,158,184,178)", "yes") + "   <CHILDREN>" + eol
                                + bitmap("      ", "", "(0,0,70,6)", "(90,134,160,140)", "no")
                                + bitmap("      ", "", "(70,0,84,6)", "(156,134,170,140)", "no")
                                + bitmap("      ", "", "(0,6,70,20)", "(90,143,160,157)", "no")
                                + bitmap("      ", "", "(70,6,90,20)", "(156,143,176,157)", "no")
                                + label("0x0cbc4f12", "(6,0,36,20)", "\"x1\"", "rightcenter")
                                + set(label("0x0cbc4f14", "(36,0,82,20)", "\"(\xe2\x80\xa6)\"", "leftcenter"), "gutters", "(2,0)")
                                + "   </CHILDREN>" + eol;
    const std::string slower = arrow(turtle, "0x0cbc4f11", "(83,164,93,177)", "{46a006b0,13f15259}",
                                     "\"Slower|One speed slower; from the slowest speed, pause (Control and -)\"");
    const std::string faster = arrow(cheetah, "0x0cbc4f13", "(185,164,195,177)", "{46a006b0,13f15258}",
                                     "\"Faster|One speed faster; from paused, the slowest speed (Control and =)\"");
    std::string out;
    for (int i = 0; i < static_cast<int>(lines.size()); ++i) {
        if (i == pause) out += slower + readout + faster;
        else if (i != turtle && i != llama && i != cheetah) out += lines[std::size_t(i)];
    }
    text = out;
    return true;
}

// Subscribes to the two commands, to the simulator's speed, pause and day messages (the readout) and to the city's "init
// done" message, where the keys join the city view's accelerator when the mod is on (a key already bound keeps its
// binding). Call once the message server exists.
void InstallCheetahSpeed();

}  // namespace native
