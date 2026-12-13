// The harness's private temporary directory (see test_harness.hpp), kept out
// of the header so <filesystem> is compiled once for every test binary.

#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

#include "test_harness.hpp"

namespace keyumi::test {

std::string enter_private_temp_directory(const char* suite) {
    namespace fs = std::filesystem;
#if defined(_WIN32)
    const int process = _getpid();
#else
    const int process = static_cast<int>(getpid());
#endif
    std::error_code error;
    const fs::path base = fs::temp_directory_path(error);
    if (error) return {};
    const fs::path path = base / ("keyumi-" + std::string(suite) + "-" + std::to_string(process));
    // Left behind by a process that died with this one's number.
    fs::remove_all(path, error);
    if (!fs::create_directories(path, error) || error) return {};
#if defined(_WIN32)
    _putenv_s("TMP", path.string().c_str());
    _putenv_s("TEMP", path.string().c_str());
#else
    setenv("TMPDIR", path.c_str(), 1);
#endif
    return path.string();
}

void leave_private_temp_directory(const std::string& path) {
    std::error_code error;
    if (!path.empty()) std::filesystem::remove_all(path, error);
}

}  // namespace keyumi::test
