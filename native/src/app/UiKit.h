// The port's own interface pictures: a few drawing functions (rounded shapes, ellipses, lines, soft shadows, line symbols), one
// colour table and one short recipe per picture. Shapes are filled by FreeType's smooth rasterizer in floating point colour, so
// edges are smooth and gradients even at every scale. Nothing here knows windows, and nothing is taken from the game's pictures.
#pragma once
#include <cstdint>
#include <vector>

#include "gz/Buffer.h"
#include "gz/FinePicture.h"

namespace native::uikit {

struct Colour { float r = 0, g = 0, b = 0, a = 1; };
constexpr Colour Rgb(std::uint32_t rgb, float a = 1.0f) {
    return {float(rgb >> 16 & 255) / 255.0f, float(rgb >> 8 & 255) / 255.0f, float(rgb & 255) / 255.0f, a};
}

// An outline in the picture's own pixels.
class Path {
public:
    Path& Move(float x, float y);
    Path& Line(float x, float y);
    Path& Cubic(float x1, float y1, float x2, float y2, float x, float y);
    Path& Close();
    Path& Ellipse(float cx, float cy, float rx, float ry);
    Path& Box(float l, float t, float r, float b, float radius);
    Path& Arc(float cx, float cy, float r, float from, float to);   // degrees, clockwise; a line leads to it from an open outline
    // A symbol on a 24 x 24 grid, put into the square of `size` around (cx, cy): "M x y", "L x y", "C x1 y1 x2 y2 x y",
    // "A cx cy r from to", "O cx cy r" (a disc) and "Z".
    static Path Symbol(const char* text, float cx, float cy, float size);
    Path Moved(float dx, float dy) const;

private:
    friend class Canvas;
    struct Point { float x, y; bool on; };
    struct Contour { std::vector<Point> points; bool closed = false; };
    std::vector<Contour> contours_;
};

class Canvas {
public:
    explicit Canvas(const gz::cFineView& view);
    void Fill(const Path& path, Colour c) { Fill(path, c, c, 0, 1); }
    void Fill(const Path& path, Colour top, Colour bottom, float y0, float y1);   // an even gradient from y0 to y1
    void Line(const Path& path, float width, Colour c);                          // round ends and joins, on both sides of the outline
    void Shadow(const Path& path, float blur, Colour c);
    void Clip(const Path& path);                                                 // keeps what is inside of all drawn so far
    void Fade(float from, float to, float y0, float y1);                         // all drawn so far, its share going from y0 to y1
    // `plain` is the same picture at its own size: each of our pixels goes by the one of `plain` that its centre is in, left out
    // where that is, and elsewhere drawn, if with the least share.
    void Snap(const Canvas& plain);
    // Straight ARGB; `clear` where nothing was drawn.
    void Write(std::uint32_t* pixels, std::uint32_t strideBytes, std::uint32_t clear) const;

private:
    std::vector<std::uint8_t> Cover(const Path& path, int pad, float lineWidth) const;   // the outline's share of each pixel, 0..255
    template <class Share> void Blend(Share share, Colour top, Colour bottom, float y0, float y1);
    gz::cFineView view_;
    std::vector<Colour> pixels_;   // premultiplied
};

struct Recipe {
    std::uint32_t group, instance;
    int cellWidth, cellHeight, columns, rows;   // the old picture's size, and its states next to and under each other
    bool clickThrough;                          // what is left out lets a click through (magenta, as in the game's pictures)
    void (*draw)(Canvas& canvas, int column, int row);   // one cell, with its corner at (0, 0)
    // For a picture whose left-out parts decide where a click lands: a click asks one of the screen's pixels in a pixel of the
    // game's, so all of them answer alike, as at scale 1 (Canvas::Snap). The least share does not show where the picture blends.
    bool wholePixels = false;
};

// The recipe as a picture: a plain buffer of the old size that the draw context asks for finer pixels. One counted reference.
cGZBuffer* MakePicture(const Recipe& recipe);

// The row `row` of a recipe's picture, all the way down a picture of the same size, still drawn at the screen's pixels; null for
// any other picture. One counted reference.
cGZBuffer* MakeRowPicture(cGZBuffer& picture, int row);

}  // namespace native::uikit
