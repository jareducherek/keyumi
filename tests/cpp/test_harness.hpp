// Minimal test harness: this header, and test_harness.cpp for the one part
// that touches the filesystem.
//
// Hand-rolled because it covers what the suite needs and nothing more. It
// dates from when the build could not download anything. Dependencies fetched
// at configure time are now fine as long as they stay small, pinned, and
// lightweight (toml++ for map files is one header), so swapping this for a
// framework is possible, but only worth it if it pays for its weight.

#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <type_traits>
#include <vector>

#include "keyumi/config.hpp"

namespace keyumi::test {

// The level the mechanics tests were written against, before the game went
// side-on: a 32 by 18 arena that wraps only side to side, no pull on players
// and a light one on arrows, no walls or ledges, and spawns around a circle.
// Tests that read straight-line trajectories off the page start from it and
// turn on whatever they are about. The engine still plays top-down; nothing
// shipped does.
inline void top_down_level(GameConfig& config) {
    config.arena_half_width = fx_from_double(16.0);
    config.arena_half_height = fx_from_double(9.0);
    config.wrap_x = 1;
    config.wrap_y = 0;
    config.gravity_player = 0;
    config.gravity_arrow = fx_from_double(6.0);
    config.wall_count = 0;
    config.platform_count = 0;
    config.spawn_count = 0;
}

// The player rules those tests were written against, before Round 4 turned
// one hit into a kill and the air dash into the second jump: 100 health,
// which damage counts down from. A mode with
// health still plays that way, and these cases are what show it.
inline void classic_players(GameConfig& config) {
    config.edit_players([](PlayerRules& rules) {
        rules.max_hp = 100;
        // A double jump, and a slower dash that anything can hit.
        rules.air_jumps = 1;
        rules.dash_cooldown = 60;
        rules.dash_invulnerable = 0;
        // And a quiver that refills by itself.
        rules.bow_regen = 90;
        // The shipped ruleset is swordless now; these cases play the whole
        // kit, so they carry a sword explicitly.
        rules.has_sword = 1;
    });
}

// The level and the player rules together.
inline void classic(GameConfig& config) {
    top_down_level(config);
    classic_players(config);
}

// That level's walls: a central pillar with half-width 0.5 and half-height
// 1.75, and four bars at (+-6, +-4.5) with half-sizes 1.5 by 0.45.
inline void top_down_pillars(GameConfig& config) {
    config.wall_count = 5;
    config.walls[0] = {Vec2(0, 0), Vec2(fx_from_double(0.5), fx_from_double(1.75))};
    config.walls[1] = {Vec2(fx_from_double(6.0), fx_from_double(4.5)), Vec2(fx_from_double(1.5), fx_from_double(0.45))};
    config.walls[2] = {Vec2(fx_from_double(-6.0), fx_from_double(-4.5)), Vec2(fx_from_double(1.5), fx_from_double(0.45))};
    config.walls[3] = {Vec2(fx_from_double(-6.0), fx_from_double(4.5)), Vec2(fx_from_double(1.5), fx_from_double(0.45))};
    config.walls[4] = {Vec2(fx_from_double(6.0), fx_from_double(-4.5)), Vec2(fx_from_double(1.5), fx_from_double(0.45))};
}

struct Case {
    const char* name;
    void (*fn)();
};

inline std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

inline int& failure_count() {
    static int failures = 0;
    return failures;
}

struct Register {
    Register(const char* name, void (*fn)()) { registry().push_back({name, fn}); }
};

inline void report_failure(const char* file, int line, const std::string& message) {
    ++failure_count();
    std::printf("    FAIL %s:%d\n      %s\n", file, line, message.c_str());
}

template <typename T>
std::string to_string(const T& value) {
    if constexpr (std::is_arithmetic_v<T>) {
        return std::to_string(value);
    } else {
        return "<value>";
    }
}

// A directory of this process's own for the cases' temporary files, made
// the system's temporary directory while the cases run, and removed after.
// Cases name their files, and ctest runs the cases of one binary side by
// side, each in its own process, so without this two cases writing "the
// same" file would trip over each other. test_harness.cpp has the two
// halves, so that <filesystem> is compiled once rather than into every case.
std::string enter_private_temp_directory(const char* suite);
void leave_private_temp_directory(const std::string& path);

struct PrivateTempDirectory {
    explicit PrivateTempDirectory(const char* suite) : path(enter_private_temp_directory(suite)) {}
    ~PrivateTempDirectory() { leave_private_temp_directory(path); }
    PrivateTempDirectory(const PrivateTempDirectory&) = delete;
    PrivateTempDirectory& operator=(const PrivateTempDirectory&) = delete;
    std::string path;
};

// Runs one case, counting an exception out of it as a failure of that case
// rather than the end of the binary.
inline bool run_case(const Case& test_case) {
    const int before = failure_count();
    const auto threw = [&](const std::string& what) {
        ++failure_count();
        std::printf("    FAIL %s threw\n      %s\n", test_case.name, what.c_str());
    };
    try {
        test_case.fn();
    } catch (const std::exception& error) {
        threw(error.what());
    } catch (...) {
        threw("something that is not a std::exception");
    }
    return failure_count() == before;
}

// The command line, for every binary:
//
//   test_x                 every case
//   test_x WORD...         the cases whose names contain any WORD
//   test_x --exact NAME    the case called NAME, as ctest runs each one
//   test_x --list          every case's name, one a line, for ctest to read
//
// A filter that matches nothing fails, so a renamed case cannot leave a
// ctest entry passing by running nothing.
inline int run_main(const char* suite, int argc, char** argv) {
    // Unbuffered, so that when a case crashes the output already names the
    // case that was running. Buffered output loses exactly the line you need.
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    std::vector<std::string> words;
    std::string exact;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--list") == 0) {
            for (const Case& test_case : registry()) std::printf("%s\n", test_case.name);
            return 0;
        }
        if (std::strcmp(argv[i], "--exact") == 0 && i + 1 < argc) {
            exact = argv[++i];
        } else if (argv[i][0] == '-') {
            std::printf("usage: %s [--list | --exact NAME | WORD...]\n", argv[0]);
            return 2;
        } else {
            words.emplace_back(argv[i]);
        }
    }
    const auto chosen = [&](const Case& test_case) {
        if (!exact.empty()) return exact == test_case.name;
        if (words.empty()) return true;
        for (const std::string& word : words) {
            if (std::strstr(test_case.name, word.c_str()) != nullptr) return true;
        }
        return false;
    };
    std::size_t selected = 0;
    for (const Case& test_case : registry()) selected += chosen(test_case) ? 1 : 0;
    if (selected == 0) {
        std::printf("[%s] no case matches\n", suite);
        return 1;
    }

    const PrivateTempDirectory temp(suite);
    if (selected == registry().size()) {
        std::printf("[%s] running %zu cases\n", suite, selected);
    } else {
        std::printf("[%s] running %zu of %zu cases\n", suite, selected, registry().size());
    }
    int failed_cases = 0;
    for (const Case& test_case : registry()) {
        if (!chosen(test_case)) continue;
        const bool ok = run_case(test_case);
        if (!ok) ++failed_cases;
        std::printf("  %s %s\n", ok ? "ok  " : "FAIL", test_case.name);
    }
    if (failed_cases == 0) {
        std::printf("[%s] all %zu cases passed\n", suite, selected);
        return 0;
    }
    std::printf("[%s] %d case(s) failed, %d assertion(s)\n", suite, failed_cases, failure_count());
    return 1;
}

}  // namespace keyumi::test

