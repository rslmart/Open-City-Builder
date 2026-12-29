#include "app/UiKit.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <type_traits>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_STROKER_H

namespace native::uikit {

// ---- outlines -------------------------------------------------------------------------------------------------------
Path& Path::Move(float x, float y) {
    contours_.push_back({{{x, y, true}}, false});
    return *this;
}
Path& Path::Line(float x, float y) {
    if (contours_.empty() || contours_.back().closed) return Move(x, y);
    contours_.back().points.push_back({x, y, true});
    return *this;
}
Path& Path::Cubic(float x1, float y1, float x2, float y2, float x, float y) {
    if (contours_.empty()) return *this;
    contours_.back().points.insert(contours_.back().points.end(), {{x1, y1, false}, {x2, y2, false}, {x, y, true}});
    return *this;
}
Path& Path::Close() {
    if (contours_.empty()) return *this;
    Contour& c = contours_.back();
    c.closed = true;
    const Point first = c.points.front(), last = c.points.back();   // the end on the start would be a corner of its own
    if (c.points.size() > 1 && last.on && std::fabs(first.x - last.x) < 1e-3f && std::fabs(first.y - last.y) < 1e-3f) c.points.pop_back();
    return *this;
}
Path& Path::Ellipse(float cx, float cy, float rx, float ry) {
    constexpr float k = 0.5522848f;   // a quarter of a circle as one curve
    return Move(cx + rx, cy).Cubic(cx + rx, cy + k * ry, cx + k * rx, cy + ry, cx, cy + ry).Cubic(cx - k * rx, cy + ry, cx - rx, cy + k * ry, cx - rx, cy)
        .Cubic(cx - rx, cy - k * ry, cx - k * rx, cy - ry, cx, cy - ry).Cubic(cx + k * rx, cy - ry, cx + rx, cy - k * ry, cx + rx, cy).Close();
}
Path& Path::Box(float l, float t, float r, float b, float radius) {
    const float c = radius * (1.0f - 0.5522848f);
    return Move(l + radius, t).Line(r - radius, t).Cubic(r - c, t, r, t + c, r, t + radius).Line(r, b - radius).Cubic(r, b - c, r - c, b, r - radius, b)
        .Line(l + radius, b).Cubic(l + c, b, l, b - c, l, b - radius).Line(l, t + radius).Cubic(l, t + c, l + c, t, l + radius, t).Close();
}
Path& Path::Arc(float cx, float cy, float r, float from, float to) {
    const int parts = std::max(1, int(std::ceil(std::fabs(to - from) / 90.0f)));
    const float step = (to - from) / float(parts) * 3.14159265f / 180.0f, k = 4.0f / 3.0f * std::tan(step / 4.0f) * r;
    float a = from * 3.14159265f / 180.0f, x = cx + r * std::cos(a), y = cy + r * std::sin(a);
    if (contours_.empty() || contours_.back().closed) Move(x, y);
    else if (const Point& p = contours_.back().points.back(); std::hypot(p.x - x, p.y - y) > 0.01f * r) Line(x, y);
    for (int i = 0; i < parts; ++i, a += step) {
        const float ex = cx + r * std::cos(a + step), ey = cy + r * std::sin(a + step);
        Cubic(x - k * std::sin(a), y + k * std::cos(a), ex + k * std::sin(a + step), ey - k * std::cos(a + step), ex, ey);
        x = ex;
        y = ey;
    }
    return *this;
}
Path Path::Symbol(const char* text, float cx, float cy, float size) {
    Path path;
    const float s = size / 24.0f, x0 = cx - size / 2.0f, y0 = cy - size / 2.0f;
    while (*text) {
        const char op = *text++;
        if (op == ' ') continue;
        float v[6] = {};
        const int count = op == 'C' ? 6 : op == 'A' ? 5 : op == 'O' ? 3 : op == 'Z' ? 0 : 2;
        for (int i = 0; i < count; ++i) {
            char* end = nullptr;
            v[i] = std::strtof(text, &end);
            text = end;
        }
        const auto X = [&](int i) { return x0 + v[i] * s; };
        const auto Y = [&](int i) { return y0 + v[i] * s; };
        switch (op) {
            case 'M': path.Move(X(0), Y(1)); break;
            case 'L': path.Line(X(0), Y(1)); break;
            case 'C': path.Cubic(X(0), Y(1), X(2), Y(3), X(4), Y(5)); break;
            case 'A': path.Arc(X(0), Y(1), v[2] * s, v[3], v[4]); break;
            case 'O': path.Ellipse(X(0), Y(1), v[2] * s, v[2] * s); break;
            default: path.Close(); break;
        }
    }
    return path;
}
Path Path::Moved(float dx, float dy) const {
    Path moved = *this;
    for (Contour& c : moved.contours_)
        for (Point& p : c.points) { p.x += dx; p.y += dy; }
    return moved;
}

// ---- the canvas -----------------------------------------------------------------------------------------------------
namespace {
// FreeType's outline with room of its own; the types of its lists differ between FreeType's versions.
struct Outline {
    std::vector<FT_Vector> points;
    std::vector<std::remove_pointer_t<decltype(FT_Outline::tags)>> tags;
    std::vector<std::remove_pointer_t<decltype(FT_Outline::contours)>> ends;
    FT_Outline View() {
        FT_Outline o{};
        o.n_points = static_cast<decltype(o.n_points)>(points.size());
        o.n_contours = static_cast<decltype(o.n_contours)>(ends.size());
        o.points = points.data();
        o.tags = tags.data();
        o.contours = ends.data();
        return o;
    }
};
// FreeType's rasterizer works in memory of its library: one call at a time.
std::mutex g_libraryLock;
FT_Library Library() {
    static FT_Library library = [] { FT_Library made = nullptr; FT_Init_FreeType(&made); return made; }();
    return library;
}
}  // namespace

Canvas::Canvas(const gz::cFineView& view) : view_(view), pixels_(std::size_t(view.width) * std::size_t(view.height), Colour{0, 0, 0, 0}) {}

std::vector<std::uint8_t> Canvas::Cover(const Path& path, int pad, float lineWidth) const {
    const int w = view_.width + 2 * pad, h = view_.height + 2 * pad;
    std::vector<std::uint8_t> cover(std::size_t(w) * std::size_t(h));
    Outline all;
    const auto add = [](Outline& to, const Path::Contour& c, const gz::cFineView& view, int margin) {
        for (const Path::Point& p : c.points) {
            to.points.push_back({static_cast<FT_Pos>(std::lround(((double(p.x) - view.left) / view.stepX + margin) * 64.0)),
                                 static_cast<FT_Pos>(std::lround(((double(p.y) - view.top) / view.stepY + margin) * 64.0))});
            to.tags.push_back(p.on ? FT_CURVE_TAG_ON : FT_CURVE_TAG_CUBIC);
        }
        to.ends.push_back(static_cast<decltype(to.ends)::value_type>(to.points.size() - 1));
    };
    const std::lock_guard guard(g_libraryLock);
    if (!Library()) return cover;
    if (lineWidth <= 0) {
        for (const Path::Contour& c : path.contours_) add(all, c, view_, pad);
    } else {
        FT_Stroker stroker = nullptr;
        if (FT_Stroker_New(Library(), &stroker) != 0) return cover;
        FT_Stroker_Set(stroker, static_cast<FT_Fixed>(std::lround(double(lineWidth) * 32.0 / std::sqrt(view_.stepX * view_.stepY))),
                       FT_STROKER_LINECAP_ROUND, FT_STROKER_LINEJOIN_ROUND, 0);
        for (const Path::Contour& c : path.contours_) {
            Outline one;
            add(one, c, view_, pad);
            FT_Outline source = one.View();
            FT_UInt points = 0, contours = 0;
            if (FT_Stroker_ParseOutline(stroker, &source, !c.closed) != 0 || FT_Stroker_GetCounts(stroker, &points, &contours) != 0) continue;
            Outline line;
            line.points.resize(points);
            line.tags.resize(points);
            line.ends.resize(contours);
            FT_Outline target = line.View();
            target.n_points = 0;   // Export adds to what is there
            target.n_contours = 0;
            FT_Stroker_Export(stroker, &target);
            const auto before = all.points.size();
            all.points.insert(all.points.end(), line.points.begin(), line.points.end());
            all.tags.insert(all.tags.end(), line.tags.begin(), line.tags.end());
            for (const auto end : line.ends) all.ends.push_back(static_cast<decltype(all.ends)::value_type>(before + std::size_t(end)));
        }
        FT_Stroker_Done(stroker);
    }
    if (all.points.empty()) return cover;
    FT_Outline outline = all.View();
    FT_Bitmap bitmap{};
    bitmap.width = static_cast<unsigned>(w);
    bitmap.rows = static_cast<unsigned>(h);
    bitmap.pitch = -w;   // our rows go down with y
    bitmap.buffer = cover.data();
    bitmap.num_grays = 256;
    bitmap.pixel_mode = FT_PIXEL_MODE_GRAY;
    FT_Outline_Get_Bitmap(Library(), &outline, &bitmap);
    return cover;
}

template <class Share>
void Canvas::Blend(Share share, Colour top, Colour bottom, float y0, float y1) {
    for (int row = 0; row < view_.height; ++row) {
        const float y = float(view_.top + (row + 0.5) * view_.stepY);
        const float t = std::clamp((y - y0) / (y1 - y0), 0.0f, 1.0f), s = 1.0f - t;
        const Colour c{top.r * s + bottom.r * t, top.g * s + bottom.g * t, top.b * s + bottom.b * t, top.a * s + bottom.a * t};
        for (int col = 0; col < view_.width; ++col) {
            const float a = share(col, row) * c.a;
            if (a <= 0) continue;
            Colour& p = pixels_[std::size_t(row) * std::size_t(view_.width) + std::size_t(col)];
            const float rest = 1.0f - a;
            p = {c.r * a + p.r * rest, c.g * a + p.g * rest, c.b * a + p.b * rest, a + p.a * rest};
        }
    }
}
void Canvas::Fill(const Path& path, Colour top, Colour bottom, float y0, float y1) {
    const std::vector<std::uint8_t> cover = Cover(path, 0, 0);
    Blend([&](int x, int y) { return float(cover[std::size_t(y) * std::size_t(view_.width) + std::size_t(x)]) / 255.0f; }, top, bottom, y0, y1);
}
void Canvas::Line(const Path& path, float width, Colour c) {
    const std::vector<std::uint8_t> cover = Cover(path, 0, width);
    Blend([&](int x, int y) { return float(cover[std::size_t(y) * std::size_t(view_.width) + std::size_t(x)]) / 255.0f; }, c, c, 0, 1);
}
void Canvas::Shadow(const Path& path, float blur, Colour c) {
    const double sigma = std::max(0.1, double(blur) / 2.0 / std::sqrt(view_.stepX * view_.stepY));
    const int reach = int(std::ceil(sigma * 3.0)), w = view_.width + 2 * reach, h = view_.height + 2 * reach;
    const std::vector<std::uint8_t> cover = Cover(path, reach, 0);
    std::vector<float> weights(std::size_t(reach) + 1), rows(std::size_t(w) * std::size_t(h)), soft(std::size_t(view_.width) * std::size_t(view_.height));
    float sum = 0;
    for (int i = 0; i <= reach; ++i) sum += (i ? 2.0f : 1.0f) * (weights[std::size_t(i)] = float(std::exp(-double(i * i) / (2.0 * sigma * sigma))));
    for (float& v : weights) v /= sum;
    for (int y = 0; y < h; ++y)
        for (int x = reach; x < w - reach; ++x)
            for (int i = -reach; i <= reach; ++i)
                rows[std::size_t(y * w + x)] += float(cover[std::size_t(y * w + x + i)]) / 255.0f * weights[std::size_t(std::abs(i))];
    for (int y = 0; y < view_.height; ++y)
        for (int x = 0; x < view_.width; ++x)
            for (int i = -reach; i <= reach; ++i)
                soft[std::size_t(y * view_.width + x)] += rows[std::size_t((y + reach + i) * w + x + reach)] * weights[std::size_t(std::abs(i))];
    Blend([&](int x, int y) { return soft[std::size_t(y * view_.width + x)]; }, c, c, 0, 1);
}
void Canvas::Clip(const Path& path) {
    const std::vector<std::uint8_t> cover = Cover(path, 0, 0);
    for (std::size_t i = 0; i < pixels_.size(); ++i) {
        const float s = float(cover[i]) / 255.0f;
        pixels_[i] = {pixels_[i].r * s, pixels_[i].g * s, pixels_[i].b * s, pixels_[i].a * s};
    }
}
void Canvas::Fade(float from, float to, float y0, float y1) {
    for (std::size_t i = 0; i < pixels_.size(); ++i) {
        const float y = float(view_.top + (double(i / std::size_t(view_.width)) + 0.5) * view_.stepY);
        const float s = from + (to - from) * std::clamp((y - y0) / (y1 - y0), 0.0f, 1.0f);
        pixels_[i] = {pixels_[i].r * s, pixels_[i].g * s, pixels_[i].b * s, pixels_[i].a * s};
    }
}
void Canvas::Snap(const Canvas& plain) {
    const auto in = [](double start, double step, double first, int i) { return static_cast<int>(std::floor(start + (i + 0.5) * step) - first); };
    for (int y = 0; y < view_.height; ++y)
        for (int x = 0; x < view_.width; ++x) {
            Colour& p = pixels_[std::size_t(y) * std::size_t(view_.width) + std::size_t(x)];
            const int px = in(view_.left, view_.stepX, plain.view_.left, x), py = in(view_.top, view_.stepY, plain.view_.top, y);
            if (plain.pixels_[std::size_t(py) * std::size_t(plain.view_.width) + std::size_t(px)].a * 255.0f < 0.5f) p = {0, 0, 0, 0};
            else if (p.a * 255.0f < 0.5f) p = {0, 0, 0, 1.0f / 255.0f};
        }
}
void Canvas::Write(std::uint32_t* pixels, std::uint32_t strideBytes, std::uint32_t clear) const {
    const auto byte = [](float v) { return static_cast<std::uint32_t>(std::clamp(v * 255.0f + 0.5f, 0.0f, 255.0f)); };
    for (int y = 0; y < view_.height; ++y) {
        auto* line = reinterpret_cast<std::uint32_t*>(reinterpret_cast<std::uint8_t*>(pixels) + std::size_t(y) * strideBytes);
        for (int x = 0; x < view_.width; ++x) {
            const Colour& p = pixels_[std::size_t(y) * std::size_t(view_.width) + std::size_t(x)];
            const std::uint32_t a = byte(p.a);
            line[x] = a == 0 ? clear : a << 24 | byte(p.r / p.a) << 16 | byte(p.g / p.a) << 8 | byte(p.b / p.a);
        }
    }
}

// ---- a recipe as a picture -------------------------------------------------------------------------------------------
namespace {
class RecipePicture final : public cGZBuffer, public gz::IFinePicture {
public:
    explicit RecipePicture(const Recipe& recipe) : recipe_(recipe) {}
    void Paint(const gz::cFineView& view, std::uint32_t* pixels, std::uint32_t strideBytes) const override {
        const std::uint32_t clear = recipe_.clickThrough ? 0xffff00ffu : 0u;
        const auto w = double(recipe_.cellWidth), h = double(recipe_.cellHeight);
        for (int row = 0; row < recipe_.rows; ++row)
            for (int column = 0; column < recipe_.columns; ++column) {
                const int l = Pixel(column * w, view.left, view.stepX, view.width), r = Pixel((column + 1) * w, view.left, view.stepX, view.width);
                const int t = Pixel(row * h, view.top, view.stepY, view.height), b = Pixel((row + 1) * h, view.top, view.stepY, view.height);
                if (l >= r || t >= b) continue;
                Canvas cell({r - l, b - t, view.left + l * view.stepX - column * w, view.top + t * view.stepY - row * h, view.stepX, view.stepY});
                recipe_.draw(cell, column, row);
                if (recipe_.wholePixels && (view.stepX != 1 || view.stepY != 1)) {
                    const double x = std::floor(view.left + (l + 0.5) * view.stepX) - column * w, y = std::floor(view.top + (t + 0.5) * view.stepY) - row * h;
                    Canvas plain({static_cast<int>(std::floor(view.left + (r - 0.5) * view.stepX) - column * w - x) + 1,
                                  static_cast<int>(std::floor(view.top + (b - 0.5) * view.stepY) - row * h - y) + 1, x, y, 1, 1});
                    recipe_.draw(plain, column, row);
                    cell.Snap(plain);
                }
                cell.Write(reinterpret_cast<std::uint32_t*>(reinterpret_cast<std::uint8_t*>(pixels) + std::size_t(t) * strideBytes) + l, strideBytes, clear);
            }
    }

private:
    // the first pixel with its centre past `edge`: each pixel belongs to one cell, and no cell draws into the next
    static int Pixel(double edge, double start, double step, int count) { return std::clamp(int(std::ceil((edge - start) / step - 0.5)), 0, count); }
    const Recipe recipe_;
};

class RowPicture final : public cGZBuffer, public gz::IFinePicture {
public:
    RowPicture(cGZBuffer& all, const gz::IFinePicture& fine, int row) : all_(all), fine_(fine), row_(row) { all_.AddRef(); }
    ~RowPicture() override { all_.Release(); }
    void Paint(const gz::cFineView& view, std::uint32_t* pixels, std::uint32_t strideBytes) const override {
        fine_.Paint({view.width, 1, view.left, double(row_), view.stepX, 1}, pixels, strideBytes);   // one line, the row's whole height
        for (int y = 1; y < view.height; ++y)
            std::memcpy(reinterpret_cast<std::uint8_t*>(pixels) + std::size_t(y) * strideBytes, pixels, std::size_t(view.width) * 4);
    }

private:
    cGZBuffer& all_;
    const gz::IFinePicture& fine_;
    const int row_;
};

// Gives a new drawn picture its buffer: the picture at its plain size, keyed as every picture the game's decoder makes.
template <class Picture>
cGZBuffer* Drawn(Picture* picture, int w, int h) {
    picture->AddRef();
    if (!picture->Init(std::uint32_t(w), std::uint32_t(h), cGZBufferColorType{kBufferColorARGB8888, 32})) {
        picture->Release();
        return nullptr;
    }
    picture->SetTransparency(0xffff00ffu);
    if (picture->Lock(cIGZBuffer::kLockWrite)) {
        picture->Paint({w, h, 0, 0, 1, 1}, static_cast<std::uint32_t*>(picture->GetColorSurfaceBits()), picture->GetColorSurfaceStride());
        picture->Unlock(cIGZBuffer::kLockWrite);
    }
    return picture;
}
}  // namespace

cGZBuffer* MakePicture(const Recipe& recipe) {
    return Drawn(new RecipePicture(recipe), recipe.cellWidth * recipe.columns, recipe.cellHeight * recipe.rows);
}

cGZBuffer* MakeRowPicture(cGZBuffer& picture, int row) {
    const auto* fine = dynamic_cast<const gz::IFinePicture*>(&picture);
    return fine ? Drawn(new RowPicture(picture, *fine, row), int(picture.Width()), int(picture.Height())) : nullptr;
}

}  // namespace native::uikit
