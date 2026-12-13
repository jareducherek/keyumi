// The build's version: the VERSION file's, and the commit it was built from
// when that is known, as "0.2.0+abc1234" ("-dirty" after it when the tree had
// uncommitted changes). Replays carry it, the menu shows it, and a lobby that
// refuses a different build names it.

#pragma once

#include <cstdint>

namespace keyumi {

// Defined in a source that cmake/version.cmake writes at build time, so a new
// commit recompiles that one file rather than everything that includes this.
extern const char kGameVersion[];

// The simulation's own version. Bump it with any change that makes the same
// inputs play out differently: two builds that disagree on it would fall out
// of step mid-match, so a lobby and a session refuse each other (see
// build_fingerprint in netplay.hpp, which covers the ruleset schema without
// any bump). Builds whose versions differ only in commits that leave the
// simulation alone still play together.
inline constexpr std::uint32_t kSimVersion = 4;

}  // namespace keyumi
