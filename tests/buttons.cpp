// The button icons' positions in the menus: known ones move once, anything else stays.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "game/buttons.inc"

static void Check(bool ok, const char* what) {
    if (!ok) { std::printf("FAILED: %s\n", what); std::exit(1); }
}
static std::vector<uint8_t> Archive(const char* movie, uint32_t size, uint32_t at, float x, float y) {
    std::vector<uint8_t> a(128 + size + 64);
    std::memcpy(a.data(), "BIGF", 4);
    auto be = [&](unsigned p, uint32_t v) { for (int i = 0; i < 4; ++i) a[p + i] = uint8_t(v >> (24 - 8 * i)); };
    be(16, 128); be(20, size);
    std::memcpy(a.data() + 24, movie, std::strlen(movie) + 1);
    const uint32_t type = 3; const float m[6] = {1, 0, 0, 1, x, y};
    std::memcpy(a.data() + 128 + at - 32, &type, 4);
    std::memcpy(a.data() + 128 + at - 16, m, sizeof(m));
    return a;
}
static void Place(const std::vector<uint8_t>& a, uint32_t at, float (&out)[2]) { std::memcpy(out, a.data() + 128 + at, 8); }

int main() {
    float v[2];
    for (auto& p : kButtonPlaces) {
        auto a = Archive(p.movie, p.size, p.at, p.fromX, p.fromY);
        Check(AlignButtons(a.data(), uint32_t(a.size())) == 1, p.movie);
        Place(a, p.at, v);
        Check(v[0] == p.toX && v[1] == p.toY, "new position");
        const auto once = a;
        Check(AlignButtons(a.data(), uint32_t(a.size())) == 0 && a == once, "a second pass changes nothing");
        for (auto other : {Archive(p.movie, p.size, p.at, p.fromX + 1, p.fromY), Archive(p.movie, p.size + 4, p.at, p.fromX, p.fromY),
                           Archive("f_MAIN_i_0100.apt", p.size, p.at, p.fromX, p.fromY)}) {
            const auto before = other;
            Check(AlignButtons(other.data(), uint32_t(other.size())) == 0 && other == before, "a different layout stays");
        }
        auto cut = Archive(p.movie, p.size, p.at, p.fromX, p.fromY);
        Check(AlignButtons(cut.data(), 128 + p.size - 1) == 0 && AlignButtons(cut.data(), 32) == 0, "a cut file stays");
    }
    std::puts("buttons: ok");
}
