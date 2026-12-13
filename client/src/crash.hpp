// A note left behind when the game dies: crash.log, beside the settings
// file, with the version, what went wrong, and where, so a player can send
// it along. A crash (a bad memory access, an abort, an exception nothing
// caught) is written from a signal or terminate handler, and on Windows from
// an unhandled exception filter that also writes a minidump, crash.dmp,
// beside the log. A fatal error the game reports itself, such as no window,
// goes through report_fatal.

#pragma once

#include <string>

namespace keyumi::client {

// Sets the handlers, writing to crash.log in `directory`. The handlers run
// on a stack of their own, so a stack overflow still reaches them.
void install_crash_log(const std::string& directory);
// The same stack of its own for a thread started later: a crash handler
// runs on the stack of the thread that crashed.
void protect_thread_stack();
// Appends a fatal error to the log, with the time and version.
void log_fatal(const std::string& message);
// A fatal error the player has to see: on stderr, in the log, and, when no
// terminal shows stderr (a game opened from the Finder or Explorer), in a
// message box. `interactive` false, for unattended runs, never waits on a box.
void report_fatal(const std::string& message, bool interactive);

}  // namespace keyumi::client
