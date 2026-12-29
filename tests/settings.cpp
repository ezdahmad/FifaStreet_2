// Settings files as players leave them: one bad line must not cost the others.
#undef NDEBUG
#include <cassert>
#include <cstdio>

#include "app/settings_file.h"
#include "core/text_file.h"

using Lines = std::vector<std::string>;

int main() {
    Lines bad;
    auto read = [&](const std::string& text) {
        bad.clear();
        return app::ParseSettings(text, bad);
    };
    auto t = read("width = 1920\r\nvsync = true\r\n\r\n[keys]\r\nup = \"up\"\r\n");
    assert(bad.empty() && t["width"].value_or(0) == 1920 && t["vsync"].value_or(false) && t["keys"]["up"].value_or(std::string()) == "up");
    assert(read("").empty() && bad.empty() && read("\n\n# nothing\n").empty() && bad.empty());
    // a value without quotes, a line without a value, a key given twice, a string without an end
    t = read("width = 1920\nlanguage = english\nvsync\nvolume = 70\nvolume = 80\nanti_aliasing = \"msaa8\nmouse = false\n");
    assert((bad == Lines{"2: language = english", "3: vsync", "5: volume = 80", "6: anti_aliasing = \"msaa8"}));
    assert(t["width"].value_or(0) == 1920 && t["volume"].value_or(0) == 70 && !t["mouse"].value_or(true) && !t.contains("language"));
    // the last line, with and without empty ones after it
    for (auto end : {"", "\n", "\n\n  \n"}) {
        t = read(std::string("width = 1920\nheight = ") + end);
        assert(bad == Lines{"2: height = "} && t["width"].value_or(0) == 1920);
    }
    // a Windows path as people type it
    t = read("game_path = \"D:\\Games\\FIFA Street 2.iso\"\nvolume = 70\n");
    assert(bad.empty() && t["game_path"].value_or(std::string()) == "D:\\Games\\FIFA Street 2.iso" && t["volume"].value_or(0) == 70);
    // a bad heading takes its section with it, not into the one before
    t = read("[buttons]\na = \"a\"\n[keys\na = \"k\"\nb = \"l\"\n[other]\nc = 1\n");
    assert(bad == Lines{"3: [keys"} && t["buttons"]["a"].value_or(std::string()) == "a" && !t["buttons"].as_table()->contains("b"));
    assert(t["other"]["c"].value_or(0) == 1);
    // something else entirely
    std::string junk;
    for (int i = 0; i < 5000; ++i) junk += "PK\x03\x04 junk " + std::to_string(i) + "\n";
    assert(read(junk).empty() && bad.size() == app::kMostBadLines);

    // what editors save
    auto file = [](const std::string& bytes) {
        std::ofstream("settings.toml", std::ios::binary) << bytes;
        return text::Read("settings.toml");
    };
    assert(file("width = 1").value() == "width = 1" && file("").value().empty() && file("\xEF\xBB\xBFwidth = 1").value() == "width = 1");
    assert(file(std::string("\xFF\xFEw\0 \0=\0 \0\xE9\0", 12)).value() == "w = \xC3\xA9");
    assert(file("\xC3\xA9").value() == "\xC3\xA9");
    const auto old = file("path = '\xE9'").value();  // the code page of Windows' language decides what letter this is
    assert(old.starts_with("path = '") && old.ends_with("'") && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, old.data(), int(old.size()), nullptr, 0));
    assert(!text::Read("no such file") && !text::Read("."));
    puts("Settings with bad lines, paths and encodings passed");
}
