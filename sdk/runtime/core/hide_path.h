#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>

namespace logx {

// Players post their logs in public, and the path of their Windows folder holds their name. Every `folder` in the text
// becomes `name`. In place and without memory of its own, as a crash report comes through here too. size: of the buffer,
// what no longer fits is cut.
inline void HidePath(char* text, size_t size, const std::string& folder, const char* name) {
    if (folder.empty()) return;
    auto plain = [](char c) { return c == '/' ? '\\' : c >= 'A' && c <= 'Z' ? char(c + 32) : c; };
    const size_t with = std::strlen(name);
    size_t length = std::strlen(text);
    for (size_t at = 0; at + folder.size() <= length;) {
        size_t n = 0;
        while (n < folder.size() && plain(text[at + n]) == plain(folder[n])) ++n;
        const char next = n < folder.size() ? '_' : text[at + n];
        if (next == '_' || next == '-' || next < 0 || std::isalnum(uint8_t(next))) {  // no match, or a longer name
            ++at;
            continue;
        }
        if (at + with >= size) return;
        const size_t rest = std::min(length - at - n, size - 1 - at - with);
        std::memmove(text + at + with, text + at + n, rest);
        std::memcpy(text + at, name, with);
        length = at + with + rest;
        text[length] = 0;
        at += with;
    }
}

}  // namespace logx
