// Serialize host mutations against the final snapshot. Never take a guest
// object/handle lock while holding this mutex.
std::recursive_mutex g_mutation;
std::atomic<bool> g_write_failed{false};

uint32_t WriteFailure(int error) {
    g_write_failed = true;
    LOGE("files: host write failed (errno %d), skipping exit snapshot", error);
    return error == ENOSPC ? 0xC000007F : 0xC0000185;
}

// Caller owns the file lock and mutation barrier.
uint32_t FlushHost(FILE* fp, bool& dirty) {
    if (std::fflush(fp)) return WriteFailure(errno);
    if (!dirty) return kSuccess;
#ifdef _WIN32
    int result = _commit(_fileno(fp));
#else
    int result = fsync(fileno(fp));
#endif
    if (result) return WriteFailure(errno);
    dirty = false;
    return kSuccess;
}

bool CanSnapshot() { return !g_write_failed.load(); }
