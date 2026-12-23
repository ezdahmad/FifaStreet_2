// The release pins, as players get them (no FS2_CUSTOM_TOOLCHAIN). Run in a disposable directory with an extracted
// release folder whose first launch has finished: integrity.exe "path\to\release"
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
namespace fs = std::filesystem;
struct Image { std::wstring exe; };
struct Target { const Image* image; std::vector<uint8_t> xbe; std::string stamp; };
fs::path ExeDir() { return fs::current_path() / "integrity-fixture"; }
fs::path CacheDir() { return ExeDir(); }
fs::path CodeDll(const Image& i) { return CacheDir() / (i.exe + L".dll"); }
std::string Sha1(const std::vector<uint8_t>& b) { return std::string(b.begin(), b.end()); }
#include "app/release_integrity.h"
#include "app/build_identity.inc"
#define CHECK(x) do { if (!(x)) { std::printf("failed line %d: %s\n", __LINE__, #x); return 1; } } while (0)
bool Verified(const fs::path& compiler) { remade::VerifiedFiles files; return files.Compiler(compiler); }
int wmain(int argc, wchar_t** argv) {
    CHECK(argc == 2);
    fs::path release = argv[1];
    auto compiler = ExeDir() / "compiler";
    CHECK(fs::create_directories(ExeDir()));
    CHECK(remade::VerifiedFiles::SafeTree(compiler));  // not extracted yet
    for (auto& input : remade::kCompilerInputs) {
        fs::create_directories((compiler / input.path).parent_path());
        CHECK(fs::copy_file(release / "compiler" / input.path, compiler / input.path));
    }
    CHECK(remade::VerifiedFiles::SafeTree(compiler) && Verified(compiler));
    fs::create_directories(compiler / "work");
    std::ofstream(compiler / "work" / "generated.cpp") << "x";
    CHECK(Verified(compiler));
    auto extra = compiler / "include" / "extra.h";
    std::ofstream(extra) << "x";
    CHECK(!Verified(compiler));
    fs::remove(extra);
    auto header = compiler / "include" / "cpu" / "x86_ops.h";
    std::ofstream(header, std::ios::app) << "x";
    CHECK(!Verified(compiler));
    fs::remove(header);
    CHECK(!Verified(compiler));

    Image image{L"fixture"};
    Target target{&image, {'X'}, "stamp"};
    auto dll = CodeDll(image);
    std::ofstream(dll) << "unapproved";
    CHECK(!ApprovedCode("") && !SaveIdentity(target, dll) && !fs::exists(IdentityFile(image)));
    // A forged record must not make the cache accept the DLL.
    std::ofstream(IdentityFile(image)) << "stamp " << FileIdentity(dll) << "\n";
    CHECK(!Current(target));
    fs::copy_file(release / "FIFAStreet2.dll", dll, fs::copy_options::overwrite_existing);
    CHECK(!Current(target) && SaveIdentity(target, dll) && Current(target));
    std::puts("Release integrity tests passed");
}
