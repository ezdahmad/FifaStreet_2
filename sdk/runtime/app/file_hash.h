#pragma once
#include <filesystem>
#include <fstream>
#include <windows.h>
#include <wincrypt.h>

namespace remade {
inline std::string Sha256(const std::filesystem::path& file) {
    std::ifstream input(file, std::ios::binary);
    if (!input) return {};
    HCRYPTPROV provider = 0;
    HCRYPTHASH hash = 0;
    if (!CryptAcquireContextW(&provider, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) return {};
    bool ok = CryptCreateHash(provider, CALG_SHA_256, 0, 0, &hash);
    BYTE buffer[32768];
    while (ok && input) {
        input.read(reinterpret_cast<char*>(buffer), sizeof buffer);
        if (input.gcount()) ok = CryptHashData(hash, buffer, DWORD(input.gcount()), 0);
    }
    BYTE result[32];
    DWORD len = sizeof result;
    ok = ok && input.eof() && !input.bad() && CryptGetHashParam(hash, HP_HASHVAL, result, &len, 0);
    if (hash) CryptDestroyHash(hash);
    CryptReleaseContext(provider, 0);
    if (!ok || len != sizeof result) return {};
    std::string hex;
    for (BYTE byte : result) {
        hex += "0123456789abcdef"[byte >> 4];
        hex += "0123456789abcdef"[byte & 15];
    }
    return hex;
}
} // namespace remade
