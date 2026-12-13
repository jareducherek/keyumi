#include "paths.hpp"

#include <filesystem>

#include "raylib.h"

namespace keyumi::client {
namespace {

bool exists(const std::string& path) { return FileExists(path.c_str()) || DirectoryExists(path.c_str()); }

// Where the executable is, and the macOS app's Resources beside it.
std::string beside_executable(const std::string& relative) {
    const char* directory = GetApplicationDirectory();
    if (directory == nullptr || *directory == '\0') return {};
    const std::filesystem::path base(directory);
    for (const auto& candidate : {base / relative, base / ".." / "Resources" / relative}) {
        if (exists(candidate.string())) return candidate.lexically_normal().string();
    }
    return {};
}

}  // namespace

std::string data_path(const std::string& relative) {
    // A packaged copy reads its own files wherever it was started from, even
    // a directory that happens to hold others by the same names.
    const bool packaged = running_packaged();
    if (packaged) {
        if (std::string bundled = beside_executable(relative); !bundled.empty()) return bundled;
    }
    if (exists(relative)) return relative;
    if (!packaged) {
        if (std::string beside = beside_executable(relative); !beside.empty()) return beside;
        // Only a build in a checkout falls back on the tree it was built
        // from: a packaged copy missing a file should show it, not quietly
        // read the build machine's.
        const std::string source = std::string(KEYUMI_SOURCE_DIR) + "/" + relative;
        if (exists(source)) return source;
    }
    return relative;
}

// A build in a checkout has no config beside it; a packaged copy does, or
// in its app's Resources. Which one this is cannot change while it runs.
bool running_packaged() {
    static const bool packaged = !beside_executable("config").empty();
    return packaged;
}

}  // namespace keyumi::client
