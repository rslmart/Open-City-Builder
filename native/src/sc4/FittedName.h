// Port (OCB-P5 N17): the name of an adviser or of a sim's work place in a text, cut to 200 pixels of the windows' font 0x68963c4c. That font is the
// main thread's. The simulation thread, which writes such texts, puts the whole name between two marks instead, and the window that shows the text
// cuts it there. With the mod off, in lockstep and on the main thread a name is cut at once, as in the original.
#pragma once
#include <algorithm>
#include <string>
#include <string_view>
#include <utility>

#include "gz/WinCtrlFactory.h"
#include "gz/WinCtrlMgr.h"
#include "gz/WinFont.h"
#include "platform/ToolEvents.h"
#include "rz/cRZString.h"

namespace sc4 {

inline constexpr char kNameBegins = '\x01', kNameEnds = '\x02';

// RZ::WCM() SystemFont(0x68963c4c), FormatForEllipsis(name, DefaultText(0x5377be31), {0, 0, 200, glyph height}, false); whole without a control manager.
inline void CutName(cIGZString& name) {
    gz::cIGZWinCtrlMgr* controls = gz::WinCtrlMgr();
    gz::IWinFont* font = controls ? controls->SystemFont(0x68963c4c) : nullptr;
    if (!font) return;
    cRZString ellipsis;
    if (const cIGZString* e = controls->DefaultText(0x5377be31)) ellipsis.Copy(*e);
    cRZString fitted(name);
    font->FormatForEllipsis(fitted, ellipsis, cRZRect{0, 0, 200, font->GlyphHeight()}, false);
    name.Copy(fitted);
}

inline void FitName(cIGZString& name) {
    if (platform::CitySimThreadMode() == platform::SimThreadMode::Normal) {
        const std::string whole(name.ToChar(), name.Strlen());
        if (whole.find(kNameBegins) != std::string::npos) return;   // a name that stayed as it was
        if (platform::OnSimThread()) return name.Copy(cRZString((kNameBegins + whole + kNameEnds).c_str()));
    }
    CutName(name);
}

// The main thread, before a window shows `text`: cuts the marked names. html: the text's tokens were escaped (cSCStringDetokenizer::MakeHTMLClean)
// after the name was put in; the name is cut as it was before that.
template <class Text>
Text& CutMarkedNames(Text& text, bool html = true) {
    static constexpr std::pair<std::string_view, char> kEscapes[] = {{"&quot;", '"'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&amp;", '&'}};
    std::string all(text.ToChar(), text.Strlen());
    std::size_t begin = all.find(kNameBegins);
    if (begin == std::string::npos) return text;
    for (std::size_t end; begin != std::string::npos && (end = all.find(kNameEnds, begin)) != std::string::npos; begin = all.find(kNameBegins, begin)) {
        std::string name = all.substr(begin + 1, end - begin - 1);
        if (html)
            for (const auto& [escape, c] : kEscapes)   // & last: "&amp;lt;" was "&lt;"
                for (std::size_t at = 0; (at = name.find(escape, at)) != std::string::npos; ++at) name.replace(at, escape.size(), 1, c);
        cRZString cut(name.c_str());
        CutName(cut);
        name.clear();
        for (const char c : std::string_view(cut.ToChar(), cut.Strlen())) {
            const auto* escape = html ? std::find_if(std::begin(kEscapes), std::end(kEscapes), [c](const auto& e) { return e.second == c; }) : std::end(kEscapes);
            if (escape == std::end(kEscapes)) name += c; else name += escape->first;
        }
        all.replace(begin, end - begin + 1, name);
        begin += name.size();
    }
    text.AssignFromChars(all.data(), static_cast<std::uint32_t>(all.size()));
    return text;
}

}  // namespace sc4
