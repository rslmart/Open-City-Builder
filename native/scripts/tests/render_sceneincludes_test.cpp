// A source check: the drawing's own files (src/render/scene/) may include only each other, plain data types and the standard
// library, so that nothing in them can reach the city (platform/WaitProbe.h and platform/PerfLog.h, the counted mutexes, know no more; platform/HandOver.h holds only what it is given, render/gd/CityCards.h has only the standard library behind it, s3d/Camera.h only the plain data).
// Runs in native/ (scripts/run_tests.sh).
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <string>

int main() {
    static const std::set<std::string> kPlainData = {"gz/StreamOps.h", "s3d/S3DMath.h", "s3d/MeshAndMaterial.h", "platform/WaitProbe.h",
                                                    "platform/PerfLog.h", "platform/HandOver.h", "render/gd/CityCards.h", "s3d/Camera.h"};
    static const std::regex kInclude(R"re(^\s*#\s*include\s*(?:"|<(?=[^>]*[/.]))([^">]+))re");
    int files = 0, bad = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator("src/render/scene")) {
        if (!entry.is_regular_file()) continue;
        ++files;
        std::ifstream in(entry.path());
        for (std::string line; std::getline(in, line);) {
            std::smatch match;   // a name in quotes, or a path or .h file in angle brackets (the standard library's have neither)
            if (!std::regex_search(line, match, kInclude)) continue;
            const std::string name = match[1];
            if (name.rfind("render/scene/", 0) == 0 || kPlainData.count(name)) continue;
            std::printf("FAIL %s includes %s\n", entry.path().string().c_str(), name.c_str());
            ++bad;
        }
    }
    if (files == 0) std::printf("FAIL: no files under src/render/scene\n");
    else if (bad == 0) std::printf("scene includes: %d files checked\n", files);
    return bad != 0 || files == 0;
}
