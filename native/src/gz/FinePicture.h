// A picture that is drawn, not stored (port). It answers the size it always had, so no window, click or script notices; where the
// draw context shows it at more pixels than the game's resolution (cGZDrawContext::FilteredBlt) it is asked for exactly the pixels
// of that place, instead of a resampled copy of its own. The buffer it comes with holds the same picture at its plain size.
#pragma once
#include <cstdint>

namespace gz {

struct cFineView {
    int width = 0, height = 0;            // the pixels wanted
    double left = 0, top = 0;             // where their top left corner is in the picture, in the picture's own pixels
    double stepX = 1, stepY = 1;          // how much of the picture one pixel covers
};

class IFinePicture {
public:
    virtual ~IFinePicture() = default;
    // ARGB8888, straight alpha; a pixel the picture leaves out is its buffer's colour key.
    virtual void Paint(const cFineView& view, std::uint32_t* pixels, std::uint32_t strideBytes) const = 0;
};

}  // namespace gz
