// cSC4PickSimWinProc / cSC4MySimPool (i386 0x00281d1c.. / 0x0054e108..): the "add a sim" dialog's sorting and the imported
// sims list (MySims.dat).
#include <SDL.h>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "gz/cGZMessageServer2.h"
#include "rz/cRZFile.h"
#include "rz/cRZMessage2Standard.h"

#include "sc4/PickSimWinProc.h"

namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
using namespace sc4;

tMySimTemplate Sim(const char* name, bool male, std::uint8_t zodiac) {
    tMySimTemplate t;
    t.name = cRZString(name);
    t.male = male;
    t.zodiac = zodiac;
    t.bitmapId = 1;
    return t;
}
std::vector<std::uint8_t> Bytes(std::initializer_list<std::vector<std::uint8_t>> parts) {
    std::vector<std::uint8_t> out;
    for (const auto& part : parts) out.insert(out.end(), part.begin(), part.end());
    return out;
}
std::vector<std::uint8_t> Str(const char* s) {
    std::vector<std::uint8_t> out{static_cast<std::uint8_t>(std::strlen(s))};
    out.insert(out.end(), s, s + std::strlen(s));
    return out;
}
// The Sims import (Windows 0x0043bc40): a temp The Sims folder with UserData/Export/family.pub (an encoded .ini) and a host that
// names it and accepts every face but the second member's.
struct ImportHost final : IMySimPoolHost {
    std::string sims, mySim;
    std::vector<std::string> faces;
    void MySimDirectory(cIGZString& out) override { out.AssignFromCString(mySim.c_str()); }
    bool LoadExemplarString(cIGZString&, cISCPropertyHolder*, std::uint32_t) override { return false; }
    bool TheSimsRegistryPath(const char* value, std::string& out) override {
        if (std::strcmp(value, "SIMS_DATA") != 0) return false;
        out = sims;
        return true;
    }
    bool MakeImportFace(const std::string& jpg, const std::string& bmp) override {
        faces.push_back(jpg + " -> " + bmp);
        return jpg.find("family2_face") == std::string::npos;
    }
};
void WritePub(const std::string& path, const std::string& text) {
    std::vector<std::uint8_t> encoded;
    std::uint8_t previous = 0xbf;
    for (unsigned char c : text) {   // decoded = previous encoded byte ^ encoded byte
        const std::uint8_t e = static_cast<std::uint8_t>(previous ^ c);
        encoded.push_back(e);
        previous = e;
    }
    for (int i = 0; i < 4; ++i) encoded.push_back(0);   // the last four bytes are not part of the text
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(encoded.data()), std::streamsize(encoded.size()));
}
}  // namespace

