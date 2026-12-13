#include "crash.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <memory>

#include "keyumi/version.hpp"

#if defined(__APPLE__) || defined(__linux__)
#include <execinfo.h>
#include <fcntl.h>
#include <unistd.h>
#define KEYUMI_HAS_BACKTRACE 1
#endif

#if defined(__APPLE__)
#include <objc/message.h>
#include <objc/runtime.h>
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
// dbghelp.h needs windows.h before it.
#include <dbghelp.h>
#endif

namespace keyumi::client {
namespace {

std::string log_path;
// The path again, as plain bytes, for the signal handler, which must not
// touch std::string.
char signal_path[1024] = {};

void stamp(std::FILE* file) {
    const std::time_t now = std::time(nullptr);
    char when[64] = {};
    std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
    std::fprintf(file, "\n---- %s   Keyumi %s ----\n", when, kGameVersion);
}

const char* signal_name(int signal) {
    switch (signal) {
        case SIGSEGV: return "a bad memory access (SIGSEGV)";
        case SIGABRT: return "an abort (SIGABRT)";
        case SIGFPE: return "an arithmetic error (SIGFPE)";
        case SIGILL: return "an illegal instruction (SIGILL)";
#ifdef SIGBUS
        case SIGBUS: return "a bus error (SIGBUS)";
#endif
        default: return "a fatal signal";
    }
}

#if defined(_WIN32)

// ---- Windows: an unhandled exception filter and a minidump ------------------

using MiniDumpWriteDumpFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                          PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);

// Set once at startup, so nothing is looked up or loaded while crashing.
std::wstring wide_log_path;
std::wstring dump_path;
MiniDumpWriteDumpFn dump_writer = nullptr;

struct DumpRequest {
    EXCEPTION_POINTERS* pointers = nullptr;
    DWORD thread = 0;
};

const char* exception_name(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION: return "a bad memory access";
        case EXCEPTION_STACK_OVERFLOW: return "a stack overflow";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "an illegal instruction";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "a division by zero";
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "an array bounds check";
        case EXCEPTION_IN_PAGE_ERROR: return "a page that could not be read";
        default: return "an unhandled exception";
    }
}

