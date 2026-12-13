#include "toml_file.hpp"

#include <sstream>

namespace keyumi::client {

bool read_toml(const std::string& path, toml::table& table, std::vector<std::string>& problems) {
    try {
        table = toml::parse_file(path);
    } catch (const toml::parse_error& failure) {
        std::ostringstream message;
        message << path << ":" << failure.source().begin.line << ": " << failure.description();
        problems.push_back(message.str());
        return false;
    }
    return true;
}

}  // namespace keyumi::client
