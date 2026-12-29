// The text of a UI script ("Legacy" format, one control a line), for the windows of our own that are made from the lines of shipped ones
// (app/NativeMods.cpp, app/NativeSearch.cpp).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

namespace native::uiscript {

inline std::vector<std::string> Lines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) lines.push_back(line);
    return lines;
}

inline std::string Join(const std::vector<std::string>& lines) {
    std::string out;
    for (const std::string& l : lines) out += l + "\n";
    return out;
}

// Sets `key=value` in a script line (replacing the old value, or adding it before the closing '>').
// A UI script attribute value in double quotes: the script has no escape, so a double quote inside the text (it would end
// the value and break the whole window's script) is written as a single one.
inline std::string Quoted(std::string text) {
    std::replace(text.begin(), text.end(), '"', '\'');
    return "\"" + text + "\"";
}

inline std::string SetKey(std::string line, const std::string& key, const std::string& value) {
    const std::string tag = " " + key + "=";
    const auto at = line.find(tag);
    if (at == std::string::npos) {
        const auto close = line.rfind('>');
        return line.substr(0, close) + tag + value + line.substr(close);
    }
    auto end = at + tag.size();
    if (end < line.size() && line[end] == '"') end = line.find('"', end + 1) + 1;
    else if (end < line.size() && (line[end] == '(' || line[end] == '{')) end = line.find(line[end] == '(' ? ')' : '}', end) + 1;
    else end = line.find_first_of(" >", end);
    return line.substr(0, at) + tag + value + line.substr(end);
}

inline std::string DropKey(std::string line, const std::string& key) {
    const std::string tag = " " + key + "=";
    const auto at = line.find(tag);
    if (at == std::string::npos) return line;
    auto end = at + tag.size();
    if (line[end] == '{') end = line.find('}', end) + 1;
    else if (line[end] == '"') end = line.find('"', end + 1) + 1;
    else end = line.find_first_of(" >", end);
    return line.substr(0, at) + line.substr(end);
}

inline std::string Area(int l, int t, int r, int b) {
    return "(" + std::to_string(l) + "," + std::to_string(t) + "," + std::to_string(r) + "," + std::to_string(b) + ")";
}

inline std::string Hex(std::uint32_t v) {
    char text[16];
    std::snprintf(text, sizeof text, "0x%08x", v);
    return text;
}

// Our captions in the shipped interface fonts: their style tables scale the advance by 0.99, which the font code answers by
// drawing the space a pixel narrower than the face's own (Windows 0x008991a0), so a word break is barely wider than the
// gap between letters. Two spaces per break give our labels a readable gap in the same font.
inline std::string Spaced(const std::string& text) {
    std::string out;
    for (char c : text) {
        out += c;
        if (c == ' ') out += ' ';
    }
    return out;
}

inline int FindLine(const std::vector<std::string>& lines, const std::string& needle) {
    for (std::size_t i = 0; i < lines.size(); ++i)
        if (lines[i].find(needle) != std::string::npos) return static_cast<int>(i);
    return -1;
}

// The line with `needle`, without its end; empty: none. A window of ours takes its controls from such model lines.
inline std::string Model(const std::vector<std::string>& lines, const std::string& needle) {
    const int at = FindLine(lines, needle);
    return at < 0 ? std::string() : lines[at].substr(0, lines[at].find_last_not_of('\r') + 1);
}

// A control: a model line with our id and place, and whether it takes the mouse or leaves it to what it is in.
inline std::string Control(const std::string& line, std::uint32_t id, int l, int t, int r, int b, bool mouse) {
    const std::string placed = DropKey(SetKey(SetKey(line, "id", Hex(id)), "area", Area(l, t, r, b)), "captionres");
    return SetKey(placed, "winflag_ignoremouse", mouse ? "no" : "yes");
}

// A panel apart from what is in it: the frame and title lines of the Select A Bridge chooser, `w` by `h`, with its children to follow.
// Empty: the chooser is not as shipped.
inline std::vector<std::string> PanelLines(const std::vector<std::string>& chooser, std::uint32_t id, const std::string& title, int w, int h) {
    const int root = FindLine(chooser, "id=0x0c525b9e"), caption = FindLine(chooser, "caption=\"Select A Bridge\"");
    if (root < 0 || caption < 0) return {};
    return {SetKey(SetKey(chooser[root], "id", Hex(id)), "area", Area(0, 0, w, h)), "<CHILDREN>",
            DropKey(SetKey(chooser[caption], "caption", Quoted(title)), "captionres")};
}

}  // namespace native::uiscript
