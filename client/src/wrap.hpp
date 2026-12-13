// Text broken into lines that fit a width: the one way every screen wraps,
// whether words at their spaces, a caption at its commas, or a run of
// splits. Measuring is the caller's, so this needs no font and is tested on
// its own; ui.hpp's wrap_text measures in the interface's type.

#pragma once

#include <functional>
#include <string>
#include <vector>

namespace keyumi::client {

// How wide a piece of text is drawn, in whatever units the width is in.
using Measure = std::function<int(const std::string&)>;

// `text` cut at each `separator`, which goes; empty pieces are kept, so
// runs of separators come back as they were when the pieces are joined.
std::vector<std::string> split_text(const std::string& text, const std::string& separator);

// `pieces` joined by `glue` into lines no wider than `width`, as many to a
// line as fit; a piece too wide for any line has one to itself.
std::vector<std::string> pack_lines(const std::vector<std::string>& pieces, const std::string& glue, int width,
                                    const Measure& measure);

// Words wrapped at their spaces.
inline std::vector<std::string> wrap_words(const std::string& text, int width, const Measure& measure) {
    return pack_lines(split_text(text, " "), " ", width, measure);
}

}  // namespace keyumi::client
