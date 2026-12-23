#pragma once
#include "file_hash.h"
#include <string_view>
#include <vector>

namespace remade {
// Only update these pins after reviewing the inputs and reproducing the USA build.
inline constexpr char kCodeSha256[] = "5278235066227ad3bbb2e587db835243e1e0c438407bd3b5ab578956360f347c";
inline constexpr char kArchiveSha256[] = "d11bab82c2f317a7736d47a86213481a13fea7844112860fbbfc3866198acce7";
struct CompilerInput { const char* path; const char* digest; };
inline constexpr CompilerInput kCompilerInputs[] = {
    {"FIFAStreet2.lib", "2117d52381971a52104bf3ab4ed438b831ba3eaecc3c2f9532c1119f3da90e8f"},
    {"LLVM-LICENSE.txt", "a9ed3eae930adbc631b83300b78ab5d228c9b1e4560d64ec4b4ea2bcf69f4569"},
    {"clang.exe", "57e32b1ea2456f12f97bf802453171bbff12d56b2c486b4eca0c75343c0cda2c"},
    {"config/game.toml", "4f006b5e1a59176624d3c6465269b43887f3058a2333a0890cf7aadcd5146379"},
    {"include/cpu/x86_context.h", "176b2a78b6121f34b5af164739ea6be54f3aae0daa555417e5fdab2b877a46dd"},
    {"include/cpu/x86_ops.h", "910ae34b78ec7491deeea2acb9d8b122f0825712ed85ecf05a5f24375ca11543"},
    {"include/freestanding/cmath", "23a6c69e2006c9b7cd6f44f7cf1923295a794554b5dfc9fe5c6063f5e20f4442"},
    {"include/freestanding/cstdint", "34ee640a2294fc899307eca28f49abd8dc463647bc4c08056bf0d72a869c8eff"},
    {"include/freestanding/cstring", "2cc37418483c7cf96685f2c0c3766d7477086ff8a2f9d95f73d6f364d6dbb998"},
    {"include/freestanding/limits", "32b1e310b9f867ddbbfa1e4ee77b2c6c7285413c100f3920500a792c2905fd67"},
    {"include/freestanding/type_traits", "551634ff0d89f58bca61097fd49b2aa0dc10065153c7dcfb7a3dd3648041190b"},
    {"lld-link.exe", "6590ac0122cd5e11fcd05cc9cd5b7ad01cb89961487b9b81c4330fb59abcb5d9"},
    {"msvcp140.dll", "0f885b509a685d2bbfa652fed26b5fb31d88fbdab0a978c641d1c7b8aa460aa9"},
    {"vcruntime140.dll", "d5e4d9a3e835fa679450145d6a7d94e36573a509317111904d9b3712c30d9066"},
    {"vcruntime140_1.dll", "1f2d41c4aa5db0bc33ebf7b66d72943a817d7ce6cbe880502a9403823633093f"},
    {"xbe_recomp.exe", "9a80869af1bbdb7bd10297839b8ee08f466f7fbcb4144d872e0bea2890e5a05a"},
    {"xdk/4831/layout.toml", "a3d64378acf1e3110ac34908491cee96f7e1bf66283eaa17f1a66a2a30453163"},
    {"xdk/5849/layout.toml", "6458ab974300d0c77fe29f9084650588b3e45d334d9e1bca8e563534cf5fb4b0"},
};

inline bool ApprovedArchive(std::string_view digest) {
    return digest == kArchiveSha256 ||
           digest == "1d6c574c54811ed906cc11df27c39db20b380d32210f3cf5838f38e80c1389da" || // 2.3.1
           digest == "6b5c23e65245a0e223b0a3be1566c94b335c5bf655c22fad1544799b94d71b63";   // 2.3.0
}

// Keep the verified files open without write or delete sharing until the
// compiler processes finish, or the loader has mapped the game DLL.
class VerifiedFiles {
    std::vector<HANDLE> handles;
public:
    VerifiedFiles() = default;
    VerifiedFiles(const VerifiedFiles&) = delete;
    VerifiedFiles& operator=(const VerifiedFiles&) = delete;
    ~VerifiedFiles() { for (auto h : handles) CloseHandle(h); }

    bool Hold(const std::filesystem::path& path) {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        handles.push_back(h);
        return true;
    }

    // Check the destination before recovery writes through any directory links.
    static bool SafeTree(const std::filesystem::path& dir) {
        namespace fs = std::filesystem;
        DWORD attr = GetFileAttributesW(dir.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES) return GetLastError() == ERROR_FILE_NOT_FOUND;
        if (attr & FILE_ATTRIBUTE_REPARSE_POINT) return false;
        std::error_code ec;
        fs::recursive_directory_iterator it(dir, ec), end;
        while (!ec && it != end) {
            if (GetFileAttributesW(it->path().c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) return false;
            it.increment(ec);
        }
        return !ec;
    }

    bool Compiler(const std::filesystem::path& dir) {
        namespace fs = std::filesystem;
        for (auto& input : kCompilerInputs) {
            auto file = dir / input.path;
            if (!Hold(file) || Sha256(file) != input.digest) return false;
        }
        // Additional DLLs, configuration and headers can affect the tools.
        std::error_code ec;
        fs::recursive_directory_iterator it(dir, ec), end;
        while (!ec && it != end) {
            auto name = it->path().lexically_relative(dir).generic_string();
            if (GetFileAttributesW(it->path().c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) return false;
            auto directory = it->is_directory(ec);
            if (ec) return false;
            if (name == "work" && directory) it.disable_recursion_pending();
            else if (!directory) {
                bool known = false;
                for (auto& input : kCompilerInputs) if (name == input.path) known = true;
                if (!known) return false;
            }
            it.increment(ec);
        }
        return !ec;
    }
};
} // namespace remade
