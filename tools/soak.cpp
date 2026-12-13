// Plays bot matches through the lobby over a simulated bad network, mode
// after mode, for as long as asked, and reports any match that falls out of
// step, fails, or gets stuck.
//
//   build/keyumi_soak                         every mode twice: through the lobby, then a rematch
//   build/keyumi_soak --minutes 30            as many as fit in half an hour
//   build/keyumi_soak --loss 0.1 --latency 80 --jitter 40 duel horde
//
// A host and up to three guests, all bots, share one simulated network.
// The host cycles through the modes, sometimes sending everyone back to the
// lobby and picking the next, sometimes starting a rematch straight away, so
// the lobby's restarts and ruleset changes are exercised as much as the
// matches. Every match runs until it ends or for --frames frames. A match
// whose confirmed frame stands still for five simulated seconds is stuck,
// which counts as going wrong as much as a desync does. Exits 1 if anything
// went wrong, naming the mode and the frame.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "keyumi/config_io.hpp"
#include "keyumi/lobby.hpp"
#include "keyumi/netplay.hpp"
#include "keyumi/policy.hpp"

using namespace keyumi;

namespace {

constexpr const char* kUsage =
    "keyumi_soak [--minutes M] [--matches N] [--frames F] [--guests G] [--latency MS] [--jitter MS] [--loss F]\n"
    "            [--duplicate F] [--seed N] [MODE...]";
constexpr double kFrameMs = 1000.0 / 60.0;
// Frames a match may go without confirming another before it counts as stuck.
constexpr int kStuckFrames = 5 * 60;

struct Mode {
    std::string name;
    GameConfig config;
};

struct Member {
    // A session refers to its setup's rules, so the setup lives as long.
    std::unique_ptr<LobbyStart> setup;
    std::unique_ptr<NetSession> net;
    std::vector<int> seats;
    std::vector<ScriptedPolicy> bots;
};

struct Tally {
    int matches = 0;
    long frames = 0;
    unsigned long long rollbacks = 0;
};

void pump_host(Transport& transport, LobbyHost& host, NetSession* session, double now) {
    int from = 0;
    std::vector<std::uint8_t> datagram;
    while (transport.receive(from, datagram)) {
        if (is_lobby_datagram(datagram)) {
            host.receive(from, datagram, now);
        } else if (session != nullptr) {
            session->receive(from, datagram, now);
        }
    }
    host.flush(now);
    if (session != nullptr) session->flush(now);
}

void pump_guest(Transport& transport, LobbyGuest& guest, NetSession* session, double now) {
    int from = 0;
    std::vector<std::uint8_t> datagram;
    while (transport.receive(from, datagram)) {
        if (is_lobby_datagram(datagram)) {
            guest.receive(from, datagram, now);
        } else if (session != nullptr) {
            session->receive(from, datagram, now);
        }
    }
    guest.flush(now);
    if (session != nullptr) session->flush(now);
}

Member member_for(const LobbyStart& setup, Transport& transport, std::uint64_t seed) {
    Member member;
    member.setup = std::make_unique<LobbyStart>(setup);
    const LobbyStart& kept = *member.setup;
    member.net = std::make_unique<NetSession>(kept.config, kept.rules, kept.seed, kept.local_seats, kept.peers, transport,
                                              kept.options, kept.match);
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        if ((setup.local_seats & (1u << seat)) == 0) continue;
        member.seats.push_back(seat);
        member.bots.emplace_back(0.85);
        member.bots.back().reset(seed * 131 + static_cast<std::uint64_t>(seat));
    }
    return member;
}

}  // namespace

