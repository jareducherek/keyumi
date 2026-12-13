#include "keyumi/file_io.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#endif

namespace keyumi {
namespace fs = std::filesystem;
namespace {

// A temporary file is named for the file, this process, and a count, so two
// writes of one file, in this copy of the game or another, never share one.
std::atomic<unsigned> g_temporaries{0};

fs::path temporary_beside(const fs::path& file) {
#if defined(_WIN32)
    const unsigned long process = GetCurrentProcessId();
#else
    const long process = static_cast<long>(::getpid());
#endif
    fs::path temporary = file;
    temporary += ".tmp-" + std::to_string(process) + "-" + std::to_string(g_temporaries.fetch_add(1));
    return temporary;
}

void make_parent(const fs::path& file) {
    std::error_code ignored;
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ignored);
}

#if defined(_WIN32)

std::string last_error() { return std::system_category().message(static_cast<int>(GetLastError())); }

bool write_all(HANDLE handle, std::string_view contents) {
    while (!contents.empty()) {
        const auto chunk = static_cast<DWORD>(std::min<std::size_t>(contents.size(), std::size_t{1} << 30));
        DWORD wrote = 0;
        if (WriteFile(handle, contents.data(), chunk, &wrote, nullptr) == 0 || wrote == 0) return false;
        contents.remove_prefix(wrote);
    }
    return true;
}

#else

std::string last_error() { return std::strerror(errno); }

// One write, unless the system takes less than all of it.
bool write_all(int handle, std::string_view contents) {
    while (!contents.empty()) {
        const ssize_t wrote = ::write(handle, contents.data(), contents.size());
        if (wrote < 0 && errno == EINTR) continue;
        if (wrote <= 0) return false;
        contents.remove_prefix(static_cast<std::size_t>(wrote));
    }
    return true;
}

// A rename is only on the disk once its directory is. A file system that
// cannot flush a directory has nothing to wait for.
void flush_directory(const fs::path& file) {
    const fs::path directory = file.has_parent_path() ? file.parent_path() : fs::path(".");
    const int handle = ::open(directory.c_str(), O_RDONLY | O_CLOEXEC);
    if (handle < 0) return;
    ::fsync(handle);
    ::close(handle);
}

#endif

// The write itself: a temporary file beside `file`, flushed, closed, and
// renamed over it. fsync hands the bytes to the disk; on macOS the disk may
// still hold them in its cache, which F_FULLFSYNC would wait out at many
// times the cost, for a power cut rather than the crash that is the usual
// danger.
bool replace_file(const fs::path& file, std::string_view contents, std::string& error) {
    make_parent(file);
    const auto failed = [&](const std::string& why) {
        error = "cannot write " + file.string() + ": " + why;
        return false;
    };
#if defined(_WIN32)
    fs::path temporary;
    HANDLE handle = INVALID_HANDLE_VALUE;
    for (int tries = 0; handle == INVALID_HANDLE_VALUE; ++tries) {
        temporary = temporary_beside(file);
        handle = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE && (GetLastError() != ERROR_FILE_EXISTS || tries >= 8)) {
            return failed(last_error());
        }
    }
    bool ok = write_all(handle, contents) && FlushFileBuffers(handle) != 0;
    std::string why = ok ? std::string() : last_error();
    if (CloseHandle(handle) == 0 && ok) {
        ok = false;
        why = last_error();
    }
    if (ok && MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0) {
        ok = false;
        why = last_error();
    }
    if (!ok) {
        DeleteFileW(temporary.c_str());
        return failed(why);
    }
    return true;
#else
    fs::path temporary;
    int handle = -1;
    for (int tries = 0; handle < 0; ++tries) {
        temporary = temporary_beside(file);
        handle = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
        if (handle < 0 && (errno != EEXIST || tries >= 8)) return failed(last_error());
    }
    bool ok = write_all(handle, contents) && ::fsync(handle) == 0;
    std::string why = ok ? std::string() : last_error();
    if (::close(handle) != 0 && ok) {
        ok = false;
        why = last_error();
    }
    if (ok && std::rename(temporary.c_str(), file.c_str()) != 0) {
        ok = false;
        why = last_error();
    }
    if (!ok) {
        ::unlink(temporary.c_str());
        return failed(why);
    }
    flush_directory(file);
    return true;
#endif
}

}  // namespace

bool write_file_atomically(const std::string& path, std::string_view contents, std::string& error, KeepBackup backup) {
    // A link to a file kept elsewhere, as a folder of dotfiles might keep the
    // settings, is written through, so the link stays a link.
    fs::path file(path);
    std::error_code failed;
    if (fs::is_symlink(file, failed)) {
        const fs::path target = fs::canonical(file, failed);
        if (!failed) file = target;
    }
    std::string before;
    if (backup == KeepBackup::Yes && read_whole_file(file.string(), before)) {
        if (before == contents) return true;
        // The backup is written the same way. Failing to keep it is no
        // reason not to write the file itself.
        fs::path copy = file;
        copy += ".bak";
        std::string ignored;
        replace_file(copy, before, ignored);
    }
    return replace_file(file, contents, error);
}

bool append_to_file(const std::string& path, std::string_view contents, std::string& error) {
    const fs::path file(path);
    make_parent(file);
    const auto failed = [&](const std::string& why) {
        error = "cannot write " + path + ": " + why;
        return false;
    };
#if defined(_WIN32)
    HANDLE handle =
        CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return failed(last_error());
    LARGE_INTEGER zero{};
    LARGE_INTEGER end{};
    const bool sized = SetFilePointerEx(handle, zero, &end, FILE_END) != 0;
    bool ok = sized && write_all(handle, contents) && FlushFileBuffers(handle) != 0;
    std::string why = ok ? std::string() : last_error();
    // Whatever did get written is taken back off, so the file ends where it did.
    if (!ok && sized && (SetFilePointerEx(handle, end, nullptr, FILE_BEGIN) == 0 || SetEndOfFile(handle) == 0)) {
        why += ", and what was written could not be taken back";
    }
    if (CloseHandle(handle) == 0 && ok) {
        ok = false;
        why = last_error();
    }
#else
    const int handle = ::open(file.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0666);
    if (handle < 0) return failed(last_error());
    struct stat before {};
    const bool sized = ::fstat(handle, &before) == 0;
    bool ok = write_all(handle, contents) && ::fsync(handle) == 0;
    std::string why = ok ? std::string() : last_error();
    // Whatever did get written is taken back off, so the file ends where it did.
    if (!ok && sized && ::ftruncate(handle, before.st_size) != 0) {
        why += ", and what was written could not be taken back";
    }
    if (::close(handle) != 0 && ok) {
        ok = false;
        why = last_error();
    }
#endif
    return ok || failed(why);
}

bool create_file_exclusively(const std::string& path) {
    const fs::path file(path);
    make_parent(file);
#if defined(_WIN32)
    HANDLE handle = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    CloseHandle(handle);
#else
    const int handle = ::open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (handle < 0) return false;
    ::close(handle);
#endif
    return true;
}

bool read_whole_file(const std::string& path, std::string& contents) {
    std::ifstream file(fs::path(path), std::ios::binary);
    if (!file) return false;
    contents.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return !file.bad();
}

}  // namespace keyumi