// Appends with the system's own calls: the C runtime's heap may be what broke.
void append_log(const char* text) {
    if (wide_log_path.empty()) return;
    const HANDLE file = CreateFileW(wide_log_path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
    CloseHandle(file);
}

DWORD WINAPI write_dump(LPVOID given) {
    const DumpRequest& request = *static_cast<const DumpRequest*>(given);
    if (dump_writer == nullptr || dump_path.empty()) return 1;
    const HANDLE file =
        CreateFileW(dump_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return 1;
    MINIDUMP_EXCEPTION_INFORMATION where{};
    where.ThreadId = request.thread;
    where.ExceptionPointers = request.pointers;
    where.ClientPointers = FALSE;
    const auto kind = static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo);
    const BOOL written = dump_writer(GetCurrentProcess(), GetCurrentProcessId(), file, kind,
                                     request.pointers != nullptr ? &where : nullptr, nullptr, nullptr);
    CloseHandle(file);
    return written ? 0 : 1;
}

// A stack overflow leaves the crashed thread next to no stack, and writing a
// dump takes plenty, so a thread of its own writes it while this one waits.
void write_dump_now(EXCEPTION_POINTERS* pointers) {
    DumpRequest request;
    request.pointers = pointers;
    request.thread = GetCurrentThreadId();
    if (const HANDLE writer = CreateThread(nullptr, 0, write_dump, &request, 0, nullptr)) {
        WaitForSingleObject(writer, INFINITE);
        CloseHandle(writer);
    }
}

LONG WINAPI on_exception(EXCEPTION_POINTERS* pointers) {
    const EXCEPTION_RECORD* record = pointers != nullptr ? pointers->ExceptionRecord : nullptr;
    const DWORD code = record != nullptr ? record->ExceptionCode : 0;
    const void* where = record != nullptr ? record->ExceptionAddress : nullptr;
    char line[320];
    std::snprintf(line, sizeof(line),
                  "\n---- Keyumi crashed: %s (exception 0x%08lX at %p)   version %s ----\n"
                  "A minidump, crash.dmp, is beside this log.\n",
                  exception_name(code), static_cast<unsigned long>(code), where, kGameVersion);
    append_log(line);
    write_dump_now(pointers);
    // Ends the process here, rather than in Windows' own crash dialog.
    return EXCEPTION_EXECUTE_HANDLER;
}

void install_platform(const std::filesystem::path& directory) {
    wide_log_path = (directory / "crash.log").wstring();
    dump_path = (directory / "crash.dmp").wstring();
    // From System32 only, never from beside the game or the current folder.
    if (const HMODULE dbghelp = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        const FARPROC found = GetProcAddress(dbghelp, "MiniDumpWriteDump");
        dump_writer = reinterpret_cast<MiniDumpWriteDumpFn>(reinterpret_cast<void (*)()>(found));
    }
    SetUnhandledExceptionFilter(on_exception);
    protect_thread_stack();
}

#else

// ---- POSIX: the handlers on a stack of their own ------------------------------

// A stack overflow leaves the crashed thread no stack to run a handler on,
// so each thread that might crash has another to fall back on (sigaltstack),
// and the handlers ask for it (SA_ONSTACK). It has room for the backtrace's
// own calls too, which look symbols up.
constexpr std::size_t kHandlerStack = 256 * 1024;

struct HandlerStack {
    std::unique_ptr<char[]> memory;
    HandlerStack() = default;
    HandlerStack(const HandlerStack&) = delete;
    HandlerStack& operator=(const HandlerStack&) = delete;
    ~HandlerStack() {
        if (!memory) return;
        // No longer the thread's to fall back on once it is freed.
        stack_t off{};
        off.ss_flags = SS_DISABLE;
        sigaltstack(&off, nullptr);
    }
};

#endif

// Only async-signal-safe calls here: open, write, backtrace_symbols_fd.
void on_signal(int signal) {
#ifdef KEYUMI_HAS_BACKTRACE
    const int fd = ::open(signal_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
        const char* head = "\n---- Keyumi crashed: ";
        (void)!::write(fd, head, std::strlen(head));
        const char* name = signal_name(signal);
        (void)!::write(fd, name, std::strlen(name));
        const char* version = "   version ";
        (void)!::write(fd, version, std::strlen(version));
        (void)!::write(fd, kGameVersion, std::strlen(kGameVersion));
        (void)!::write(fd, " ----\n", 6);
        void* frames[64];
        const int count = backtrace(frames, 64);
        backtrace_symbols_fd(frames, count, fd);
        ::close(fd);
    }
#elif defined(_WIN32)
    char line[200];
    std::snprintf(line, sizeof(line),
                  "\n---- Keyumi crashed: %s   version %s ----\nA minidump, crash.dmp, is beside this log.\n",
                  signal_name(signal), kGameVersion);
    append_log(line);
    write_dump_now(nullptr);
#else
    if (std::FILE* file = std::fopen(signal_path, "a")) {
        std::fprintf(file, "\n---- Keyumi crashed: %s   version %s ----\n", signal_name(signal), kGameVersion);
        std::fclose(file);
    }
#endif
    std::signal(signal, SIG_DFL);
    std::raise(signal);
}

void on_terminate() {
    std::string what = "an error nothing caught";
    if (const std::exception_ptr error = std::current_exception()) {
        try {
            std::rethrow_exception(error);
        } catch (const std::exception& exception) {
            what = std::string("an uncaught exception: ") + exception.what();
        } catch (...) {
            what = "an uncaught exception of an unknown kind";
        }
    }
    log_fatal("Keyumi stopped on " + what);
    std::abort();
}

bool stderr_is_terminal() {
#if defined(_WIN32)
    return _isatty(_fileno(stderr)) != 0;
#else
    return isatty(fileno(stderr)) != 0;
#endif
}

#if defined(__APPLE__)
// AppKit from C++, through the Objective-C runtime as keep_awake.cpp does:
// each message is a call to objc_msgSend cast to the method's own signature.
id send(id receiver, const char* selector) {
    return reinterpret_cast<id (*)(id, SEL)>(objc_msgSend)(receiver, sel_registerName(selector));
}

void send_object(id receiver, const char* selector, id argument) {
    reinterpret_cast<void (*)(id, SEL, id)>(objc_msgSend)(receiver, sel_registerName(selector), argument);
}

id class_named(const char* name) { return reinterpret_cast<id>(objc_getClass(name)); }

id ns_string(const std::string& text) {
    return reinterpret_cast<id (*)(id, SEL, const char*)>(objc_msgSend)(
        class_named("NSString"), sel_registerName("stringWithUTF8String:"), text.c_str());
}
#endif

// A box with the message and an OK button, waited on until it is dismissed.
void show_message_box(const std::string& message) {
#if defined(__APPLE__)
    // An NSAlert, run on the main thread, which is where startup fails. A
    // program started without a bundle is not a foreground app until it asks
    // to be, so it asks, and the alert comes to the front.
    const id pool_class = class_named("NSAutoreleasePool");
    const id application_class = class_named("NSApplication");
    const id alert_class = class_named("NSAlert");
    if (pool_class == nullptr || application_class == nullptr || alert_class == nullptr) return;
    const id pool = send(send(pool_class, "alloc"), "init");
    const id application = send(application_class, "sharedApplication");
    constexpr long kRegularApp = 0;  // NSApplicationActivationPolicyRegular
    reinterpret_cast<void (*)(id, SEL, long)>(objc_msgSend)(application, sel_registerName("setActivationPolicy:"),
                                                            kRegularApp);
    reinterpret_cast<void (*)(id, SEL, BOOL)>(objc_msgSend)(application, sel_registerName("activateIgnoringOtherApps:"),
                                                            YES);
    const id alert = send(send(alert_class, "alloc"), "init");
    send_object(alert, "setMessageText:", ns_string("Keyumi could not start"));
    send_object(alert, "setInformativeText:", ns_string(message));
    constexpr unsigned long kCritical = 2;  // NSAlertStyleCritical
    reinterpret_cast<void (*)(id, SEL, unsigned long)>(objc_msgSend)(alert, sel_registerName("setAlertStyle:"),
                                                                     kCritical);
    reinterpret_cast<long (*)(id, SEL)>(objc_msgSend)(alert, sel_registerName("runModal"));
    send(alert, "release");
    send(pool, "drain");
#elif defined(_WIN32)
    const auto widen = [](const std::string& narrow) {
        const int length = MultiByteToWideChar(CP_UTF8, 0, narrow.c_str(), -1, nullptr, 0);
        std::wstring wide(static_cast<std::size_t>(length > 0 ? length : 1), L'\0');
        if (length > 0) MultiByteToWideChar(CP_UTF8, 0, narrow.c_str(), -1, wide.data(), length);
        return wide;
    };
    MessageBoxW(nullptr, widen(message).c_str(), L"Keyumi could not start", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
#else
    // Elsewhere there is no box to show without a toolkit; stderr has it.
    (void)message;
#endif
}

}  // namespace

void install_crash_log(const std::string& directory) {
    std::error_code ignored;
    std::filesystem::create_directories(directory, ignored);
    log_path = (std::filesystem::path(directory) / "crash.log").string();
    std::snprintf(signal_path, sizeof(signal_path), "%s", log_path.c_str());
#if defined(_WIN32)
    // A bad memory access, a stack overflow, and the rest are exceptions on
    // Windows, for the filter; only an abort comes as a signal.
    install_platform(std::filesystem::path(directory));
    std::signal(SIGABRT, on_signal);
#else
    protect_thread_stack();
#ifdef KEYUMI_HAS_BACKTRACE
    // The first backtrace may load what it needs, which a signal handler
    // must not; done once here, it is loaded already.
    void* warm[1];
    backtrace(warm, 1);
#endif
    struct sigaction action {};
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_ONSTACK;
    for (const int signal : {SIGSEGV, SIGABRT, SIGFPE, SIGILL, SIGBUS}) sigaction(signal, &action, nullptr);
#endif
    std::set_terminate(on_terminate);
}

void protect_thread_stack() {
#if defined(_WIN32)
    // Room left on the crashed thread for the filter itself to run.
    ULONG guarantee = 64 * 1024;
    SetThreadStackGuarantee(&guarantee);
#else
    thread_local HandlerStack held;
    if (held.memory) return;
    held.memory = std::make_unique<char[]>(kHandlerStack);
    stack_t stack{};
    stack.ss_sp = held.memory.get();
    stack.ss_size = kHandlerStack;
    stack.ss_flags = 0;
    if (sigaltstack(&stack, nullptr) != 0) held.memory.reset();
#endif
}

void log_fatal(const std::string& message) {
    if (log_path.empty()) return;
    if (std::FILE* file = std::fopen(log_path.c_str(), "a")) {
        stamp(file);
        std::fprintf(file, "%s\n", message.c_str());
        std::fclose(file);
    }
}

void report_fatal(const std::string& message, bool interactive) {
    std::fprintf(stderr, "%s\n", message.c_str());
    log_fatal(message);
    if (!interactive || stderr_is_terminal()) return;
    const std::string where = log_path.empty() ? std::string() : "\n\nThis is also written in " + log_path + ".";
    show_message_box(message + where);
}

}  // namespace keyumi::client
