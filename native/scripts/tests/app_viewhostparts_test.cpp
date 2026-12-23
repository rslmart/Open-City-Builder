// The parts of the city view's native host that need no city (app/NativeViewHostParts.h): the toolbar's texts follow the
// game's language.
#include <cstdio>
#include <cstring>

#include "app/NativeViewHostParts.h"
#include "rz/cRZString.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
cRZLanguageManager* g_languages = nullptr;

// the slots of IView3DWinHost the parts fill
struct Seam {
    virtual ~Seam() = default;
    virtual void FormatDate(int day, int month, int year, cIGZString& out) = 0;
};
}  // namespace
cIGZLanguageManager* RZ::LM() { return g_languages; }

int main() {
    g_languages = new cRZLanguageManager;
    g_languages->AddRef();
    CHECK(g_languages->SetCurrentLanguage(1));
    native::ViewTextHost<Seam> host;
    cRZString text;
    auto shows = [&](const char* expected) { return std::strcmp(text.ToChar(), expected) == 0; };

    // the date of a new city: day 1, month 1, year 0 (German puts the day first, with dots)
    host.FormatDate(1, 1, 0, text);
    CHECK(shows("1/1/00"));
    host.FormatDate(25, 3, 7, text);
    CHECK(shows("3/25/07"));
    CHECK(g_languages->SetCurrentLanguage(4));
    host.FormatDate(1, 1, 0, text);
    CHECK(shows("1.1.00"));
    CHECK(g_languages->SetCurrentLanguage(1));

    g_languages->Release();
    std::printf(failures ? "FAILED\n" : "app_viewhostparts ok\n");
    return failures ? 1 : 0;
}
