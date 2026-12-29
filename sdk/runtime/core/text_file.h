#pragma once
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <windows.h>

namespace text {

// A file a player edits, as UTF-8 whatever the editor saved: UTF-8 with or without the mark at its start, UTF-16, or the
// code page of Windows' own language, as older editors do. Nothing when it cannot be read.
inline std::optional<std::string> Read(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::string bytes((std::istreambuf_iterator<char>(in)), {});
    if (in.bad()) return {};
    if (bytes.starts_with("\xEF\xBB\xBF")) return bytes.substr(3);
    std::wstring wide;
    if (bytes.starts_with("\xFF\xFE")) {
        wide.resize((bytes.size() - 2) / 2);
        std::memcpy(wide.data(), bytes.data() + 2, wide.size() * 2);
    } else {
        const int size = int(bytes.size());
        if (!size || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), size, nullptr, 0)) return bytes;
        // not CP_ACP: this program's manifest makes that UTF-8
        DWORD page = 0;
        GetLocaleInfoEx(LOCALE_NAME_SYSTEM_DEFAULT, LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER,
                        reinterpret_cast<wchar_t*>(&page), sizeof(page) / sizeof(wchar_t));
        if (!page) page = 1252;
        wide.resize(bytes.size());
        wide.resize(size_t(MultiByteToWideChar(page, 0, bytes.data(), size, wide.data(), size)));
    }
    bytes.resize(wide.size() * 3);
    bytes.resize(size_t(WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), bytes.data(), int(bytes.size()),
                                            nullptr, nullptr)));
    return bytes;
}

}  // namespace text