int main(int argc, char** argv) {
    double minutes = 0.0;
    int matches = 0;
    int frames = 60 * 60;
    int guest_count = 3;
    std::uint64_t seed = 1;
    LoopbackNetwork::Conditions conditions{60.0, 30.0, 0.05, 0.02};
    std::vector<std::string> names;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        const bool has_value = i + 1 < argc;
        if (argument == "--minutes" && has_value) {
            minutes = std::strtod(argv[++i], nullptr);
        } else if (argument == "--matches" && has_value) {
            matches = std::max(1, std::atoi(argv[++i]));
        } else if (argument == "--frames" && has_value) {
            frames = std::max(60, std::atoi(argv[++i]));
        } else if (argument == "--guests" && has_value) {
            guest_count = std::clamp(std::atoi(argv[++i]), 1, kMaxPlayers - 1);
        } else if (argument == "--latency" && has_value) {
            conditions.latency_ms = std::strtod(argv[++i], nullptr);
        } else if (argument == "--jitter" && has_value) {
            conditions.jitter_ms = std::strtod(argv[++i], nullptr);
        } else if (argument == "--loss" && has_value) {
            conditions.loss = std::strtod(argv[++i], nullptr);
        } else if (argument == "--duplicate" && has_value) {
            conditions.duplicate = std::strtod(argv[++i], nullptr);
        } else if (argument == "--seed" && has_value) {
            seed = std::strtoull(argv[++i], nullptr, 10);
        } else if (argument == "--help" || argument == "-h") {
            std::puts(kUsage);
            return 0;
        } else if (!argument.empty() && argument[0] == '-') {
            std::fprintf(stderr, "unknown flag %s\n%s\n", argument.c_str(), kUsage);
            return 2;
        } else {
            names.push_back(argument);
        }
    }

    const std::string directory = std::string(KEYUMI_SOURCE_DIR) + "/config/modes";
    if (names.empty()) {
        for (const auto& entry : std::filesystem::directory_iterator(directory)) {
            if (entry.path().extension() == ".toml") names.push_back(entry.path().stem().string());
        }
        std::sort(names.begin(), names.end());
    }
    std::vector<Mode> modes;
    for (const std::string& name : names) {
        Mode mode{name, GameConfig{}};
        ConfigParseResult result;
        const std::string path = name.find(".toml") != std::string::npos ? name : directory + "/" + name + ".toml";
        if (!config_load_file(path, mode.config, result) || !result.ok) {
            std::fprintf(stderr, "%s does not load\n", path.c_str());
            return 2;
        }
        modes.push_back(std::move(mode));
    }

    std::printf("soak: %zu modes, up to %d guests, %.0f ms +%.0f jitter, %.0f%% loss, %.0f%% duplicated\n", modes.size(),
                guest_count, conditions.latency_ms, conditions.jitter_ms, conditions.loss * 100.0,
                conditions.duplicate * 100.0);

    // A lobby holds no more members than the mode in play seats, so modes
    // are played in groups by how many guests they can take, each group in a
    // lobby of its own that changes modes and restarts like a real one.
    std::vector<std::vector<std::size_t>> groups(static_cast<std::size_t>(guest_count) + 1);
    // A mode for one (Trials) has no one to play with online, so it is left out.
    for (std::size_t i = 0; i < modes.size(); ++i) {
        const int fits = std::min(guest_count, modes[i].config.party_size() - 1);
        if (fits >= 1) groups[static_cast<std::size_t>(fits)].push_back(i);
    }

    std::vector<Tally> tallies(modes.size());
    int problems = 0;
    unsigned long long sent = 0;
    unsigned long long dropped = 0;
    const auto started = std::chrono::steady_clock::now();
    const auto out_of_time = [&] {
        if (minutes <= 0.0) return false;
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        return elapsed >= minutes * 60.0;
    };
    int played = 0;
    // In a timed run the groups take turns until the time is up.
    for (int round = 0; (matches == 0 || played < matches) && !out_of_time(); ++round) {
        bool any = false;
        for (std::size_t size = 1; size < groups.size(); ++size) {
            const std::vector<std::size_t>& group = groups[size];
            if (group.empty() || (matches > 0 && played >= matches) || out_of_time()) continue;
            any = true;
            const int lobby_guests = static_cast<int>(size);
            LoopbackNetwork network(lobby_guests + 1, conditions, seed + static_cast<std::uint64_t>(round) * 977 + size);
            MatchRules rules;
            rules.best_of = 1;
            const Mode& first = modes[group[0]];
            LobbyHost host(network.endpoint(0), first.config, rules, RollbackOptions{2, 8}, seed + size, "host", first.name);
            std::vector<std::unique_ptr<LobbyGuest>> guests;
            for (int id = 1; id <= lobby_guests; ++id) {
                guests.push_back(std::make_unique<LobbyGuest>(network.endpoint(id), network.endpoint(id).add_peer("loop:0"),
                                                              "guest " + std::to_string(id)));
            }
            const auto run_lobby = [&](std::vector<Member>* members) {
                network.advance(kFrameMs);
                NetSession* host_net = members != nullptr ? (*members)[0].net.get() : nullptr;
                pump_host(network.endpoint(0), host, host_net, network.now());
                for (std::size_t g = 0; g < guests.size(); ++g) {
                    NetSession* net = members != nullptr ? (*members)[g + 1].net.get() : nullptr;
                    pump_guest(network.endpoint(static_cast<int>(g) + 1), *guests[g], net, network.now());
                }
            };

            // Each mode twice: once arriving through the lobby, once as a
            // rematch straight from the results.
            for (std::size_t turn = 0; turn < group.size() * 2; ++turn) {
                if ((matches > 0 && played >= matches) || out_of_time()) break;
                const std::size_t index = group[turn / 2];
                const Mode& mode = modes[index];
                if (turn > 0 && turn % 2 == 0) {
                    host.end_match({});
                    host.set_ruleset(mode.config, mode.name);
                }
                // Everyone in, with the rules, before a start.
                const auto all_in = [&] { return host.members().size() == guests.size() + 1 && host.can_start(); };
                for (int wait = 0; wait < 60 * 30 && !all_in(); ++wait) run_lobby(nullptr);
                if (!all_in()) {
                    std::printf("  STUCK in the lobby before %s: %s\n", mode.name.c_str(),
                                host.can_start() ? "a guest never joined" : host.start_problem().c_str());
                    ++problems;
                    ++played;
                    continue;
                }

                std::vector<Member> members(guests.size() + 1);
                const std::uint64_t match_seed = seed + static_cast<std::uint64_t>(played) * 31;
                members[0] = member_for(host.start(network.now()), network.endpoint(0), match_seed);
                for (int wait = 0; wait < 60 * 10; ++wait) {
                    run_lobby(nullptr);
                    if (std::all_of(guests.begin(), guests.end(), [&](const auto& guest) {
                            return guest->stage() == LobbyGuest::Stage::Playing && guest->start().match == host.match();
                        })) {
                        break;
                    }
                }
                bool failed = false;
                for (std::size_t g = 0; g < guests.size(); ++g) {
                    if (guests[g]->stage() != LobbyGuest::Stage::Playing || guests[g]->start().match != host.match()) {
                        std::printf("  %s, match %d: guest %zu never started (stage %d, its match %u, the host's %u%s%s)\n",
                                    mode.name.c_str(), played + 1, g + 1, static_cast<int>(guests[g]->stage()),
                                    guests[g]->start().match, host.match(), guests[g]->problem().empty() ? "" : ": ",
                                    guests[g]->problem().c_str());
                        failed = true;
                        continue;
                    }
                    members[g + 1] = member_for(guests[g]->start(), network.endpoint(static_cast<int>(g) + 1),
                                                match_seed + g + 1);
                }

                int frame = 0;
                std::uint32_t progress = 0;  // the least confirmed frame among the members
                int progressed_at = 0;
                for (; frame < frames && !failed; ++frame) {
                    run_lobby(&members);
                    bool over = true;
                    std::uint32_t confirmed = std::numeric_limits<std::uint32_t>::max();
                    for (Member& member : members) {
                        if (!member.net) continue;
                        NetSession& net = *member.net;
                        if (net.problem() != NetProblem::None) {
                            std::printf("  %s, match %d, frame %u: %s\n", mode.name.c_str(), played + 1,
                                        net.session().frame(), net.problem_detail().c_str());
                            failed = true;
                            break;
                        }
                        if (!net.should_wait() && net.can_advance()) {
                            const Match& seen = net.session().current();
                            for (std::size_t k = 0; k < member.seats.size(); ++k) {
                                const PlayerInput input = seen.stage == MatchStage::Fighting
                                                              ? member.bots[k].act(seen.game, mode.config, member.seats[k])
                                                              : PlayerInput{};
                                net.add_local_input(member.seats[k], input);
                            }
                            net.advance();
                        }
                        if (!net.session().current().over()) over = false;
                        confirmed = std::min(confirmed, net.session().confirmed_frame());
                    }
                    if (over || failed) break;
                    if (confirmed > progress) {
                        progress = confirmed;
                        progressed_at = frame;
                    } else if (frame - progressed_at >= kStuckFrames) {
                        std::printf("  %s, match %d, frame %d: STUCK, nothing confirmed past frame %u for %d s\n",
                                    mode.name.c_str(), played + 1, frame, progress, kStuckFrames / 60);
                        failed = true;
                    }
                }
                if (failed) ++problems;
                ++played;
                Tally& tally = tallies[index];
                ++tally.matches;
                tally.frames += frame;
                for (const Member& member : members) {
                    if (member.net) tally.rollbacks += member.net->session().rollbacks();
                }
            }
            sent += network.sent();
            dropped += network.dropped();
        }
        if (!any) break;
        if (minutes <= 0.0 && matches == 0) break;
    }

    std::printf("  %-16s %8s %10s %12s\n", "mode", "matches", "frames", "rollbacks");
    for (std::size_t i = 0; i < modes.size(); ++i) {
        if (tallies[i].matches == 0) continue;
        std::printf("  %-16s %8d %10ld %12llu\n", modes[i].name.c_str(), tallies[i].matches, tallies[i].frames,
                    tallies[i].rollbacks);
    }
    std::printf("%s: %d match%s, %d problem%s, %llu datagrams sent, %llu dropped\n", problems == 0 ? "ok" : "FAILED",
                played, played == 1 ? "" : "es", problems, problems == 1 ? "" : "s", sent, dropped);
    return problems == 0 ? 0 : 1;
}
