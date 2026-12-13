#include "wrap.hpp"

namespace keyumi::client {

std::vector<std::string> split_text(const std::string& text, const std::string& separator) {
    std::vector<std::string> pieces;
    if (separator.empty()) {
        pieces.push_back(text);
        return pieces;
    }
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t found = text.find(separator, at);
        pieces.push_back(text.substr(at, found == std::string::npos ? std::string::npos : found - at));
        at = found == std::string::npos ? text.size() : found + separator.size();
    }
    return pieces;
}

std::vector<std::string> pack_lines(const std::vector<std::string>& pieces, const std::string& glue, int width,
                                    const Measure& measure) {
    std::vector<std::string> lines;
    std::string line;
    for (const std::string& piece : pieces) {
        const std::string tried = line.empty() ? piece : line + glue + piece;
        if (!line.empty() && measure(tried) > width) {
            lines.push_back(line);
            line = piece;
        } else {
            line = tried;
        }
    }
    if (!line.empty()) lines.push_back(line);
    return lines;
}

}  // namespace keyumi::client
