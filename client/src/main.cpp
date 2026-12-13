// Keyumi client: local play, the opponent ladder, game modes, and the
// playtest loop. options.hpp has the command line.

#include <memory>
#include <optional>

#include "app.hpp"
#include "crash.hpp"
#include "options.hpp"

int main(int argc, char** argv) {
    keyumi::client::Options options;
    if (const std::optional<int> exit = keyumi::client::parse_options(argc, argv, options)) {
        // A mistake on the command line, from a shortcut, say, is shown in a
        // box when no terminal would show it.
        if (!options.problem.empty()) {
            keyumi::client::report_fatal(options.problem, !keyumi::client::unattended_run(argc, argv));
        }
        return *exit;
    }
    // A session holds several whole game states and rulesets: on the heap,
    // not on a main thread's stack.
    return std::make_unique<keyumi::client::App>(std::move(options))->run();
}
