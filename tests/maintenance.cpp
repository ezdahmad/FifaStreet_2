#define NOMINMAX
#include "app/maintenance.h"
#include "core/health.h"
#include "core/hide_path.h"
#include "core/text_file.h"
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
    health::Note(health::system, "%s", "Windows 10 on Wine 9.0, Linux 6.11");
    health::Note(health::mods, "%s", std::string(400, 'm').c_str());  // cut, not past its end
    for (auto name : {"one", "one", "two"}) health::Opened(name);
    FILE* report = std::fopen("report.txt", "wb");
    CHECK(report);
    health::Summary(report, 0xC0000005, nullptr, 44, false, "In Game.dll +10, on a game thread\n");
    health::SummaryEnd(report);
    std::fclose(report);
    std::ifstream in("report.txt");
    std::string text((std::istreambuf_iterator<char>(in)), {});
    CHECK(text.find("C0000005") != std::string::npos && text.find("low memory 1") != std::string::npos);
    CHECK(text.find("thread 44\nIn Game.dll +10, on a game thread\nRunning for 0 h 00 min\n") != std::string::npos);
    CHECK(text.find("\nSystem: Windows 10 on Wine 9.0, Linux 6.11\nMods: " + std::string(255, 'm') + "\n") != std::string::npos);
    CHECK(text.find("newest first: two, one\n") != std::string::npos && text.find("Graphics card") == std::string::npos);
    CHECK(text.ends_with("Nothing is sent by itself.\n"));
    for (int i = 0; i < 20; ++i) health::Opened(std::to_string(i).c_str());
    report = std::fopen("report.txt", "wb");
    health::Summary(report, 0, nullptr, 44, true);
    std::fclose(report);
    std::ifstream again("report.txt");
    text.assign((std::istreambuf_iterator<char>(again)), {});
    CHECK(text.find("Abort") != std::string::npos && text.find("newest first: 19, 18, 17, 16, 15, 14, 13, 12\n") != std::string::npos);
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
    // The last crash reaches the next log, from whichever kept log holds it.
    auto write = [](const fs::path& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; };
    auto has = [](const std::vector<std::string>& lines, const std::string& text) {
        return std::count(lines.begin(), lines.end(), text) == 1;
    };
    fs::create_directory("logs");
    CHECK(LastCrash("logs", "game", "dumps").empty());
    const std::string normal = "[    0.005] Game, today\n[    9.000] error: saves: disk full\n[   10.000] Exit (0)\n";
    std::string crash = "[    0.005] Game, yesterday\r\n";
    for (int i = 0; i < 100; ++i) crash += "[   50.000] line " + std::to_string(i) + "\r\n";
    crash += "[   51.000] error: exception C0000005 at 0001 on guest thread 4\r\n[   51.001] error:   in Game.dll +10\r\n";
    write("logs/game.1.log", normal);
    CHECK(LastCrash("logs", "game", "dumps").empty());
    write("logs/game.2.log", crash);
    auto last = LastCrash("logs", "game", "dumps");  // no summary
    CHECK(last.front() == "Last crash, copied from game.2.log:" && last.back() == "End of the last crash");
    CHECK(last[1] == "| [    0.005] Game, yesterday" && last.size() == 1 + 1 + 40 + 2 + 1);
    CHECK(has(last, "| [   51.000] error: exception C0000005 at 0001 on guest thread 4"));
    CHECK(has(last, "| [   51.001] error:   in Game.dll +10") && has(last, "| [   50.000] line 60"));
    CHECK(!has(last, "| [   50.000] line 59"));
    // The summary of that crash, not of another one.
    fs::create_directory("dumps");
    write("dumps/old.txt", "old crash\n");
    write("dumps/new.txt", "new crash\r\n");
    write("dumps/new.dmp", "dump");
    auto ended = fs::last_write_time("logs/game.2.log");
    fs::last_write_time("dumps/old.txt", ended - std::chrono::minutes(30));
    fs::last_write_time("dumps/new.txt", ended - std::chrono::seconds(1));
    last = LastCrash("logs", "game", "dumps");
    CHECK(has(last, "Summary, CrashDumps/new.txt:") && has(last, "| new crash") && !has(last, "| old crash"));
    // A log that only carries the copy isn't a crash, and a short one that aborted is.
    std::string copied = "[    0.005] Game, today\n";
    for (auto& l : last) copied += "[    0.006] " + l + "\n";
    write("logs/game.1.log", copied);
    fs::remove("logs/game.2.log");
    CHECK(LastCrash("logs", "game", "dumps").empty());
    write("logs/game.3.log", "[    0.005] Game, monday\n[    2.000] error: the GPU dropped the device\n[    2.001] error: abort on thread 7\n");
    last = LastCrash("logs", "game", "none");
    CHECK(last.size() == 5 && has(last, "| [    0.005] Game, monday") && has(last, "| [    2.001] error: abort on thread 7"));
    // Another instance's logs stay apart, and a huge crash is cut.
    CHECK(LastCrash("logs", "game-2", "none").empty());
    for (int i = 0; i < 5000; ++i) crash += "[   51.002] error:   from ? +0\n";
    write("logs/game.1.log", crash);
    CHECK(LastCrash("logs", "game", "none").size() == 1 + 1 + 40 + 400 + 1);
    // The list of mods: whatever stands in it, the game starts, and loads from its mods folder only.
    fs::create_directories(fs::u8path("mods/HD Pack"));
    fs::create_directories(fs::u8path("mods/T\xC3\xA9st/inner"));
    fs::create_directories("outside");
    auto active = [](const std::string& bytes, std::vector<std::string>& skipped) {
        std::ofstream("mods/active.txt", std::ios::binary) << bytes;
        skipped.clear();
        auto mods = ActiveMods("mods", text::Read("mods/active.txt").value(), skipped);
        for (auto& m : mods) m = m.substr(5);
        return mods;
    };
    using List = std::vector<std::string>;
    List skipped;
    CHECK(active("# comment\r\nHD Pack\r\n\r\n  T\xC3\xA9st \r\n", skipped) == (List{"HD Pack", "T\xC3\xA9st"}) && skipped.empty());
    CHECK(active("\xEF\xBB\xBFHD Pack\r\nHD Pack2\r\n", skipped) == List{"HD Pack"} && skipped == List{"HD Pack2: no such folder in mods"});
    CHECK(active("T\xE9st\r\nHD Pack", skipped).back() == "HD Pack");  // not UTF-8: must not throw, whatever this PC's code page
    CHECK(active(std::string("\xFF\xFEH\0D\0 \0P\0a\0c\0k\0\r\0\n\0", 20), skipped) == List{"HD Pack"} && skipped.empty());
    CHECK(active("T\xC3\xA9st/inner/\r\n", skipped) == List{"T\xC3\xA9st\\inner"});
    CHECK(active("HD Pack\r\nhd pack\r\nHD Pack/\r\n", skipped) == List{"HD Pack"} && skipped.size() == 2);
    CHECK(active("..\\outside\r\n../outside\r\nHD Pack/../../outside\r\n.\r\nC:\\\r\nC:outside\r\n\\\\server\\share\r\n/outside\r\n" +
                 Utf8(fs::absolute("outside")), skipped).empty() && skipped.size() == 9);
    CHECK(active("", skipped).empty() && skipped.empty());
    // Only the newest crash reports stay, and only files of ours go.
    fs::create_directory("crashes");
    for (int day = 1; day <= 9; ++day)
        for (auto type : {".txt", ".dmp"})
            if (day != 8 || type != std::string(".dmp")) std::ofstream("crashes/Game.2026.12.0" + std::to_string(day) + "_18.13.33_33312" + type) << day;
    for (auto other : {"notes.txt", "Game.txt", "Game.2026.12.01 my copy, do not delete.txt", "Game.2026.12.01_18.13.33_33312.zip"})
        std::ofstream(fs::path("crashes") / other) << 1;
    PruneCrashes("crashes", L"Game", 5);
    PruneCrashes("no such folder", L"Game", 5);
    CHECK(!fs::exists("crashes/Game.2026.12.04_18.13.33_33312.dmp") && fs::exists("crashes/Game.2026.12.05_18.13.33_33312.dmp"));
    CHECK(std::distance(fs::directory_iterator("crashes"), fs::directory_iterator()) == 9 + 4);
    // The player's name in a path does not reach the log.
    auto hide = [](std::string text, size_t size = 200) {
        std::vector<char> buffer(std::max(size, text.size() + 1));
        std::copy(text.begin(), text.end(), buffer.begin());
        logx::HidePath(buffer.data(), size, "C:\\Users\\Al", "%HOME%");
        return std::string(buffer.data());
    };
    CHECK(hide("Path: C:\\Users\\Al\\Games") == "Path: %HOME%\\Games" && hide("c:/users/AL/x, C:\\Users\\Al") == "%HOME%/x, %HOME%");
    CHECK(hide("C:\\Users\\Alan\\x C:\\Users\\Al-2 C:\\Users") == "C:\\Users\\Alan\\x C:\\Users\\Al-2 C:\\Users" && hide("").empty());
    logx::HidePath(nullptr, 0, "", "");
    char tight[14] = "C:\\Users\\Al\\";  // the name is longer than what it replaces, and nothing is written past the end
    logx::HidePath(tight, sizeof(tight), "C:\\Users\\Al", "%USERPROFILE%");
    CHECK(std::string(tight) == "%USERPROFILE%");
    std::puts("Snapshot, mod, pressure, crash summary, last crash and private path checks passed");
}
