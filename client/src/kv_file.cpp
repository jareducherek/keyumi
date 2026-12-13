#include "kv_file.hpp"

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>

namespace keyumi::client {
namespace {

std::string trim(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

}  // namespace

const std::string* KvSection::find(const std::string& key) const {
    for (const auto& [entry_key, value] : entries) {
        if (entry_key == key) return &value;
    }
    return nullptr;
}

std::string KvSection::get(const std::string& key, const std::string& fallback) const {
    const std::string* value = find(key);
    return value != nullptr ? *value : fallback;
}

double KvSection::number(const std::string& key, double fallback) const {
    const std::string* value = find(key);
    if (value == nullptr) return fallback;
    char* end = nullptr;
    const double parsed = std::strtod(value->c_str(), &end);
    return end == value->c_str() ? fallback : parsed;
}

bool read_kv_file(const std::string& path, std::vector<KvSection>& sections) {
    std::ifstream file(path);
    if (!file) return false;
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    parse_kv_text(text, sections);
    return true;
}

void parse_kv_text(const std::string& text, std::vector<KvSection>& sections) {
    sections.clear();
    sections.emplace_back();

    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        const auto comment = line.find('#');
        if (comment != std::string::npos) line.erase(comment);
        const std::string trimmed = trim(line);
        if (trimmed.empty()) continue;

        if (trimmed.front() == '[' && trimmed.back() == ']') {
            KvSection section;
            section.name = trim(trimmed.substr(1, trimmed.size() - 2));
            sections.push_back(std::move(section));
            continue;
        }

        const auto equals = trimmed.find('=');
        if (equals == std::string::npos) continue;
        sections.back().entries.emplace_back(trim(trimmed.substr(0, equals)), trim(trimmed.substr(equals + 1)));
    }
}

}  // namespace keyumi::client
