// The file the built shaders are kept in: damage of any kind costs at most the records behind it.
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <fstream>
#include <string>

#include "gpu/record_file.h"

using gpu::RecordFile;
namespace fs = std::filesystem;
using List = std::vector<std::string>;

static List Open(RecordFile& f, const fs::path& p, uint64_t layout = 1, uint64_t limit = 1 << 20) {
    List out;
    f.Open(p, layout, limit, [&](uint32_t type, const uint8_t* d, uint32_t n) {
        out.push_back(std::to_string(type) + std::string(reinterpret_cast<const char*>(d), n));
    });
    return out;
}
static std::string Bytes(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}
static void Write(const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary | std::ios::trunc) << s; }
static bool Add(RecordFile& f, uint32_t t, const std::string& s) { return f.Add(t, s.data(), uint32_t(s.size())); }

int main() {
    const fs::path p = fs::absolute("records.bin");
    fs::remove(p);
    const List all{"1alpha", "2", "3gamma"};
    {
        RecordFile f;
        assert(Open(f, p).empty() && f.writable());
        assert(Add(f, 1, "alpha") && Add(f, 2, "") && Add(f, 3, "gamma"));
        // a second copy of the game reads what is there and writes nothing
        RecordFile second;
        assert(Open(second, p) == all && !second.writable() && !Add(second, 4, "x"));
    }
    const std::string good = Bytes(p);
    // cut anywhere, or with any byte changed: only whole good records come back, and new ones can follow
    for (size_t i = 0; i < good.size() * 2; i++) {
        std::string s = good;
        if (i < good.size()) s.resize(i);
        else s[i - good.size()] ^= 0x41;
        Write(p, s);
        size_t kept;
        {
            RecordFile f;
            List got = Open(f, p);
            kept = got.size();
            assert(kept < all.size());
            for (size_t k = 0; k < kept; k++) assert(got[k] == all[k]);
            assert(Add(f, 9, "new"));
        }
        RecordFile f;
        List got = Open(f, p);
        assert(got.size() == kept + 1 && got.back() == "9new");
    }
    // garbage behind good records
    Write(p, good + std::string(40, '\xFF'));
    { RecordFile f; assert(Open(f, p) == all && Add(f, 9, "new")); }
    { RecordFile f; assert(Open(f, p).size() == 4); }
    // another layout, or a file past its limit, starts again
    { RecordFile f; assert(Open(f, p, 2).empty() && Add(f, 1, "a")); }
    { RecordFile f; assert(Open(f, p, 2).size() == 1); }
    Write(p, good + std::string(5000, 'x'));
    { RecordFile f; assert(Open(f, p, 1, 4096).empty() && Add(f, 1, "a") && !Add(f, 1, std::string(5000, 'x')) && Add(f, 1, "b")); }
    { RecordFile f; assert(Open(f, p, 1, 4096).size() == 2); }
    // no folder: nothing kept, nothing breaks
    { RecordFile f; assert(Open(f, fs::absolute("missing") / "x.bin").empty() && !f.writable() && !Add(f, 1, "a")); }
    fs::remove(p);
    std::puts("records OK");
}