#define KEYUMI_TEST(name)                                                  \
    static void name();                                                    \
    static ::keyumi::test::Register keyumi_register_##name(#name, &name);  \
    static void name()

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) ::keyumi::test::report_failure(__FILE__, __LINE__, "CHECK(" #cond ")"); \
    } while (false)

#define CHECK_EQ(actual, expected)                                                               \
    do {                                                                                         \
        const auto keyumi_actual = (actual);                                                     \
        const auto keyumi_expected = (expected);                                                 \
        if (!(keyumi_actual == keyumi_expected)) {                                               \
            ::keyumi::test::report_failure(                                                      \
                __FILE__, __LINE__,                                                              \
                std::string(#actual " == " #expected "\n      actual:   ") +                     \
                    ::keyumi::test::to_string(keyumi_actual) + "\n      expected: " +            \
                    ::keyumi::test::to_string(keyumi_expected));                                 \
        }                                                                                        \
    } while (false)

#define CHECK_NEAR(actual, expected, tolerance)                                                  \
    do {                                                                                         \
        const auto keyumi_actual = static_cast<std::int64_t>(actual);                            \
        const auto keyumi_expected = static_cast<std::int64_t>(expected);                        \
        const auto keyumi_delta = keyumi_actual > keyumi_expected ? keyumi_actual - keyumi_expected \
                                                                  : keyumi_expected - keyumi_actual; \
        if (keyumi_delta > static_cast<std::int64_t>(tolerance)) {                               \
            ::keyumi::test::report_failure(                                                      \
                __FILE__, __LINE__,                                                              \
                std::string(#actual " near " #expected "\n      actual:   ") +                   \
                    std::to_string(keyumi_actual) + "\n      expected: " +                       \
                    std::to_string(keyumi_expected) + "\n      delta:    " +                     \
                    std::to_string(keyumi_delta) + " (tolerance " + std::to_string(tolerance) + ")"); \
        }                                                                                        \
    } while (false)

#define KEYUMI_TEST_MAIN(suite) \
    int main(int argc, char** argv) { return ::keyumi::test::run_main(suite, argc, argv); }
