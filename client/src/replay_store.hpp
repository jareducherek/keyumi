// The replays folder, kept to a budget.
//
// A replay is a few kilobytes (format 5), so the budget is a backstop, not a
// squeeze: the player picks one of a few sizes, never more than 3 GB, and on
// each save the oldest replays past it go, except those a record points at
// (a personal best, a run on a board's table) and those the player starred.
// Stars are kept by file name in kept.txt in the folder.

#pragma once

#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace keyumi::client {

// The budgets offered, in megabytes; the default is 1 GB.
inline const std::vector<int> kReplayBudgetsMb = {250, 500, 1024, 2048, 3072};
inline constexpr int kDefaultReplayBudgetMb = 1024;
// The nearest budget offered to `megabytes`.
int snap_replay_budget(int megabytes);

struct ReplayUsage {
    std::uintmax_t bytes = 0;  // replays and their shared rulesets
    int replays = 0;
};
ReplayUsage replay_usage(const std::string& directory);

// The replays the player starred, by file name.
std::set<std::string> starred_replays(const std::string& directory);
bool star_replay(const std::string& directory, const std::string& name, bool starred, std::string& error);

// A new recording's file in `directory`: STEM.kreplay, or STEM-2.kreplay and
// on when that is taken, as two saves in one second would otherwise share a
// name and the run log would point at the wrong one. The file is claimed by
// creating it empty, so no other save takes it too; empty when none can be.
std::string claim_replay_path(const std::string& directory, const std::string& stem);
// A recording's stem without the -2, -3, ... claim_replay_path gives it, and
// which copy it is, 1 for the first.
std::string replay_copy_of(const std::string& stem, int& copy);

// Removes the oldest replays whose names are not in `keep` until the folder
// is within `budget` bytes. Returns how many went.
int enforce_replay_budget(const std::string& directory, std::uintmax_t budget, const std::set<std::string>& keep);

// "12 MB", "1.5 GB".
std::string format_bytes(std::uintmax_t bytes);

}  // namespace keyumi::client
