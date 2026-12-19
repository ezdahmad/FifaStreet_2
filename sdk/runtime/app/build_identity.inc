// Keep the build identity outside compiler/ so removing build tools or copying
// a known EXE/DLL pair does not invalidate the cache. This is a freshness check.
fs::path IdentityFile(const Image& image) { return ExeDir() / (image.exe + L".build-id"); }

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

bool SaveIdentity(const Target& target) {
    auto dll = FileIdentity(CodeDll(*target.image));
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
    // Legacy build.bat or portable distributions have no identity yet.
    std::error_code ec;
    auto built = fs::last_write_time(CodeDll(image), ec);
    if (ec) return false;
    auto linked = fs::last_write_time(ExeDir() / (image.exe + L".exe"), ec);
    if (ec) return false;
    std::ifstream old(WorkDir(image) / "built.txt");
    if (old) {
        WIN32_FILE_ATTRIBUTE_DATA data{};
        auto path = ExeDir() / (image.exe + L".exe");
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return false;
        uint64_t size = (uint64_t(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
        uint64_t time = (uint64_t(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime;
        std::string line;
        if (!std::getline(old, line) || line != std::to_string(size) + " " + std::to_string(time) + " " + Sha1(target.xbe))
            return false;
    } else if (built <= linked) {
        return false;
    }
    if (!SaveIdentity(target)) LOGE("Game code: could not persist legacy build identity");
    return true;
}
