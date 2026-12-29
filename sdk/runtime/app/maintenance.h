#pragma once
#include <algorithm>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include <windows.h>
#include "app/file_hash.h"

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

// Antivirus and indexers briefly open new files, and Windows refuses to rename a folder holding one.
inline void FinishSnapshot(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    for (int i = 0; i < 20; ++i) {
        fs::rename(from, to, ec);
        if (!ec) return;
        Sleep(50);
    }
    throw fs::filesystem_error("Cannot finish the save backup", from, to, ec);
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
        manifest += Utf8(f) + "\t" + std::to_string(fs::file_size(src / f)) + "\n";
    if (!copies.empty()) {
        // Compare actual files, including backups written by 1.2 with timestamps.
        std::ifstream in(copies.back() / ".remade-complete", std::ios::binary);
        std::string previous, line;
        while (std::getline(in, line)) {
            auto first = line.find('\t');
            if (first == line.npos) break;
            previous += line.substr(0, line.find('\t', first + 1)) + "\n";
        }
        if (in.eof() && previous == manifest && std::all_of(files.begin(), files.end(), [&](auto& f) {
            auto backup = copies.back() / "E" / f;
            return Plain(backup) && fs::is_regular_file(backup) && SameBytes(backup, src / f);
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
        FinishSnapshot(tmp, dest / ("session-" + id));
    } catch (...) {
        std::error_code ec;
        fs::remove_all(tmp, ec);
        throw;
    }
    // Prune only our own completed snapshots after the new one is committed.
    for (size_t i = 0; i + 5 <= copies.size(); ++i) fs::remove_all(copies[i]);
}

// The mods that mods/active.txt lists, a folder in `mods` on each line, the first one wins. A line that is no such folder
// is left out and told in `skipped`: the list must never keep the game from starting, nor load from anywhere else.
inline std::vector<std::string> ActiveMods(const fs::path& mods, const std::string& list, std::vector<std::string>& skipped) {
    std::vector<std::string> found;
    std::istringstream in(list);
    for (std::string line; std::getline(in, line);) {
        const auto first = line.find_first_not_of(" \t\r"), last = line.find_last_not_of(" \t\r");
        if (first == line.npos || line[first] == '#') continue;
        line = line.substr(first, last - first + 1);
        std::error_code ec;
        auto folder = fs::u8path(line).lexically_normal();
        if (!folder.has_filename()) folder = folder.parent_path();
        if (folder.empty() || folder == "." || folder.has_root_path() || *folder.begin() == "..")
            skipped.push_back(line + ": not a folder in mods");
        else if (!fs::is_directory(mods / folder, ec))
            skipped.push_back(line + ": no such folder in mods");
        else if (std::any_of(found.begin(), found.end(), [&](auto& f) { return fs::equivalent(fs::u8path(f), mods / folder, ec); }))
            skipped.push_back(line + ": already in the list");
        else found.push_back(Utf8(mods / folder));
    }
    return found;
}

// Keeps the newest crash reports, each a .txt and a .dmp file: name.2026.12.29_18.13.33_33312
inline void PruneCrashes(const fs::path& dir, const std::wstring& name, size_t keep) {
    std::error_code ec;
    std::set<std::wstring> reports;
    auto report = [&](const fs::path& file) {
        const auto stem = file.stem().wstring(), type = file.extension().wstring();
        const bool ours = stem.starts_with(name + L".") && stem.size() > name.size() + 20 && (type == L".txt" || type == L".dmp") &&
                          stem.find_first_not_of(L"0123456789._", name.size()) == stem.npos;
        return ours ? stem : std::wstring();
    };
    std::vector<fs::path> files;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (auto stem = report(it->path()); !stem.empty()) files.push_back(it->path()), reports.insert(stem);
    if (reports.size() <= keep) return;
    const auto oldest = *std::next(reports.begin(), ptrdiff_t(reports.size() - keep));  // the date sorts them
    for (auto& file : files)
        if (report(file) < oldest) fs::remove(file, ec);
}

struct CaseLess {
    bool operator()(const std::wstring& a, const std::wstring& b) const {
        return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    }
};

// Read only the two string fields written by the prompt builder. Never open a
// path from metadata: compare the actual active providers in load order.
inline std::string Field(std::string_view object, std::string_view name) {
    auto k = object.find(name);
    if (k == object.npos) return {};
    auto pos = object.find_first_not_of(" \n\r\t", k + name.size());
    if (pos == object.npos || object[pos] != ':') return {};
    pos = object.find_first_not_of(" \n\r\t", pos + 1);
    if (pos == object.npos || object[pos] != '"') return {};
    std::string value;
    while (++pos < object.size()) {
        if (object[pos] == '"') return value;
        if (object[pos] == '\\' && ++pos == object.size()) break;
        value += object[pos];
    }
    return {};
}

inline unsigned CheckSources(const std::vector<std::string>& dirs, std::ostream& out) {
    unsigned warnings = 0;
    out << "\nCombined archives\n";
    for (auto stem : {"fe", "ig"}) {
        std::string file = std::string(stem) + ".viv";
        auto relative = fs::path("data/aptanims") / file;
        auto index = relative;
        index.replace_extension(".bh");
        std::vector<fs::path> providers;
        fs::path header;
        for (auto& d : dirs) {
            auto root = fs::u8path(d);
            if (fs::is_regular_file(root / relative)) providers.push_back(root);
            if (header.empty() && fs::is_regular_file(root / index)) header = root;
        }
        auto warn = [&](const std::string& reason) {
            out << "WARNING " << file << " - " << reason << '\n';
            ++warnings;
        };
        if ((!providers.empty() && header != providers.front()) || (providers.empty() && !header.empty()))
            warn("archive and .bh index have different providers");
        for (auto& owner : providers) {
            auto path = owner / "prompts.json";
            if (!fs::is_regular_file(path)) continue;
            if (fs::file_size(path) > 4 * 1024 * 1024) { warn("oversized prompts.json"); continue; }
            std::ifstream in(path);
            std::string json((std::istreambuf_iterator<char>(in)), {});
            auto key = json.find("\"" + file + "\"");
            if (key == json.npos) { warn("missing source metadata"); continue; }
            auto object = std::string_view(json).substr(key, json.find('}', key) - key);
            auto expected = Field(object, "\"base_hash\"");
            auto source = Field(object, "\"source\"");
            if (expected.size() != 64 || source.empty()) { warn("invalid source metadata"); continue; }
            if (owner != providers.front()) warn(Utf8(owner.filename()) + " is shadowed by " + Utf8(providers.front().filename()));
            auto name = fs::u8path(source).parent_path().parent_path().parent_path().filename();
            fs::path base;
            for (auto& candidate : providers) {
                if (candidate == owner) continue;
                if (candidate.filename() == name) { base = candidate; break; }
                if (base.empty()) base = candidate;
            }
            // Older combined HUD packs recorded the now built-in text pack.
            if (base.empty() && file == "ig.viv" && name == "HD Text 4x" &&
                expected == "9b3fc1f23488a23ed7f6f92e60212f9604e102634d7a022c03c2bc85b79c90db") {
                out << "OK ig.viv includes the 4x text layout\n";
                continue;
            }
            if (base.empty()) { warn("source inactive or missing: " + Utf8(name)); continue; }
            auto actual = remade::Sha256(base / relative);
            if (actual.empty()) warn("cannot read " + Utf8(base.filename()));
            else if (actual != expected)
                warn("source changed: " + Utf8(base.filename()) + ". Rebuild " + Utf8(owner.filename()));
            else out << "OK " << file << " matches " << Utf8(base.filename()) << '\n';
        }
    }
    return warnings;
}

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

// The last crash among the kept logs (prefix.1.log, the newest, to prefix.3.log), as lines for the new log. Players start
// the game again before they send its log, and the crash is then only in an older one. Copied lines begin with "| ", so a
// later start never takes them for a crash of its own.
inline std::vector<std::string> LastCrash(const fs::path& logs, const std::string& prefix, const fs::path& dumps) {
    constexpr size_t kBefore = 40, kAfter = 400;
    std::error_code ec;
    for (int i = 1; i <= 3; ++i) {
        auto name = prefix + "." + std::to_string(i) + ".log";
        std::ifstream in(logs / name);
        std::string line, session;
        std::deque<std::string> found;
        bool crashed = false;
        for (size_t after = 0; after < kAfter && std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (session.empty()) session = line;
            if (!crashed) {
                auto text = line.find("] ");
                crashed = text != line.npos && (!line.compare(text + 2, 17, "error: exception ") ||
                                                !line.compare(text + 2, 13, "error: abort "));
                if (!crashed && found.size() == kBefore) found.pop_front();
            }
            after += crashed;
            found.push_back(line);
        }
        if (!crashed) continue;
        std::vector<std::string> out{"Last crash, copied from " + name + ":"};
        if (found.front() != session) out.push_back("| " + session);
        for (auto& l : found) out.push_back("| " + l);
        // The summary is written just before the log's last lines.
        auto ended = fs::last_write_time(logs / name, ec);
        fs::path summary;
        auto nearest = fs::file_time_type::duration(std::chrono::minutes(2));
        if (!ec)
            for (fs::directory_iterator it(dumps, ec), end; !ec && it != end; it.increment(ec)) {
                std::error_code skip;
                if (it->path().extension() != ".txt") continue;
                auto written = it->last_write_time(skip);
                if (skip) continue;
                auto apart = written > ended ? written - ended : ended - written;
                if (apart < nearest) {
                    nearest = apart;
                    summary = it->path();
                }
            }
        if (!summary.empty()) {
            out.push_back("Summary, CrashDumps/" + Utf8(summary.filename()) + ":");
            std::ifstream text(summary);
            for (int n = 0; n < 60 && std::getline(text, line); ++n) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                out.push_back("| " + line);
            }
        }
        out.push_back("End of the last crash");
        return out;
    }
    return {};
}
} // namespace maintenance
