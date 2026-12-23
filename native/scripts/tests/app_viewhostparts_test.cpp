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
    virtual void FormatNumber(std::int64_t value, cIGZString& out) = 0;
    virtual void MakeMoneyString(std::int64_t value, cIGZString& out) = 0;
};
// what the game installs at boot (NativeBudgetUi.cpp): the utility of the game's language
struct Formatter final : sc4::ILanguageFormatter {
    void FormatMoney(std::int64_t value, cIGZString& out, const cRZString& symbol) override { g_languages->GetLanguageUtility(0)->MakeMoneyString(value, out, &symbol); }
    void FormatMoney(double, cIGZString&, const cIGZString&, const cRZString&) override {}
    void FormatNumber(std::int64_t, cRZString&) override {}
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

    // the population, the treasury and the cost at the cursor: English, then German
    Formatter formatter;
    sc4::SetLanguageFormatter(&formatter);
    host.FormatNumber(1234567, text);
    CHECK(shows("1,234,567"));
    host.MakeMoneyString(-1290385, text);
    CHECK(shows("-\xc2\xa7" "1,290,385"));
    CHECK(g_languages->SetCurrentLanguage(4));
    host.FormatNumber(1234567, text);
    CHECK(shows("1.234.567"));
    host.MakeMoneyString(1290385, text);
    CHECK(std::strstr(text.ToChar(), "1.290.385") && std::strstr(text.ToChar(), "\xc2\xa7"));
    CHECK(g_languages->SetCurrentLanguage(1));

    g_languages->Release();
    std::printf(failures ? "FAILED\n" : "app_viewhostparts ok\n");
    return failures ? 1 : 0;
}
