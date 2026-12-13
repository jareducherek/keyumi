// Writing the player's files so that a crash, a full disk, or a power cut
// never leaves one half written.
//
// A file is written whole to a temporary file beside it, flushed to the
// disk, and renamed over the old one, which the file system does in one
// step: whoever reads it next finds the old file or the new one, never part
// of either. A log that only grows is appended a record at a time, in one
// write, and a write that fails partway is cut back off.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace keyumi {

// Whether the file a write replaces is kept, as PATH.bak.
enum class KeepBackup : std::uint8_t { No, Yes };

// Writes `contents` to `path`, making its directory first. False, with why
// in `error`, when it cannot, and then the old file is as it was and no
// temporary file is left. With a backup, the file replaced is kept as
// PATH.bak, and one that already holds `contents` is not written at all, so
// the backup is always the last copy that differed.
bool write_file_atomically(const std::string& path, std::string_view contents, std::string& error,
                           KeepBackup backup = KeepBackup::No);

// Adds `contents` to the end of `path`, making it and its directory if need
// be, in one write that is flushed before this returns. A write that fails
// partway is cut back off, so the file never ends in part of a record.
bool append_to_file(const std::string& path, std::string_view contents, std::string& error);

// Creates `path`, empty, only if nothing is there. False when something is,
// or it cannot be made; of two writers asking for one name, one gets it.
bool create_file_exclusively(const std::string& path);

// The whole of `path`; false when it cannot be read.
bool read_whole_file(const std::string& path, std::string& contents);

}  // namespace keyumi
