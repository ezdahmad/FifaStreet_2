// Keep the build identity outside compiler/ so removing build tools or copying
// a known EXE/DLL pair does not invalidate the cache. This is a freshness check.
fs::path IdentityFile(const Image& image) { return CacheDir() / (image.exe + L".build-id"); }

std::string FileIdentity(const fs::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in || in.tellg() <= 0) return {};
    std::vector<uint8_t> bytes(static_cast<size_t>(in.tellg()));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) return {};
    return Sha1(bytes);
}

bool StampFor(const Image& image, const std::vector<uint8_t>& xbe, std::string& stamp) {
    auto exe = FileIdentity(ExeDir() / (image.exe + L".exe"));
    if (exe.empty()) return false;
    stamp = exe + " " + Sha1(xbe);
    return true;
}

bool SaveIdentity(const Target& target, const fs::path& source) {
    auto dll = FileIdentity(source);
    if (dll.empty()) return false;
    auto path = IdentityFile(*target.image);
    auto tmp = path;
    tmp += L".tmp";
    std::ofstream out(tmp, std::ios::trunc);
    out << target.stamp << " " << dll << "\n";
    out.close();
    return out && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

bool Current(const Target& target) {
    const auto& image = *target.image;
    std::ifstream in(IdentityFile(image));
    if (in) {
        std::string line;
        auto dll = FileIdentity(CodeDll(image));
        return !dll.empty() && std::getline(in, line) && line == target.stamp + " " + dll;
    }
    return false;
}

// The build mutex covers linking and publishing. The marker is written first:
// interruption leaves either the old pair or a mismatch that forces a rebuild.
bool InstallLinked(const Target& target, const fs::path& staged) {
    auto live = CodeDll(*target.image);
    auto marker = IdentityFile(*target.image);
    auto old = marker;
    old += L".previous";
    std::error_code ec;
    bool had = fs::exists(marker, ec);
    if (ec || (had && !CopyFileW(marker.c_str(), old.c_str(), FALSE))) return false;
    bool saved = SaveIdentity(target, staged);
    if (saved && !MoveFileExW(staged.c_str(), live.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        if (had) MoveFileExW(old.c_str(), marker.c_str(), MOVEFILE_REPLACE_EXISTING);
        else DeleteFileW(marker.c_str());
        return false;
    }
    if (had) DeleteFileW(old.c_str());
    return saved;
}