int main() {
    {
        char pattern[] = "/tmp/mysimimport_XXXXXX";
        const std::string root = mkdtemp(pattern);
        ImportHost host;
        host.sims = root + "/TheSims";
        host.mySim = root + "/MySim/";
        std::filesystem::create_directories(host.sims + "/UserData/Export");
        std::filesystem::create_directories(host.sims + "/UserData3/Export");   // UserData2 is missing: the next one is still read
        WritePub(host.sims + "/UserData/Export/family.pub",
                 "[FamilyDescription]\nWebPages=Goth/\n[FamilyInfo]\nsims_family_name=Goth\nsims_family_nummembers=3\n"
                 "sims_familymember1_name=Bella\nsims_familymember1_gender=Female\nsims_familymember1_zodiac=Leo\n"
                 "sims_familymember1_guid=26\n"
                 "sims_familymember2_name=Mortimer\nsims_familymember2_gender=Male\nsims_familymember2_zodiac=Aries\n"
                 "sims_familymember2_guid=27\n"
                 "sims_familymember3_name=Cassandra\nsims_familymember3_gender=Female\nsims_familymember3_zodiac=Libra\n");
        WritePub(host.sims + "/UserData3/Export/other.pub",
                 "[FamilyDescription]\nWebPages=Pleasant\n[FamilyInfo]\nsims_family_name=Pleasant\nsims_family_nummembers=1\n"
                 "sims_familymember1_name=Daniel\nsims_familymember1_gender=Male\nsims_familymember1_zodiac=Virgo\n"
                 "sims_familymember1_guid=255\n");
        SetMySimPoolHost(&host);
        cSC4MySimPool pool;
        std::uint32_t count = 0;
        CHECK(pool.Import(count));
        CHECK(count == 2);   // Mortimer's face fails, Cassandra has no guid
        CHECK(!std::filesystem::exists(host.sims + "/UserData/Export/family.ini"));   // the decoded file goes again
        CHECK(!host.faces.empty() && host.faces[0] == host.sims + "/UserData/Web Pages/Goth/FamilyGFX/family1_face.jpg -> " +
                                                       host.mySim + "Bella_1a.bmp");
        std::ifstream in(host.mySim + "MySims.dat", std::ios::binary);
        std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::vector<tMySimTemplate> out;
        cSC4MySimPool::ReadImports(bytes, out);
        CHECK(out.size() == 2);
        if (out.size() == 2) {
            CHECK(std::string(out[0].name.ToChar()) == "Bella Goth" && std::string(out[0].bitmapFile.ToChar()) == "Bella_1a.bmp");
            CHECK(std::string(out[1].name.ToChar()) == "Daniel Pleasant" && std::string(out[1].bitmapFile.ToChar()) == "Daniel_ff.bmp");
        }
        // control: no registry value, no import
        ImportHost none;
        none.mySim = host.mySim;
        SetMySimPoolHost(&none);
        cSC4MySimPool empty;
        CHECK(!empty.Import(count) && count == 0);
        SetMySimPoolHost(nullptr);
        std::filesystem::remove_all(root);
    }
    // MySims.dat: magic, then name / male / sign / bitmap file (".bmp" appended)
    {
        const std::vector<std::uint8_t> magic{0xaa, 0xe4, 0x32, 0x4a};
        std::vector<tMySimTemplate> out;
        cSC4MySimPool::ReadImports(Bytes({magic, Str("Bella"), {0}, {7}, Str("bella01"), Str("Mortimer"), {1}, {2}, Str("mort")}), out);
        CHECK(out.size() == 2);
        if (out.size() == 2) {
            CHECK(std::string(out[0].name.ToChar()) == "Bella" && !out[0].male && out[0].zodiac == 7);
            CHECK(std::string(out[0].bitmapFile.ToChar()) == "bella01.bmp" && out[0].bitmapId == 0);
            CHECK(std::string(out[1].name.ToChar()) == "Mortimer" && out[1].male && out[1].zodiac == 2);
        }
        // a cut-off record is dropped; a wrong magic reads nothing (control)
        out.clear();
        cSC4MySimPool::ReadImports(Bytes({magic, Str("Bella"), {0}}), out);
        CHECK(out.empty());
        cSC4MySimPool::ReadImports(Bytes({{1, 2, 3, 4}, Str("Bella"), {0}, {7}, Str("b")}), out);
        CHECK(out.empty());
    }

    // sorting (no dialog: only the row order changes)
    auto* dialog = new cSC4PickSimWinProc(2);
    dialog->AddRef();
    dialog->SetTemplatesForTest({Sim("Carol", false, 5), Sim("alice", true, 0), Sim("Bob", true, 5), Sim("dave", false, 11)});
    CHECK(dialog->Count() == 4 && dialog->Order() == (std::vector<std::uint32_t>{0, 1, 2, 3}));
    dialog->SortByName(true);    // case-insensitive
    CHECK(dialog->Order() == (std::vector<std::uint32_t>{1, 2, 0, 3}));
    dialog->SortByName(false);
    CHECK(dialog->Order() == (std::vector<std::uint32_t>{3, 0, 2, 1}));
    dialog->SortBySign(true);    // by sign, list order inside a sign
    CHECK(dialog->Order() == (std::vector<std::uint32_t>{1, 0, 2, 3}));
    dialog->SortBySign(false);   // 11..0, each sign from the end of the list
    CHECK(dialog->Order() == (std::vector<std::uint32_t>{3, 2, 0, 1}));
    dialog->SortByGender(true);  // the other sex than "male" first
    CHECK(dialog->Order() == (std::vector<std::uint32_t>{0, 3, 1, 2}));
    dialog->SortByGender(false);
    CHECK(dialog->Order() == (std::vector<std::uint32_t>{1, 2, 0, 3}));
    // its tick posts itself again for as long as the dialog is there, and not after it
    struct Host final : IPickSimHost {
        cGZMessageServer2* server = new cGZMessageServer2;
        cIGZWinMgr* WindowManager() override { return nullptr; }
        gz::cIGZWinGen* CreateDialog(const cGZPersistResourceKey&, std::uint32_t) override { return nullptr; }
        cIGZMessageServer2* MessageServer() override { return server; }
        void MySimDirectory(cIGZString&) override {}
        void RestoreWindowLocation(cIGZWin*) override {}
        void SaveWindowLocation(cIGZWin*) override {}
        void MoveIn(cRZString&, bool, std::uint8_t, cRZString&, std::uint32_t, cRZString&, std::uint8_t) override {}
    } host;
    host.server->AddRef();
    SetPickSimHost(&host);
    const auto references = [&] { dialog->AddRef(); return dialog->Release(); };
    cRZMessage2Standard tick;
    tick.SetType(cSC4PickSimWinProc::kTickMessage);
    dialog->DoMessage(&tick);
    host.server->OnTick(0);
    CHECK(references() == 2);
    dialog->Shutdown();
    CHECK(references() == 1);
    host.server->OnTick(0);
    CHECK(references() == 1);
    SetPickSimHost(nullptr);
    dialog->Release();
    host.server->Release();

    std::printf(failures ? "FAILED (%d)\n" : "sc4_picksim ok\n", failures);
    return failures ? 1 : 0;
}
