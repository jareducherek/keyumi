// Where the game's own files are: assets, config, and the bot ladder.
//
// From a checkout they are in the working directory or the source tree. In
// a copy handed to someone else they are beside the executable, or in
// Contents/Resources of the macOS app, and that copy writes nothing beside
// itself: replays go in the settings directory instead.

#pragma once

#include <string>

namespace keyumi::client {

// `relative` (like "config/modes") where it exists: the working directory,
// beside the executable, the app's Resources, then the source tree; a
// packaged copy looks beside itself and in its Resources first. Returns
// `relative` unchanged when none has it.
std::string data_path(const std::string& relative);

// True when the game's files are beside the executable or in the app, not in
// a checkout, whatever the working directory holds.
bool running_packaged();

}  // namespace keyumi::client
