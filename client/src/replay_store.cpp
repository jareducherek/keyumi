#include "replay_store.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "keyumi/file_io.hpp"

namespace keyumi::client {
namespace fs = std::filesystem;
namespace {

struct Stored {
    fs::path path;
    std::uintmax_t bytes = 0;
    fs::file_time_type written;
};

std::vector<Stored> stored_replays(const std::string& directory) {
    std::vector<Stored> found;
    std::error_code failed;
    for (const auto& entry : fs::directory_iterator(directory, failed)) {
        if (!entry.is_regular_file(failed) || entry.path().extension() != ".kreplay") continue;
        Stored replay;
        replay.path = entry.path();
        replay.bytes = entry.file_size(failed);
        replay.written = entry.last_write_time(failed);
        found.push_back(std::move(replay));
    }
    return found;
}

std::uintmax_t rules_bytes(const std::string& directory) {
    std::uintmax_t bytes = 0;
    std::error_code failed;
    for (const auto& entry : fs::directory_iterator(fs::path(directory) / "rules", failed)) {
        if (entry.is_regular_file(failed)) bytes += entry.file_size(failed);
    }
    return bytes;
}

}  // namespace

int snap_replay_budget(int megabytes) {
    int best = kDefaultReplayBudgetMb;
    for (const int offered : kReplayBudgetsMb) {
        if (std::abs(offered - megabytes) < std::abs(best - megabytes)) best = offered;
    }
    return best;
}

ReplayUsage replay_usage(const std::string& directory) {
    ReplayUsage usage;
    for (const Stored& replay : stored_replays(directory)) {
        usage.bytes += replay.bytes;
        ++usage.replays;
    }
    usage.bytes += rules_bytes(directory);
    return usage;
}

std::set<std::string> starred_replays(const std::string& directory) {
    std::set<std::string> starred;
    std::ifstream in(fs::path(directory) / "kept.txt");
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.front() != '#') starred.insert(line);
    }
    return starred;
}

bool star_replay(const std::string& directory, const std::string& name, bool starred, std::string& error) {
    std::set<std::string> kept = starred_replays(directory);
    if (starred) {
        kept.insert(name);
    } else {
        kept.erase(name);
    }
    std::string text = "# Replays starred to keep, whatever the budget: one file name a line.\n";
    for (const std::string& each : kept) text += each + "\n";
    return write_file_atomically((fs::path(directory) / "kept.txt").string(), text, error);
}

std::string claim_replay_path(const std::string& directory, const std::string& stem) {
    for (int copy = 1; copy <= 999; ++copy) {
        const std::string name = stem + (copy > 1 ? "-" + std::to_string(copy) : std::string()) + ".kreplay";
        const std::string path = (fs::path(directory) / name).string();
        if (create_file_exclusively(path)) return path;
        // Nothing there and still not made: the folder cannot be written,
        // which no other name fixes.
        std::error_code failed;
        if (!fs::exists(path, failed)) return {};
    }
    return {};
}

std::string replay_copy_of(const std::string& stem, int& copy) {
    copy = 1;
    const std::size_t dash = stem.rfind('-');
    if (dash == std::string::npos || dash + 1 >= stem.size() || stem[dash + 1] == '0' || stem.size() - dash > 4) {
        return stem;
    }
    for (std::size_t at = dash + 1; at < stem.size(); ++at) {
        if (stem[at] < '0' || stem[at] > '9') return stem;
    }
    const int number = std::atoi(stem.c_str() + dash + 1);
    if (number < 2) return stem;
    copy = number;
    return stem.substr(0, dash);
}

int enforce_replay_budget(const std::string& directory, std::uintmax_t budget, const std::set<std::string>& keep) {
    std::vector<Stored> replays = stored_replays(directory);
    std::uintmax_t used = rules_bytes(directory);
    for (const Stored& replay : replays) used += replay.bytes;
    if (used <= budget) return 0;
    // Oldest first; the name, a time stamp, settles a tie.
    std::sort(replays.begin(), replays.end(), [](const Stored& a, const Stored& b) {
        return a.written != b.written ? a.written < b.written : a.path.filename() < b.path.filename();
    });
    int removed = 0;
    for (const Stored& replay : replays) {
        if (used <= budget) break;
        if (keep.count(replay.path.filename().string()) > 0) continue;
        std::error_code failed;
        if (fs::remove(replay.path, failed)) {
            used -= std::min(used, replay.bytes);
            ++removed;
        }
    }
    return removed;
}

std::string format_bytes(std::uintmax_t bytes) {
    char text[32];
    const double megabytes = static_cast<double>(bytes) / (1024.0 * 1024.0);
    if (megabytes >= 1024.0) {
        std::snprintf(text, sizeof(text), "%.1f GB", megabytes / 1024.0);
    } else if (megabytes >= 1.0) {
        std::snprintf(text, sizeof(text), "%.0f MB", megabytes);
    } else {
        std::snprintf(text, sizeof(text), "%.0f KB", static_cast<double>(bytes) / 1024.0);
    }
    return text;
}

}  // namespace keyumi::client
