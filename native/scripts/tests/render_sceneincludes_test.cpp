// A source check: the drawing's own files (src/render/scene/) may include only each other, plain data types and the standard
// library, so that nothing in them can reach the city. Runs in native/ (scripts/run_tests.sh).
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>

int main() {
    static const std::set<std::string> kPlainData = {"gz/StreamOps.h", "s3d/S3DMath.h", "s3d/MeshAndMaterial.h"};
    int files = 0, bad = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator("src/render/scene")) {
        if (!entry.is_regular_file()) continue;
        ++files;
        std::ifstream in(entry.path());
        for (std::string line; std::getline(in, line);) {
            const std::size_t open = line.find('"');
            if (line.rfind("#include", 0) != 0 || open == std::string::npos) continue;
            const std::string name = line.substr(open + 1, line.find('"', open + 1) - open - 1);
            if (name.rfind("render/scene/", 0) == 0 || kPlainData.count(name)) continue;
            std::printf("FAIL %s includes %s\n", entry.path().string().c_str(), name.c_str());
            ++bad;
        }
    }
    if (files == 0) std::printf("FAIL: no files under src/render/scene\n");
    else if (bad == 0) std::printf("scene includes: %d files checked\n", files);
    return bad != 0 || files == 0;
}
