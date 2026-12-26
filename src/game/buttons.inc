// Button icons and the text next to them. The shared "Help Button" of the USA
// menus places one text field for all icons, but the icons themselves sit up
// to three units apart and lower than the text. Give every icon the same right
// edge and middle as A, and move the text to that line. The game draws text on
// whole units only and drops the rest, so the text's height is set to be right
// on average: at most half a unit off on any screen. Only the positions
// that the game or the texture pack is known to use are changed, so a mod with
// its own layout stays as it is.
struct ButtonPlace {
    const char* movie;
    uint32_t size, at;  // the movie's length and the place of x, y in it
    float fromX, fromY, toX, toY;
};
static constexpr ButtonPlace kButtonPlaces[] = {
    {"CommonComponents.apt", 78209, 46128, 26.6f, 1.6f, 28.7f, 2.88f},  // the text
    {"xbox_B.apt", 312, 216, 16.3f, 13.8f, 15.95f, 13.86f},
    {"xbox_X.apt", 312, 216, 13.4f, 13.9f, 15.93f, 13.9f},
    {"xbox_Y.apt", 312, 216, 13.4f, 13.85f, 15.93f, 13.85f},
    {"xbox_Start.apt", 312, 216, 18.9f, 14.9f, 19.8f, 16.5f},    // the game's icon
    {"xbox_Start.apt", 312, 216, 15.6f, 14.9f, 16.8f, 14.15f},   // HD Texture Mod up to 2.2.0
    {"xbox_L1.apt", 1206, 444, 14.f, 14.f, 16.1f, 14.f},
    {"xbox_L1.apt", 1206, 532, 0.f, 0.f, 2.1f, 0.f},             // the other languages' letters
    {"xbox_R1.apt", 910, 316, 14.f, 14.f, 16.1f, 14.f},
    {"xbox_R1.apt", 910, 404, 0.f, 0.f, 2.1f, 0.f},
    {"xbox_LStick.apt", 1094, 404, 0.f, 0.f, .7f, .86f},
    {"xbox_RStick.apt", 798, 276, 0.f, 0.f, .7f, .86f},
};

// Returns how many positions it changed. available is the space before the
// constants, as for the other menu edits.
static unsigned AlignButtons(uint8_t* archive, uint32_t available) {
    auto be32 = [](const uint8_t* b) {
        return uint32_t(b[0]) << 24 | uint32_t(b[1]) << 16 | uint32_t(b[2]) << 8 | b[3];
    };
    if (available < 64 || std::memcmp(archive, "BIGF", 4)) return 0;
    const uint32_t offset = be32(archive + 16), size = be32(archive + 20);
    if ((offset != 128 && offset != 256) || available < offset || size > available - offset) return 0;
    unsigned changed = 0;
    for (auto& p : kButtonPlaces) {
        if (size != p.size || std::memcmp(archive + 24, p.movie, std::strlen(p.movie) + 1)) continue;
        auto* place = archive + offset + p.at;
        // A placed object: its type, and an unrotated matrix before the position.
        uint32_t type;
        float shear[2], now[2];
        std::memcpy(&type, place - 32, 4);
        std::memcpy(shear, place - 12, sizeof(shear));
        std::memcpy(now, place, sizeof(now));
        if (type != 3 || shear[0] != 0.f || shear[1] != 0.f || now[0] != p.fromX || now[1] != p.fromY) continue;
        const float to[2] = {p.toX, p.toY};
        std::memcpy(place, to, sizeof(to));
        ++changed;
    }
    return changed;
}
