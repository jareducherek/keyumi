// Reader for the small `key = value` text files the client uses for sprite
// layouts and the bot ladder. `#` starts a comment and blank lines are
// ignored. A line of the form `[name]` opens a new section, so a file can hold
// a list of records.

#pragma once

#include <string>
#include <utility>
#include <vector>

namespace keyumi::client {

struct KvSection {
    std::string name;  // empty for the lines before the first header
    std::vector<std::pair<std::string, std::string>> entries;

    [[nodiscard]] const std::string* find(const std::string& key) const;
    [[nodiscard]] std::string get(const std::string& key, const std::string& fallback = "") const;
    [[nodiscard]] double number(const std::string& key, double fallback) const;
};

// Returns false if the file cannot be read. Malformed lines are skipped.
bool read_kv_file(const std::string& path, std::vector<KvSection>& sections);
void parse_kv_text(const std::string& text, std::vector<KvSection>& sections);

}  // namespace keyumi::client
