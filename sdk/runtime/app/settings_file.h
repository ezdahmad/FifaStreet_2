#pragma once
#include <algorithm>
#include <string>
#include <vector>

#include <toml++/toml.hpp>

namespace app {

constexpr size_t kMostBadLines = 50;  // with that many it is no settings file, and nothing of it is used

// The settings file, which players edit by hand. TOML refuses all of a file for one bad line. Here only that line is left
// out, or the whole section under a bad [heading], and told in `bad` as "12: language = english".
inline toml::table ParseSettings(const std::string& text, std::vector<std::string>& bad) {
    std::vector<std::string> lines(1);
    for (char c : text) {
        if (c == '\n') lines.emplace_back();
        else if (c != '\r') lines.back() += c;
    }
    auto blank = [](const std::string& l) { return l.find_first_not_of(" \t") == l.npos; };
    auto heading = [](const std::string& l) {
        const auto first = l.find_first_not_of(" \t");
        return first != l.npos && l[first] == '[';
    };
    while (bad.size() < kMostBadLines) {
        std::string whole;
        for (auto& l : lines) whole += l + '\n';
        try {
            return toml::parse(whole);
        } catch (const toml::parse_error& e) {
            // an error at the end of the file belongs to the last line with something on it
            size_t at = std::clamp<size_t>(e.source().begin.line, 1, lines.size()) - 1;
            while (at && blank(lines[at])) --at;
            std::string& line = lines[at];
            if (blank(line)) break;
            // A Windows path in double quotes: there a backslash means something else, in single quotes it does not.
            if (std::count(line.begin(), line.end(), '"') == 2 && line.find('\\') != line.npos && line.find('\'') == line.npos) {
                std::replace(line.begin(), line.end(), '"', '\'');
                continue;
            }
            bad.push_back(std::to_string(at + 1) + ": " + line);
            const bool section = heading(line);
            line.clear();
            for (size_t i = at + 1; section && i < lines.size() && !heading(lines[i]); ++i) lines[i].clear();
        }
    }
    return {};
}

}  // namespace app
