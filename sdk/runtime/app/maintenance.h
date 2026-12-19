#pragma once
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <vector>
#include <windows.h>

namespace maintenance {
namespace fs = std::filesystem;
inline std::string Utf8(const fs::path& p) {
    auto s = p.u8string();
    return {s.begin(), s.end()};
}

// Never traverse junctions or symbolic links while copying saves or scanning mods.
inline bool Plain(const fs::path& path) {
    auto attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_REPARSE_POINT);
}

inline bool SameBytes(const fs::path& left, const fs::path& right) {
    std::ifstream a(left, std::ios::binary), b(right, std::ios::binary);
    if (!a || !b) return false;
    char x[8192], y[8192];
    do {
        a.read(x, sizeof x);
        b.read(y, sizeof y);
        if (a.gcount() != b.gcount() || !std::equal(x, x + a.gcount(), y)) return false;
    } while (a && b);
    return a.eof() && b.eof() && !a.bad() && !b.bad();
}

inline void Snapshot(const fs::path& hdd, const fs::path& dest) {
    auto src = hdd / "E";
    if (!fs::exists(src) || !Plain(hdd) || !Plain(src)) return;
    std::vector<fs::path> files, copies;
    for (auto name : {"UDATA", "TDATA"}) {
        auto root = src / name;
        if (!fs::exists(root) || !Plain(root)) continue;
        for (auto it = fs::recursive_directory_iterator(root); it != fs::recursive_directory_iterator(); ++it) {
            if (!Plain(it->path())) { it.disable_recursion_pending(); continue; }
            if (it->is_regular_file()) files.push_back(it->path().lexically_relative(src));
        }
    }
    if (files.empty()) return;
    if (fs::exists(dest.parent_path()) && !Plain(dest.parent_path())) return;
    fs::create_directories(dest);
    if (!Plain(dest) || !Plain(dest.parent_path())) return;
    for (auto& d : fs::directory_iterator(dest)) {
        auto p = d.path();
        auto name = p.filename().wstring();
        if (Plain(p) && d.is_directory() && name.starts_with(L"session-") && name.size() == 26 &&
            name.find_first_not_of(L"0123456789", 8) == std::wstring::npos &&
            fs::is_regular_file(p / ".remade-complete")) copies.push_back(p);
    }
    std::sort(copies.begin(), copies.end());
    std::sort(files.begin(), files.end());
    std::string manifest;
    for (auto& f : files)
        manifest += Utf8(f) + "\t" + std::to_string(fs::file_size(src / f)) + "\t" +
                    std::to_string(fs::last_write_time(src / f).time_since_epoch().count()) + "\n";
    if (!copies.empty()) {
        std::ifstream in(copies.back() / ".remade-complete", std::ios::binary);
        if (std::string(std::istreambuf_iterator<char>(in), {}) == manifest &&
            std::all_of(files.begin(), files.end(), [&](auto& f) {
                return fs::is_regular_file(copies.back() / "E" / f) &&
                       SameBytes(copies.back() / "E" / f, src / f);
            })) return;
    }
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    auto id = std::to_string((uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime);
    auto tmp = dest / ("pending-" + id);
    if (!fs::create_directory(tmp)) return;
    try {
        for (auto& f : files) {
            auto out = tmp / "E" / f;
            fs::create_directories(out.parent_path());
            fs::copy_file(src / f, out);
            if (!SameBytes(src / f, out)) throw std::ios::failure("Save verification failed");
        }
        std::ofstream marker;
        marker.exceptions(std::ios::badbit | std::ios::failbit);
        marker.open(tmp / ".remade-complete", std::ios::binary);
        marker << manifest;
        marker.close();
        fs::rename(tmp, dest / ("session-" + id));
    } catch (...) {
        std::error_code ec;
        fs::remove_all(tmp, ec);
        throw;
    }
    // Prune only our own completed snapshots after the new one is committed.
    for (size_t i = 0; i + 5 <= copies.size(); ++i) fs::remove_all(copies[i]);
}

struct CaseLess {
    bool operator()(const std::wstring& a, const std::wstring& b) const {
        return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    }
};

inline unsigned Conflicts(const std::vector<std::string>& dirs, std::ostream& out) {
    std::map<std::wstring, std::string, CaseLess> first;
    unsigned count = 0;
    out << "Active mods in priority order (first wins)\n";
    for (auto& d : dirs) out << Utf8(fs::u8path(d).filename()) << '\n';
    out << "\nFile\tSelected\tOverridden\n";
    for (auto& d : dirs) {
        auto root = fs::u8path(d);
        auto name = Utf8(root.filename());
        std::error_code ec;
        for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            if (!Plain(it->path())) { it.disable_recursion_pending(); continue; }
            if (!it->is_regular_file(ec)) continue;
            auto rel = it->path().lexically_relative(root);
            if (!rel.has_parent_path()) {
                // Packaging metadata isn't requested by the game.
                CaseLess less;
                auto key = rel.wstring();
                auto matches = [&](const wchar_t* value) { return !less(key, value) && !less(value, key); };
                if (matches(L"README.md") || matches(L"README.txt") || matches(L"mod.toml") ||
                    matches(L"build_manifest.json")) continue;
            }
            auto [pos, inserted] = first.emplace(rel.wstring(), name);
            if (!inserted) {
                out << Utf8(rel) << '\t' << pos->second << '\t' << name << '\n';
                ++count;
            }
        }
        if (ec) out << "Incomplete scan of " << name << '\n';
    }
    out << count << " overrides\n";
    return count;
}
} // namespace maintenance
