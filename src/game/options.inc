// Fifth row of the USA Options movie. As with Exit, work before relocation
// and keep both the constant pool and the total movie size intact.
static void DisplayRow(uint8_t* archive, uint32_t available) {
    if (available < 0x80 + 0x1cad || std::memcmp(archive, "BIGF", 4) ||
        std::memcmp(archive+24, "f_MAIN_i_0300.apt",18)) return;
    auto be32 = [](const uint8_t* b) {
        return uint32_t(b[0])<<24 | uint32_t(b[1])<<16 | uint32_t(b[2])<<8 | b[3];
    };
    if (be32(archive+20)!=0x1cad || be32(archive+42)!=available || be32(archive+46)!=0x6b9) return;
    unsigned offset = be32(archive+16);
    if ((offset!=128 && offset!=256) ||
        available < offset + 0x1cad) return;
    auto* a = archive+offset;
    if (app::Sha1({a,a+0x1cad})!="ff1d78188807f8594a97c108cb8543c84fbaf4e8" ||
        app::Sha1({archive+available,archive+available+0x6b9})!="611df3a207c2f528470396f14a5c1e7a14cd1330") {
        LOGR("Options: unknown movie, use F11");
        return;
    }
    auto put=[a](unsigned pos,uint32_t value){std::memcpy(a+pos,&value,4);};
    // Xbox normally hides the language row. Keep its list navigation.
    a[0x1348]=0x73;
    a[0x134d]=5;
    std::memcpy(a+0x1c84,"Display & Graphics",19);
    // Share cp_label / cp_bDynamicLabel strings, freeing 32 and 20 bytes.
    put(0x1a64,0x1bf0); put(0x1a70,0x1bd0); put(0x1a80,0x1bf0);
    std::memcpy(a+0x1bbc,"FSCommand:Display",18);
    std::memcpy(a+0x1b90,a+0x12c0,32);
    put(0x794,0x1b90);
    // Make room before Click's normal next-screen call. All jumps across
    // the new branch and the enclosing function size grow by its length.
    constexpr uint8_t open[]={
        0xae,17,0xb5,4,0x49,0x12,0x9d,0,16,0,0,0,
        0xa1,0,0,0,0xbc,0x1b,0,0,0x70,0x9a,0x99,0,30,0,0,0
    };
    constexpr unsigned n=sizeof(open);
    put(0x79c,0x12e0-n); put(0x7a4,0x137c-n); put(0x7ac,0x13c0-n);
    put(0x13e0,0xe6+n); put(0x1428,0xa6+n);
    put(0x1498,0x36+n); put(0x14b0,0x1e+n);
    std::memmove(a+0x12e0-n,a+0x12e0,0x14b4-0x12e0);
    std::memcpy(a+0x14b4-n,open,n);
    LOGR("Options: Display & Graphics ready");
}
