#define NOMINMAX
#include "app/maintenance.h"
#include "core/health.h"
#include <sstream>
namespace fs = std::filesystem;
#define CHECK(x) do { if (!(x)) { std::printf("failed line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main() {
    using namespace maintenance;
    auto dest = fs::path("SaveBackups/hdd");
    auto src = fs::path("hdd/E/UDATA/profile");
    CHECK(fs::create_directory("hdd"));
    Snapshot("hdd", dest);
    CHECK(!fs::exists(dest));
    fs::create_directories(src);
    fs::create_directories(dest / "session-other");
    for (int i = 1; i <= 7; ++i) {
        std::ofstream(src / "Saved Game") << std::string(i, 'a');
        Snapshot("hdd", dest);
        Snapshot("hdd", dest);
    }
    int count = 0;
    for (auto& d : fs::directory_iterator(dest)) {
        if (d.path().filename() == "session-other") continue;
        CHECK(fs::file_size(d.path() / "E/UDATA/profile/Saved Game") >= 3);
        ++count;
    }
    CHECK(count == 5 && fs::exists(dest / "session-other"));
    fs::create_directories("first/Data");
    fs::create_directories("second/data");
    std::ofstream("first/Data/One") << 1;
    std::ofstream("second/data/one") << 2;
    std::ofstream("second/data/two") << 3;
    std::ofstream("first/README.md") << 1;
    std::ofstream("second/readme.md") << 2;
    std::ostringstream out;
    CHECK(Conflicts({"first","second"}, out) == 1 && out.str().find("first\tsecond") != std::string::npos);
    CHECK(health::Pool(8000000, 100000000, 1000000));
    CHECK(!health::Pool(8000000, 100000000, 1000000));
    FILE* report = std::fopen("report.txt", "wb");
    CHECK(report);
    health::Summary(report, 0xC0000005, nullptr, 44, false);
    std::fclose(report);
    std::ifstream in("report.txt");
    std::string text((std::istreambuf_iterator<char>(in)), {});
    CHECK(text.find("C0000005") != std::string::npos && text.find("low memory 1") != std::string::npos);
    std::puts("Snapshot, mod, pressure and crash summary checks passed");
}
