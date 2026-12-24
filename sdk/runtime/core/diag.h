#pragma once
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <filesystem>

// diagnostics switched on by environment variables, read once
namespace diag {

// XBE_PERF set: perf log lines once a second and the read-backs named
inline bool Perf() {
    static const bool on = std::getenv("XBE_PERF") != nullptr;
    return on;
}

// XBE_CAPTURE_DIR: where F3 saves a frame, empty: F3 does not capture
inline const std::filesystem::path& CaptureDir() {
    static const std::filesystem::path dir = [] {
#ifdef _WIN32
        const wchar_t* v = _wgetenv(L"XBE_CAPTURE_DIR");
#else
        const char* v = std::getenv("XBE_CAPTURE_DIR");
#endif
        return v ? std::filesystem::path(v) : std::filesystem::path();
    }();
    return dir;
}

// BREXTREME: counts for the log, so a hitch says what happened in it: taken and zeroed once a title frame (d3d8.cpp)
inline std::atomic<uint32_t> g_files_opened{0};  // files the game opened (kernel/files.cpp)
inline std::atomic<uint32_t> g_shaders_made{0};  // shaders compiled on the spot, not found in the shader cache
inline std::atomic<uint64_t> g_frame_draws{0};   // draws of the title's last frame (render_thread.cpp)

}  // namespace diag
