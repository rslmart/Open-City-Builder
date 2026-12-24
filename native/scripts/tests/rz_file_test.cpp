#include <algorithm>
#include <cassert>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <unistd.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "rz/cRZFile.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main() {
    char tmpl[] = "/tmp/rzfile_testXXXXXX";
    char* dir = mkdtemp(tmpl);
    std::string base = std::string(dir) + "/a.bin";

    // Splitpath / helpers
    {
        char d[1], di[256], n[256], e[256];
        Splitpath("/x/y/file.tar.gz", d, di, n, e);
        CHECK(!strcmp(di, "/x/y/") && !strcmp(n, "file.tar") && !strcmp(e, ".gz"));
        Splitpath("noext", d, di, n, e);
        CHECK(!*di && !strcmp(n, "noext") && !*e);
        Splitpath("/a.d/b", d, di, n, e);  // dot inside a directory is not an extension
        CHECK(!strcmp(n, "b") && !*e);
        cRZString p("a\\b\\c.txt"), q("a\\b\\c.txt");
        SC4AdjustPathSeparatorsForPlatform(p, q);
        CHECK(!strcmp(q.ToChar(), "a/b/c.txt"));
        cRZFile f("C:\\x\\y.dat");
        CHECK(!strcmp(f.GetPathCStr(), "C:/x/y.dat"));
        cRZString o;
        CHECK(cRZFile::GetPathName(cRZString("/q/r/s.sc4"), o, true) && !strcmp(o.ToChar(), "s.sc4"));
        CHECK(cRZFile::GetPathName(cRZString("/q/r/s.sc4"), o, false) && !strcmp(o.ToChar(), "s"));
        CHECK(cRZFile::GetPathExtension(cRZString("/q/r/s.sc4"), o) && !strcmp(o.ToChar(), ".sc4"));
        CHECK(cRZFile::GetPathDirectory(cRZString("/q/r/s.sc4"), o) && std::string(o.ToChar()) == "/q/r/");   // Windows 0x0091a847
        CHECK(!cRZFile::GetPathDirectory(cRZString("s.sc4"), o) && o.Strlen() == 0);
    }

    // Buffered write / read-back across buffer boundaries
    {
        cRZFile f(base.c_str());
        CHECK(!f.Exists());
        CHECK(f.Open(3, 1, 1));
        CHECK(f.SetBuffering(16, 16));
        std::string data;
        for (int i = 0; i < 1000; ++i) data.push_back(char('a' + i % 26));
        CHECK(f.Write(data.data(), 1000));
        CHECK(f.Position() == 1000);
        CHECK(f.Length() == 1000);
        CHECK(f.Flush());
        f.SeekToBegin();
        char buf[1000];
        CHECK(f.Read(buf, 1000) && memcmp(buf, data.data(), 1000) == 0);
        f.SeekToPosition(500);
        CHECK(f.Read(buf, 10) && memcmp(buf, data.data() + 500, 10) == 0);
        f.SeekToRelativePosition(5);
        CHECK(f.Position() == 515);
        CHECK(f.Read(buf, 4) && memcmp(buf, data.data() + 515, 4) == 0);
        // short read at EOF: ReadWithCount reports bytes, Read fails
        f.SeekToPosition(995);
        std::uint32_t n = 20;
        CHECK(f.ReadWithCount(buf, n) && n == 5);
        f.SeekToPosition(995);
        CHECK(!f.Read(buf, 20));
        CHECK(f.Seek(0, 7) == static_cast<std::uint32_t>(f.Position()));  // unknown origin: position
        // overwrite in the middle after reading
        f.SeekToPosition(100);
        CHECK(f.Read(buf, 3));
        CHECK(f.Write("ZZZ", 3));
        f.Flush();
        char three[3];
        // a write after a read goes to the logical position (103)
        f.SeekToPosition(103);
        CHECK(f.Read(three, 3) && memcmp(three, "ZZZ", 3) == 0);
        CHECK(f.SetLength(10) && f.Length() == 10);
        int a, c, s; CHECK(f.GetOpenModes(a, c, s) && a == 3 && c == 1 && s == 1);
        CHECK(f.Close() && !f.IsOpen());
        CHECK(!f.GetOpenModes(a, c, s));
        CHECK(cRZFile::GetLength(cRZString(base.c_str())) == 10u);
    }

    // Random writes, seeks (into the waiting bytes and out of them), reads and lengths against a plain memory model
    const std::string seekPath = std::string(dir) + "/seek.bin";
    std::mt19937 random(20261223);
    auto below = [&](std::size_t n) { return static_cast<std::uint32_t>(random() % n); };
    for (int round = 0; round < 300 && failures == 0; ++round) {
        cRZFile f(seekPath.c_str());
        CHECK(f.Open(3, 1, 1) && f.SetBuffering(4 + below(60), round % 10 ? 4 + below(120) : 0));
        std::string model;
        std::size_t at = 0;
        for (int step = 0; step < 300 && failures == 0; ++step) {
            const std::uint32_t op = below(20), n = below(op == 0 ? 200 : 24);
            if (op < 8) {
                std::string bytes(n, '\0');
                for (char& c : bytes) c = static_cast<char>(random());
                CHECK(f.Write(bytes.data(), n));
                if (n && model.size() < at + n) model.resize(at + n);
                if (n) model.replace(at, n, bytes);
                at += n;
            } else if (op < 14) {   // mostly a little way back, as the serializer goes; now and then anywhere, past the end too
                const std::size_t target = op < 12 ? at - std::min<std::size_t>(at, n) : below(model.size() + 20);
                const int origin = static_cast<int>(below(3));
                const std::size_t from = origin == 0 ? 0 : origin == 1 ? at : model.size();
                CHECK(f.Seek(static_cast<int>(target) - static_cast<int>(from), origin) == target);
                at = target;
            } else if (op < 18) {
                std::string got(n, '\0');
                std::uint32_t count = n;
                CHECK(f.ReadWithCount(got.data(), count));
                const std::string want = at < model.size() ? model.substr(at, n) : std::string();
                CHECK(count == want.size() && got.compare(0, count, want) == 0);
                at += want.size();
            } else if (op == 18) {
                if (below(4) == 0) { at = below(model.size() + 20); model.resize(at); CHECK(f.SetLength(static_cast<std::uint32_t>(at))); }
            } else {
                CHECK(f.Flush());
            }
            CHECK(f.Position() == static_cast<int>(at));
            CHECK(f.Length() == model.size());
        }
        CHECK(f.Close() && !f.WriteFailed());
        std::string onDisk(model.size() + 1, '\0');
        cRZFile again(seekPath.c_str());
        std::uint32_t count = static_cast<std::uint32_t>(onDisk.size());
        CHECK(again.Open(1, 2, 1) && again.ReadWithCount(onDisk.data(), count) && count == model.size());
        CHECK(onDisk.compare(0, count, model) == 0);
    }

    // The serializer's way of saving an object (go back, fill in size and checksum, go on) writes nothing while it all fits
    // the buffer; and a disk that then takes only a part of the buffer is still reported
    {
        cRZFile f(seekPath.c_str());
        CHECK(f.Open(3, 1, 1) && f.SetBuffering(512, 512));
        for (std::uint32_t object = 0; object < 20; ++object) {
            const std::uint32_t start = object * 24;
            char body[24] = {}, back[16];
            CHECK(f.Write(body, 24) && f.Seek(static_cast<int>(start), 0) == start && f.Write("size", 4));
            f.SeekToPosition(start + 8);
            CHECK(f.Read(back, 16) && f.Seek(static_cast<int>(start + 4), 0) == start + 4 && f.Write("crc!", 4));
            CHECK(f.Seek(static_cast<int>(start + 24), 0) == start + 24);
        }
        CHECK(cRZFile::GetLength(cRZString(seekPath.c_str())) == 0u && f.Length() == 480u);   // nothing has reached the file
        f.SeekToPosition(100);
        rlimit saved{};
        getrlimit(RLIMIT_FSIZE, &saved);
        rlimit small = saved;
        small.rlim_cur = 200;
        auto* handler = std::signal(SIGXFSZ, SIG_IGN);
        setrlimit(RLIMIT_FSIZE, &small);
        CHECK(!f.WriteFailed() && f.Close() && f.WriteFailed() && f.LastError() == EFBIG);
        setrlimit(RLIMIT_FSIZE, &saved);
        std::signal(SIGXFSZ, handler);
        CHECK(f.Remove());
    }

    // The bytes went out but the descriptor cannot go back to the write position (a pipe cannot seek): a failed write
    {
        CHECK(::mkfifo(seekPath.c_str(), 0600) == 0);
        cRZFile f(seekPath.c_str());
        CHECK(f.Open(3, 3, 1) && f.Write("abcdefgh", 8) && f.Seek(2, 0) == 2u && !f.WriteFailed());
        CHECK(!f.Flush() && f.WriteFailed() && f.LastError() == ESPIPE);
        f.Close();
        CHECK(f.Remove());
    }

    // Unbuffered mode
    {
        cRZFile f(base.c_str());
        CHECK(f.Open(3, 3, 1));
        CHECK(f.SetBuffering(0, 0));
        std::uint32_t r, w; f.GetBuffering(r, w);
        CHECK(r == 0 && w == 0);
        f.SeekToEnd();
        CHECK(f.Write("12345", 5));
        f.SeekToPosition(10);
        char b[5];
        CHECK(f.Read(b, 5) && !memcmp(b, "12345", 5));
        f.SetBuffering(2, 3);  // low bit is dropped, 1..3 round up to 4
        f.GetBuffering(r, w);
        CHECK(r == 4 && w == 4);
        f.SetBuffering(1, 0);  // 1 & ~1 == 0: buffering off
        f.GetBuffering(r, w);
        CHECK(r == 0 && w == 0);
        f.SetBuffering(0xffffffffu, 1u << 30);
        f.GetBuffering(r, w);
        CHECK(r == 0x200 && w == 0x1f4000);
    }

    // Open modes and error codes
    {
        cRZFile f((std::string(dir) + "/missing").c_str());
        CHECK(!f.Open(1, 2, 1) && f.LastError() == 2);
    }

    // Static helpers
    {
        cRZString p(base.c_str()), cp((std::string(dir) + "/b.bin").c_str());
        CHECK(cRZFile::FileExists(p));
        CHECK(cRZFile::Copy(p, cp, true));
        CHECK(cRZFile::GetLength(cp) == cRZFile::GetLength(p));
        CHECK(!cRZFile::Copy(p, cp, false));                       // the destination exists -> fails (Windows 0x0091a2f9)
        cRZString fresh((std::string(dir) + "/c.bin").c_str());
        CHECK(cRZFile::Copy(p, fresh, false) && cRZFile::GetLength(fresh) == cRZFile::GetLength(p));   // a new destination copies
        // creation 0 is CREATE_NEW (Windows 0x00919b00): a new file is made, an existing one refuses
        {
            cRZFile made((std::string(dir) + "/new.bin").c_str());
            CHECK(made.Open(2, 0, 1));
            made.Close();
            CHECK(cRZFile::FileExists(cRZString((std::string(dir) + "/new.bin").c_str())));
            cRZFile again((std::string(dir) + "/new.bin").c_str());
            CHECK(!again.Open(2, 0, 1));
        }
        // every file is copied (Windows 0x0091a2f9 copies whatever it is given): a missing source fails, whatever its name
        CHECK(!cRZFile::Copy(cRZString((std::string(dir) + "/.DS_Store").c_str()), cRZString((std::string(dir) + "/ds.bin").c_str()), true));
        CHECK(!cRZFile::FileExists(cRZString((std::string(dir) + "/ds.bin").c_str())));
        CHECK(!cRZFile::Copy(p, p, true) && cRZFile::GetLength(p) == cRZFile::GetLength(cp));   // a file is not its own copy
        // a copy cut short fails and leaves no file: under a file size limit of 128 bytes the 512-byte copy cannot finish
        {
            const std::string big = std::string(dir) + "/big.bin", cut = std::string(dir) + "/cut.bin";
            FILE* f = std::fopen(big.c_str(), "wb");
            for (int i = 0; i < 512; ++i) std::fputc(i & 0xff, f);
            std::fclose(f);
            const pid_t child = fork();
            if (child == 0) {
                signal(SIGXFSZ, SIG_IGN);
                const struct rlimit limit{128, 128};
                setrlimit(RLIMIT_FSIZE, &limit);
                _exit(cRZFile::Copy(cRZString(big.c_str()), cRZString(cut.c_str()), true) ? 1 : 0);
            }
            int status = -1;
            waitpid(child, &status, 0);
            CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
            CHECK(!cRZFile::FileExists(cRZString(cut.c_str())));
            CHECK(cRZFile::Copy(cRZString(big.c_str()), cRZString(cut.c_str()), true) && cRZFile::GetLength(cRZString(cut.c_str())) == 512);
        }
        CHECK(cRZFile::GetAttribute(p, cRZFile::kAttrReadable | cRZFile::kAttrWritable | cRZFile::kAttrFile));
        CHECK(!cRZFile::GetAttribute(p, cRZFile::kAttrDirectory));
        CHECK(cRZFile::GetAttribute(cRZString(dir), cRZFile::kAttrDirectory));
        CHECK(cRZFile::GetTime(p, cRZFile::kTimeModified) > 1000000000u);
        CHECK(cRZFile::IsFileWritable(p));
        // a move does not replace (Windows 0x0091a225): the name of another file fails and both files stay; onto itself it works
        CHECK(!cRZFile::Rename(cp, fresh) && cRZFile::FileExists(cp) && cRZFile::FileExists(fresh));
        CHECK(cRZFile::Rename(cp, cp) && cRZFile::FileExists(cp));
        CHECK(cRZFile::Remove(fresh));
        CHECK(cRZFile::Rename(cp, cRZString((std::string(dir) + "/c.bin").c_str())));
        cRZFile moved((std::string(dir) + "/c.bin").c_str());
        CHECK(moved.Exists());
        CHECK(moved.Rename(cRZString((std::string(dir) + "/d.bin").c_str())));
        CHECK(!strcmp(moved.GetPathCStr(), (std::string(dir) + "/d.bin").c_str()));
        CHECK(moved.Remove() && !moved.Exists());
        cRZString tmpPrefix(""), ext(".dat");
        CHECK(cRZFile::MakeTempPathName(tmpPrefix, &ext));
        CHECK(tmpPrefix.FindChars("RZ_", 0, true) != size_t(-1) && cRZFile::FileExists(tmpPrefix));
        CHECK(cRZFile::Remove(tmpPrefix));
        cRZString dd((std::string(dir) + "/").c_str());
        cRZString pre("t_");
        CHECK(cRZFile::MakeTempFileName(dd, pre, nullptr) && cRZFile::FileExists(pre));
        CHECK(pre.FindChars(".tmp", 0, true) != size_t(-1));
        cRZFile::Remove(pre);
        CHECK(cRZFile::Remove(p));
        // refcount
        auto* h = new cRZFile();
        h->AddRef();
        void* q = nullptr;
        CHECK(h->QueryInterface(kGZIID_cIGZFile, &q) && q);
        CHECK(!h->QueryInterface(0x12345, &q));
        h->Release();
        CHECK(h->Release() == 0);
    }
#ifdef __linux__
    {   // a full disk (/dev/full answers every write with ENOSPC): the failure is remembered through Flush and Close
        std::vector<std::uint8_t> data(1000, 0x5a);
        cRZFile full("/dev/full");
        CHECK(full.Open(2, 3, 1) && full.SetBuffering(16, 16));
        CHECK(!full.Write(data.data(), 1000));
        CHECK(full.WriteFailed() && !full.Flush());
        CHECK(full.Close() && full.WriteFailed());   // Close keeps the original's answer; WriteFailed tells the truth
        cRZFile late("/dev/full");                    // the bytes still in the buffer fail only in Close's drain
        CHECK(late.Open(2, 3, 1) && late.Write(data.data(), 10) && !late.WriteFailed());
        CHECK(late.Close() && late.WriteFailed());
        cRZFile fine(base.c_str());                   // a fresh Open starts with no failure
        CHECK(fine.Open(3, 3, 1) && fine.Write(data.data(), 10) && fine.Flush() && fine.Close() && !fine.WriteFailed());
        CHECK(fine.Remove());
    }
#endif
    rmdir(dir);
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::puts("rz_file: all tests passed");
    return 0;
}
