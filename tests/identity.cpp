// Standalone test in a temporary build directory, with small fixture files.
#define NOMINMAX
#include <windows.h>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>
#include <string>
namespace fs = std::filesystem;
struct Image { std::wstring exe; };
struct Target { const Image* image; std::vector<uint8_t> xbe; std::string stamp; };
fs::path ExeDir() { return fs::current_path() / "identity-fixture"; }
fs::path CacheDir() { return ExeDir() / "cache"; }
fs::path WorkDir(const Image&) { return ExeDir() / "compiler"; }
fs::path CodeDll(const Image& i) { return CacheDir() / (i.exe + L".dll"); }
// A deterministic stand-in isolates the cache logic from the digest library.
std::string Sha1(const std::vector<uint8_t>& b) { return std::string(b.begin(), b.end()); }
#define LOGE(...) std::printf(__VA_ARGS__)
#define FS2_CUSTOM_TOOLCHAIN
#include "app/release_integrity.h"
#include "app/build_identity.inc"
#define CHECK(x) do { if (!(x)) { std::printf("failed line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main() {
    CHECK(fs::create_directories(CacheDir()));
    Image image{L"fixture"};
    Target target{&image, {'X'}, {}};
    auto exe = ExeDir() / "fixture.exe";
    auto dll = CodeDll(image);
    std::ofstream(exe) << "aaa";
    std::ofstream(dll) << "bbb";
    CHECK(StampFor(image, target.xbe, target.stamp));
    fs::last_write_time(dll, fs::last_write_time(exe) + std::chrono::seconds(10));
    CHECK(!Current(target) && !fs::exists(IdentityFile(image)));
    CHECK(SaveIdentity(target, dll) && Current(target));
    auto staged = ExeDir() / "fixture.pending";
    CHECK(!InstallLinked(target, staged) && Current(target));
    std::ofstream(staged) << "new";
    auto original = FileIdentity(dll);
    auto replacement = FileIdentity(staged);
    CHECK(original.size() == 64 && original != replacement);
    CHECK(remade::ApprovedArchive(remade::kArchiveSha256));
    CHECK(!remade::ApprovedArchive(original));
    {
        remade::VerifiedFiles verified;
        CHECK(verified.Hold(dll));
        CHECK(!std::ofstream(dll, std::ios::binary));
        CHECK(!DeleteFileW(dll.c_str()));
    }
    HANDLE lock = CreateFileW(dll.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE && !InstallLinked(target, staged));
    CloseHandle(lock);
    CHECK(Current(target) && FileIdentity(dll) == original);
    CHECK(InstallLinked(target, staged) && Current(target) && FileIdentity(dll) == replacement);
    std::ofstream(dll) << "bbb";
    CHECK(SaveIdentity(target, dll));
    fs::last_write_time(exe, fs::last_write_time(dll) + std::chrono::seconds(10));
    CHECK(StampFor(image, target.xbe, target.stamp) && Current(target));
    std::ofstream(dll) << "ccc";
    CHECK(!Current(target));
    std::ofstream(dll) << "bbb";
    CHECK(Current(target));
    CHECK(StampFor(image, {'Y'}, target.stamp) && !Current(target));
    std::ofstream(exe) << "ddd";
    CHECK(StampFor(image, target.xbe, target.stamp) && !Current(target));
    CHECK(SaveIdentity(target, dll) && Current(target));
    fs::remove(dll);
    CHECK(!Current(target));
    std::puts("Build identity tests passed");
}
