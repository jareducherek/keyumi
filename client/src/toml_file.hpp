// Reading the client's own TOML files: the settings, campaign progress, the
// run log, and the themes. They are written whole, through
// write_file_atomically (keyumi/file_io.hpp), so a crash mid-write never
// leaves half a file.

#pragma once

#include <string>
#include <vector>

#include "toml.hpp"

namespace keyumi::client {

// Parses `path` into `table`; false, with "path:line: what" added to
// `problems`, when it does not parse.
bool read_toml(const std::string& path, toml::table& table, std::vector<std::string>& problems);

}  // namespace keyumi::client
