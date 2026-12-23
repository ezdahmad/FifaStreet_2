#define NOMINMAX
#include "app/maintenance.h"
#include "core/health.h"
#include <sstream>
#include <mutex>
#include <thread>
#include <io.h>
namespace fixture {
constexpr uint32_t kSuccess = 0;
bool fail_commit = false;
int Commit(int fd) {
    if (!fail_commit) return _commit(fd);
    errno = ENOSPC;
    return -1;
}
#define LOGE(...) ((void)0)
#define _commit Commit
#include "kernel/save_io.inc"
#undef _commit
#undef LOGE
}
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
        fs::last_write_time(src / "Saved Game", fs::file_time_type::clock::now() + std::chrono::seconds(1));
        Snapshot("hdd", dest);
    }
    int count = 0;
    for (auto& d : fs::directory_iterator(dest)) {
        if (d.path().filename() == "session-other") continue;
        CHECK(fs::file_size(d.path() / "E/UDATA/profile/Saved Game") >= 3);
        ++count;
    }
    CHECK(count == 5 && fs::exists(dest / "session-other"));
    // A scanner holding a new file only delays the backup.
    fs::create_directory("pending");
    std::ofstream("pending/file") << 1;
    HANDLE scan = CreateFileW(L"pending/file", GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(scan != INVALID_HANDLE_VALUE);
    std::error_code busy;
    fs::rename("pending", "done", busy);
    CHECK(busy);
    std::thread release([scan] { Sleep(150); CloseHandle(scan); });
    FinishSnapshot("pending", "done");
    release.join();
    CHECK(fs::exists("done/file") && !fs::exists("pending"));
    fs::create_directories("first/Data");
    fs::create_directories("second/data");
    std::ofstream("first/Data/One") << 1;
    std::ofstream("second/data/one") << 2;
    std::ofstream("second/data/two") << 3;
    std::ofstream("first/README.md") << 1;
    std::ofstream("second/readme.md") << 2;
    std::ostringstream out;
    CHECK(Conflicts({"first","second"}, out) == 1 && out.str().find("first\tsecond") != std::string::npos);
    for (auto folder : {"combined", "text"}) {
        fs::create_directories(fs::path(folder) / "data/aptanims");
        for (auto f : {"ig.viv", "ig.bh"})
            std::ofstream(fs::path(folder) / "data/aptanims" / f) << "abc";
    }
    std::ofstream("combined/prompts.json") << R"({"ig.viv":{"source":"mods\\text\\data\\aptanims\\ig.viv","base_hash":"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"}})";
    CHECK(CheckSources({"combined","text"}, out) == 0);
    CHECK(CheckSources({"text","combined"}, out) == 1);
    CHECK(CheckSources({"combined"}, out) == 1);
    std::ofstream("text/data/aptanims/ig.viv") << "changed";
    CHECK(CheckSources({"combined","text"}, out) == 1);
    CHECK(health::Pool(8000000, 100000000, 1000000));
    CHECK(!health::Pool(8000000, 100000000, 1000000));
    FILE* report = std::fopen("report.txt", "wb");
    CHECK(report);
    health::Summary(report, 0xC0000005, nullptr, 44, false);
    std::fclose(report);
    std::ifstream in("report.txt");
    std::string text((std::istreambuf_iterator<char>(in)), {});
    CHECK(text.find("C0000005") != std::string::npos && text.find("low memory 1") != std::string::npos);
    bool dirty = true;
    auto save = std::fopen("write-test", "wb");
    CHECK(save && std::fputs("game", save) >= 0);
    CHECK(!fixture::FlushHost(save, dirty) && !dirty && fixture::CanSnapshot());
    fixture::fail_commit = dirty = true;
    CHECK(fixture::FlushHost(save, dirty) == 0xC000007F && dirty && !fixture::CanSnapshot());
    std::fclose(save);
    std::ofstream(src / "Saved Game") << "incomplete";
    if (fixture::CanSnapshot()) Snapshot("hdd", dest);
    for (auto& d : fs::directory_iterator(dest))
        if (d.path().filename() != "session-other") CHECK(fs::file_size(d.path() / "E/UDATA/profile/Saved Game") <= 7);
    std::puts("Snapshot, mod, pressure and crash summary checks passed");
}
