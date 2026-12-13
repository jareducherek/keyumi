// Matches, rollback, and netplay: a match is a deterministic function of its
// inputs, a rollback session ends on the same confirmed states however late
// its inputs arrive, and peers over a bad network agree on every frame.

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "keyumi/config_io.hpp"
#include "keyumi/lobby.hpp"
#include "keyumi/match.hpp"
#include "keyumi/netplay.hpp"
#include "keyumi/policy.hpp"
#include "keyumi/rollback.hpp"
#include "keyumi/simulation.hpp"
#include "keyumi/version.hpp"
#include "test_harness.hpp"

using namespace keyumi;

namespace {

const std::string kConfigDir = std::string(KEYUMI_SOURCE_DIR) + "/config";

GameConfig mode(const std::string& name) {
    GameConfig config;
    ConfigParseResult result;
    config_load_file(kConfigDir + "/modes/" + name + ".toml", config, result);
    for (const std::string& error : result.errors) std::printf("      %s\n", error.c_str());
    return config;
}

// Busy, varied inputs from a seeded generator, so a seat changes its mind
// often and predictions are wrong often.
PlayerInput noisy(Rng& rng, const PlayerInput& previous) {
    if (rng.below(4) != 0) return previous;
    PlayerInput input;
    input.move_x = static_cast<std::int8_t>(static_cast<int>(rng.below(3)) - 1);
    input.move_y = static_cast<std::int8_t>(static_cast<int>(rng.below(3)) - 1);
    input.buttons = static_cast<std::uint8_t>(rng.below(16));
    input.aim = static_cast<angle_t>(rng.below(65536));
    return input;
}

// One peer: a net session and the seats it plays, each driven by a bot
// acting on whatever this peer currently believes the state to be.
struct Peer {
    std::unique_ptr<NetSession> net;
    std::vector<int> seats;
    std::vector<ScriptedPolicy> bots;
    Rng noise;
    PlayerInput last[kMaxPlayers] = {};
    bool use_bots = true;
    bool obey_sync = false;   // skip a frame when time sync asks
    int slow_every = 0;       // miss a frame this often, as a slower machine would
    int clock = 0;
    int waited = 0;
    int stalled = 0;

    void step(const GameConfig& config) {
        RollbackSession& session = net->session();
        ++clock;
        if (slow_every > 0 && clock % slow_every == 0) return;
        if (obey_sync && net->should_wait()) {
            ++waited;
            return;
        }
        if (!net->can_advance()) {
            ++stalled;
            return;
        }
        for (std::size_t i = 0; i < seats.size(); ++i) {
            const int seat = seats[i];
            PlayerInput input = use_bots ? bots[i].act(session.current().game, config, seat) : noisy(noise, last[seat]);
            last[seat] = input;
            session.add_local_input(seat, input);
        }
        net->advance();
    }
};

struct Mesh {
    LoopbackNetwork network;
    std::vector<Peer> peers;
    // Peer 0's confirmed inputs, frame by frame, logged as they confirm: the
    // session itself only keeps a window of them.
    std::vector<std::vector<PlayerInput>> confirmed;

    Mesh(const GameConfig& config, const MatchRules& rules, int peer_count, LoopbackNetwork::Conditions conditions,
         RollbackOptions options, bool use_bots, std::uint64_t seed = 77)
        : network(peer_count, conditions, seed) {
        const int seats = config.active_players();
        peers.resize(static_cast<std::size_t>(peer_count));
        std::uint32_t masks[kMaxPlayers] = {};
        for (int seat = 0; seat < seats; ++seat) masks[seat % peer_count] |= 1u << seat;
        for (int id = 0; id < peer_count; ++id) {
            Peer& peer = peers[static_cast<std::size_t>(id)];
            std::vector<NetPeer> others;
            for (int other = 0; other < peer_count; ++other) {
                if (other != id) others.push_back(NetPeer{other, masks[other]});
            }
            peer.net = std::make_unique<NetSession>(config, rules, seed, masks[id], others, network.endpoint(id), options);
            for (int seat = 0; seat < seats; ++seat) {
                if ((masks[id] & (1u << seat)) == 0) continue;
                peer.seats.push_back(seat);
                peer.bots.emplace_back(0.8);
                peer.bots.back().reset(seed + static_cast<std::uint64_t>(seat));
            }
            peer.noise.seed(seed * 31 + static_cast<std::uint64_t>(id));
            peer.use_bots = use_bots;
        }
    }

    // One frame of wall time: everyone hears what arrived, plays a frame if
    // they can, and sends.
    void frame(const GameConfig& config) {
        network.advance(1000.0 / 60.0);
        for (Peer& peer : peers) peer.net->poll(network.now());
        for (Peer& peer : peers) peer.step(config);
        for (Peer& peer : peers) peer.net->poll(network.now());
        const RollbackSession& first = peers[0].net->session();
        const std::uint32_t until = std::min(first.confirmed_frame(), first.frame());
        while (confirmed.size() < until) {
            std::vector<PlayerInput> inputs(kMaxPlayers);
            first.confirmed_inputs(static_cast<std::uint32_t>(confirmed.size()), inputs.data());
            confirmed.push_back(inputs);
        }
    }
};

// Plays the logged confirmed inputs from the start, with nothing late, and
// returns the match hash at the start of `frame`.
std::uint64_t reference_hash(const GameConfig& config, const MatchRules& rules, std::uint64_t seed, const Mesh& mesh,
                             std::uint32_t frame) {
    static Match match;
    MatchRules adjusted = rules;
    adjusted.round_over_ticks =
        std::max(adjusted.round_over_ticks, mesh.peers[0].net->session().options().max_prediction + 1);
    match_start(match, config, adjusted, seed);
    for (std::uint32_t f = 0; f < frame; ++f) match_tick(match, config, adjusted, mesh.confirmed[f].data());
    return match_hash(match);
}

}  // namespace

KEYUMI_TEST(a_match_counts_down_plays_rounds_and_ends) {
    GameConfig config;
    config.round_time = 30;  // idle rounds end on the clock as draws
    MatchRules rules;
    rules.best_of = 3;
    rules.countdown_ticks = 10;
    rules.round_over_ticks = 5;
    static Match match;
    match_start(match, config, rules, 9);
    CHECK(match.stage == MatchStage::Countdown);
    CHECK_EQ(match.round, 1);

    const PlayerInput idle[kMaxPlayers] = {};
    int rounds_begun = 1;
    int ticks = 0;
    while (!match.over() && ticks < 10000) {
        if (match_tick(match, config, rules, idle)) ++rounds_begun;
        ++ticks;
    }
    // Draws award nobody, so the match runs to its limit of best_of + 2.
    CHECK(match.over());
    CHECK_EQ(match.rounds_played, match_round_limit(config, rules));
    CHECK_EQ(rounds_begun, 5);
    // Countdown, then round_time ticks of play, then the pause, every round.
    CHECK_EQ(ticks, 5 * (10 + 30 + 5));

    // The same inputs give the same match.
    static Match again;
    match_start(again, config, rules, 9);
    for (int i = 0; i < ticks; ++i) match_tick(again, config, rules, idle);
    CHECK_EQ(match_hash(again), match_hash(match));
}

KEYUMI_TEST(a_ruleset_can_set_the_rounds_a_match_needs) {
    GameConfig config;
    MatchRules rules;
    rules.best_of = 3;
    CHECK_EQ(match_rounds_to_win(config, rules), 2);
    config.rounds_to_win = 3;
    CHECK_EQ(match_rounds_to_win(config, rules), 3);
    // Four players each a round short, one more to settle it, and two spare.
    config.player_count = 4;
    CHECK_EQ(match_round_limit(config, rules), 2 * 4 + 3);
    config.mode = kModePvm;
    CHECK_EQ(match_rounds_to_win(config, rules), 1);
}

KEYUMI_TEST(bot_rounds_follow_each_other_in_two_seconds_without_a_key) {
    // A best of five between bots on the standard rules: each round ends the
    // moment it is decided, and the next is fighting within the two beats.
    const GameConfig config;
    const MatchRules rules{5, MatchRules{}.countdown_ticks, MatchRules{}.round_over_ticks};
    CHECK(rules.countdown_ticks + rules.round_over_ticks <= 2 * kTickRate);
    static Match match;
    match_start(match, config, rules, 4);
    ScriptedPolicy bots[2] = {ScriptedPolicy(0.8), ScriptedPolicy(0.8)};
    bots[0].reset(1);
    bots[1].reset(2);
    int decided_at = -1;
    int longest_gap = 0;
    int rounds = 0;
    for (int tick = 0; tick < 60 * kTickRate && !match.over(); ++tick) {
        PlayerInput inputs[kMaxPlayers] = {};
        if (match.fighting()) {
            for (int seat = 0; seat < 2; ++seat) inputs[seat] = bots[seat].act(match.game, config, seat);
        }
        const bool was_fighting = match.fighting();
        match_tick(match, config, rules, inputs);
        if (was_fighting && !match.fighting()) {
            decided_at = tick;
            ++rounds;
        }
        if (!was_fighting && match.fighting() && decided_at >= 0) {
            longest_gap = std::max(longest_gap, tick - decided_at);
            decided_at = -1;
        }
    }
    std::printf("      %d rounds back to back, at most %d ticks from one to the next\n", rounds, longest_gap);
    CHECK(match.over());
    CHECK(rounds >= 3);
    CHECK(longest_gap <= 2 * kTickRate);
}

KEYUMI_TEST(everyone_falling_in_a_mission_restarts_the_stage_at_once) {
    for (const char* rule : {"stage", "mission"}) {
        GameConfig config;
        ConfigParseResult result;
        CHECK(config_load_file(std::string(KEYUMI_SOURCE_DIR) + "/config/campaign/02_wolf_run.toml", config, result));
        CHECK(config_apply_text(std::string("[match]\nstage_retry = \"") + rule + "\"\n", config).ok);
        const MatchRules rules;
        static Match match;
        match_start(match, config, rules, 7);
        const PlayerInput idle[kMaxPlayers] = {};
        while (!match.fighting()) match_tick(match, config, rules, idle);
        // On the second stage, everyone goes down.
        match.game.stage.index = 1;
        for (int seat = 0; seat < config.active_players(); ++seat) match.game.players[seat].alive = 0;
        match_tick(match, config, rules, idle);
        CHECK(match.stage == MatchStage::RoundOver);
        CHECK_EQ(match.retries, 1);
        int ticks = 0;
        while (!match.fighting() && ticks < 600) {
            match_tick(match, config, rules, idle);
            ++ticks;
        }
        CHECK(!match.over());
        CHECK(ticks < 2 * kTickRate);
        CHECK_EQ(match.game.stage.index, std::string(rule) == "stage" ? 1 : 0);
        for (int seat = 0; seat < config.active_players(); ++seat) CHECK_EQ(match.game.players[seat].alive, 1);
    }

    // With no retry, the run is over.
    GameConfig config;
    ConfigParseResult result;
    CHECK(config_load_file(std::string(KEYUMI_SOURCE_DIR) + "/config/modes/coop_stages.toml", config, result));
    const MatchRules rules;
    static Match match;
    match_start(match, config, rules, 7);
    const PlayerInput idle[kMaxPlayers] = {};
    while (!match.fighting()) match_tick(match, config, rules, idle);
    for (int seat = 0; seat < config.active_players(); ++seat) match.game.players[seat].alive = 0;
    for (int i = 0; i < 300 && !match.over(); ++i) match_tick(match, config, rules, idle);
    CHECK(match.over());
}

KEYUMI_TEST(a_session_with_every_seat_local_is_a_plain_match) {
    const GameConfig config = mode("duel");
    const MatchRules rules;
    RollbackSession session(config, rules, 5, 0b11, RollbackOptions{2, 8});
    static Match plain;
    MatchRules adjusted = rules;
    match_start(plain, config, adjusted, 5);

    Rng rng;
    rng.seed(3);
    PlayerInput last[kMaxPlayers] = {};
    std::vector<std::vector<PlayerInput>> given(1000, std::vector<PlayerInput>(kMaxPlayers));
    for (std::uint32_t frame = 0; frame < 1000; ++frame) {
        CHECK(session.can_advance());
        for (int seat = 0; seat < 2; ++seat) {
            last[seat] = noisy(rng, last[seat]);
            session.add_local_input(seat, last[seat]);
            given[frame][static_cast<std::size_t>(seat)] = last[seat];
        }
        session.advance();
    }
    // The delay shifts every input later by two frames and never predicts.
    PlayerInput inputs[kMaxPlayers];
    for (std::uint32_t frame = 0; frame < 1000; ++frame) {
        for (int seat = 0; seat < kMaxPlayers; ++seat) {
            inputs[seat] = frame >= 2 && seat < 2 ? given[frame - 2][static_cast<std::size_t>(seat)] : PlayerInput{};
        }
        match_tick(plain, config, adjusted, inputs);
    }
    CHECK_EQ(match_hash(session.current()), match_hash(plain));
    CHECK_EQ(session.rollbacks(), 0u);
}

KEYUMI_TEST(two_peers_on_a_bad_connection_agree_on_every_confirmed_frame) {
    const GameConfig config = mode("duel");
    const MatchRules rules;
    // 60 to 140 ms each way, a tenth of packets lost, some doubled.
    Mesh mesh(config, rules, 2, LoopbackNetwork::Conditions{60.0, 80.0, 0.1, 0.05}, RollbackOptions{2, 8}, false);
    for (int i = 0; i < 2400; ++i) mesh.frame(config);

    const RollbackSession& a = mesh.peers[0].net->session();
    const RollbackSession& b = mesh.peers[1].net->session();
    std::printf("      peer frames %u and %u, confirmed %u and %u, %llu rollbacks, %llu frames resimulated\n", a.frame(),
                b.frame(), a.confirmed_frame(), b.confirmed_frame(), static_cast<unsigned long long>(a.rollbacks()),
                static_cast<unsigned long long>(a.frames_resimulated()));
    CHECK(mesh.peers[0].net->problem() == NetProblem::None);
    CHECK(mesh.peers[1].net->problem() == NetProblem::None);
    CHECK(a.frame() > 1500);
    CHECK(a.rollbacks() > 50);

    // Every recent confirmed frame hashes the same on both peers, and the
    // same as replaying the confirmed inputs with nothing late at all.
    const std::uint32_t confirmed = std::min(a.confirmed_frame(), b.confirmed_frame());
    int compared = 0;
    for (std::uint32_t frame = confirmed > 200 ? confirmed - 200 : 0; frame <= confirmed; frame += 10) {
        std::uint64_t ha = 0, hb = 0;
        if (!a.confirmed_hash(frame, ha) || !b.confirmed_hash(frame, hb)) continue;
        CHECK_EQ(ha, hb);
        ++compared;
    }
    CHECK(compared > 10);
    std::uint64_t last = 0;
    CHECK(a.confirmed_hash(confirmed, last));
    CHECK(mesh.confirmed.size() >= confirmed);
    CHECK_EQ(last, reference_hash(config, rules, 77, mesh, confirmed));
}

KEYUMI_TEST(four_peers_with_bots_agree_through_a_pvm_stage) {
    // Bots act on each peer's own predicted state, so what they send depends
    // on guesses; only the confirmed history has to agree.
    GameConfig config = mode("coop_stages");
    config.player_count = 4;
    const MatchRules rules;
    Mesh mesh(config, rules, 4, LoopbackNetwork::Conditions{30.0, 50.0, 0.05, 0.0}, RollbackOptions{2, 8}, true);
    for (int i = 0; i < 1500; ++i) mesh.frame(config);

    std::uint32_t confirmed = 0xFFFFFFFFu;
    for (const Peer& peer : mesh.peers) {
        CHECK(peer.net->problem() == NetProblem::None);
        confirmed = std::min(confirmed, peer.net->session().confirmed_frame());
    }
    CHECK(confirmed > 1000);
    std::uint64_t first = 0;
    CHECK(mesh.peers[0].net->session().confirmed_hash(confirmed, first));
    for (const Peer& peer : mesh.peers) {
        std::uint64_t hash = 0;
        CHECK(peer.net->session().confirmed_hash(confirmed, hash));
        CHECK_EQ(hash, first);
    }
    CHECK_EQ(first, reference_hash(config, rules, 77, mesh, confirmed));
    // There really were monsters to agree about.
    CHECK(mesh.peers[0].net->session().current().game.stage.index > 0 ||
          monsters_alive(mesh.peers[0].net->session().current().game) > 0);
}

KEYUMI_TEST(time_sync_keeps_a_fast_peer_from_running_ahead) {
    // Peer 1 runs 2.5% slow. Without time sync, peer 0 keeps hitting the
    // prediction cap and stalls there; obeying it, peer 0 waits a frame now
    // and then instead and stays close behind its own inputs.
    const GameConfig config = mode("duel");
    const MatchRules rules;
    const auto run = [&](bool obey, double& depth, int& stalls, int& waits, double& round_trip) {
        Mesh mesh(config, rules, 2, LoopbackNetwork::Conditions{40.0, 10.0, 0.0, 0.0}, RollbackOptions{2, 8}, false);
        mesh.peers[0].obey_sync = obey;
        mesh.peers[1].slow_every = 40;
        double total = 0.0;
        int samples = 0;
        for (int i = 0; i < 1800; ++i) {
            mesh.frame(config);
            if (i < 600) continue;
            const RollbackSession& a = mesh.peers[0].net->session();
            total += static_cast<double>(a.frame() - std::min(a.frame(), a.confirmed_frame()));
            ++samples;
        }
        depth = total / samples;
        stalls = mesh.peers[0].stalled;
        waits = mesh.peers[0].waited;
        round_trip = mesh.peers[0].net->round_trip_ms(1);
    };
    double free_depth = 0.0, synced_depth = 0.0, round_trip = 0.0;
    int free_stalls = 0, synced_stalls = 0, free_waits = 0, synced_waits = 0;
    run(false, free_depth, free_stalls, free_waits, round_trip);
    run(true, synced_depth, synced_stalls, synced_waits, round_trip);
    std::printf("      without sync: %.1f frames predicted on average, %d stalls\n", free_depth, free_stalls);
    std::printf("      with sync:    %.1f frames predicted on average, %d stalls, %d waits; round trip %.0f ms\n",
                synced_depth, synced_stalls, synced_waits, round_trip);
    CHECK(synced_waits > 10);
    CHECK(synced_stalls < free_stalls / 2);
    CHECK(synced_depth < free_depth);
    // 80 to 100 ms there and back, measured from the stamps.
    CHECK(round_trip > 70.0 && round_trip < 120.0);
}

KEYUMI_TEST(a_peer_with_a_different_ruleset_is_refused) {
    const GameConfig config = mode("duel");
    GameConfig other = config;
    other.players[0].sword_damage += 1;
    const MatchRules rules;
    LoopbackNetwork network(2, LoopbackNetwork::Conditions{20.0, 0.0, 0.0, 0.0}, 1);
    NetSession a(config, rules, 5, 0b01, {NetPeer{1, 0b10}}, network.endpoint(0));
    NetSession b(other, rules, 5, 0b10, {NetPeer{0, 0b01}}, network.endpoint(1));
    for (int i = 0; i < 30; ++i) {
        network.advance(16.0);
        a.poll(network.now());
        b.poll(network.now());
    }
    CHECK(!a.connected());
    CHECK(a.problem() == NetProblem::SetupMismatch);
    CHECK(a.problem_detail().find("ruleset") != std::string::npos);
    CHECK(!a.can_advance());
}

KEYUMI_TEST(a_desync_is_caught_on_the_next_hash_exchange) {
    const GameConfig config = mode("duel");
    const MatchRules rules;
    Mesh mesh(config, rules, 2, LoopbackNetwork::Conditions{20.0, 10.0, 0.0, 0.0}, RollbackOptions{2, 8}, false);
    for (int i = 0; i < 300; ++i) mesh.frame(config);
    CHECK(mesh.peers[0].net->problem() == NetProblem::None);

    // Something only one peer sees, as a determinism bug would be.
    RollbackSession& b = mesh.peers[1].net->session();
    auto& tampered = const_cast<Match&>(b.current());
    tampered.game.players[0].hp -= 1;
    for (int i = 0; i < 200; ++i) mesh.frame(config);
    const bool caught = mesh.peers[0].net->problem() == NetProblem::Desync ||
                        mesh.peers[1].net->problem() == NetProblem::Desync;
    CHECK(caught);
    // Whoever caught it knows which peer it was with, to name them.
    for (const auto& peer : mesh.peers) {
        if (peer.net->problem() == NetProblem::Desync) CHECK(peer.net->problem_peer() >= 0);
    }
}

KEYUMI_TEST(a_silent_peer_stalls_the_match_instead_of_running_away) {
    const GameConfig config = mode("duel");
    const MatchRules rules;
    Mesh mesh(config, rules, 2, LoopbackNetwork::Conditions{20.0, 0.0, 0.0, 0.0}, RollbackOptions{2, 8}, false);
    for (int i = 0; i < 120; ++i) mesh.frame(config);
    const std::uint32_t confirmed = mesh.peers[0].net->session().confirmed_frame();

    // Peer 1 stops: peer 0 predicts at most eight frames past what it knows.
    LoopbackNetwork::Conditions dead{20.0, 0.0, 1.0, 0.0};
    mesh.network.set_conditions(dead);
    for (int i = 0; i < 120; ++i) {
        mesh.network.advance(1000.0 / 60.0);
        mesh.peers[0].net->poll(mesh.network.now());
        mesh.peers[0].step(config);
        mesh.peers[0].net->poll(mesh.network.now());
    }
    const RollbackSession& a = mesh.peers[0].net->session();
    CHECK(a.frame() <= a.confirmed_frame() + 8);
    CHECK(a.confirmed_frame() <= confirmed + 12);
    CHECK(!mesh.peers[0].net->can_advance());
    // The silent one is the one named, quiet for the two seconds it has been.
    CHECK(mesh.peers[0].net->quietest_peer(mesh.network.now()) >= 0);
    CHECK(mesh.peers[0].net->silence_ms(mesh.network.now()) > 1500.0);
}

// ---------------------------------------------------------------------------
// The lobby
// ---------------------------------------------------------------------------

namespace {

// Hands each waiting datagram to the lobby or the session it is for.
template <typename Lobby>
void pump(Transport& transport, Lobby& lobby, NetSession* session, double now) {
    int from = 0;
    std::vector<std::uint8_t> datagram;
    while (transport.receive(from, datagram)) {
        if (is_lobby_datagram(datagram)) {
            lobby.receive(from, datagram, now);
        } else if (session != nullptr) {
            session->receive(from, datagram, now);
        }
    }
    lobby.flush(now);
    if (session != nullptr) session->flush(now);
}

}  // namespace

KEYUMI_TEST(guests_join_fetch_the_ruleset_and_play_the_hosts_match) {
    GameConfig config = mode("coop_stages");
    config.player_count = 4;
    config.players[0].max_hp = 117;  // tuned on the host, so the files alone would not match
    const MatchRules rules;
    const RollbackOptions options{2, 8};
    LoopbackNetwork network(4, LoopbackNetwork::Conditions{25.0, 25.0, 0.15, 0.05}, 5);

    LobbyHost host(network.endpoint(0), config, rules, options, 99, "host", "Co-op stages");
    std::vector<std::unique_ptr<LobbyGuest>> guests;
    for (int id = 1; id <= 3; ++id) {
        guests.push_back(std::make_unique<LobbyGuest>(network.endpoint(id), network.endpoint(id).add_peer("loop:0"),
                                                      "guest " + std::to_string(id)));
    }
    for (int i = 0; i < 600 && (!host.can_start() || i < 30); ++i) {
        network.advance(16.0);
        pump(network.endpoint(0), host, nullptr, network.now());
        for (int id = 1; id <= 3; ++id) pump(network.endpoint(id), *guests[static_cast<std::size_t>(id - 1)], nullptr, network.now());
    }
    CHECK_EQ(host.members().size(), std::size_t{4});
    CHECK(host.can_start());
    for (const auto& guest : guests) CHECK(guest->stage() == LobbyGuest::Stage::Waiting);
    CHECK_EQ(host.open_seats(), 0);

    // Everyone starts, with the same rules and seats that cover the match.
    std::vector<LobbyStart> setups;
    setups.push_back(host.start(network.now()));
    for (int i = 0; i < 300 && !host.all_started(); ++i) {
        network.advance(16.0);
        pump(network.endpoint(0), host, nullptr, network.now());
        for (int id = 1; id <= 3; ++id) pump(network.endpoint(id), *guests[static_cast<std::size_t>(id - 1)], nullptr, network.now());
    }
    CHECK(host.all_started());
    std::uint32_t covered = 0;
    for (const auto& guest : guests) {
        CHECK(guest->stage() == LobbyGuest::Stage::Playing);
        setups.push_back(guest->start());
    }
    for (const LobbyStart& setup : setups) {
        CHECK_EQ(setup.config.hash(), config.hash());
        CHECK_EQ(setup.seed, 99u);
        CHECK_EQ(setup.match, 1u);
        CHECK_EQ(setup.peers.size(), std::size_t{3});
        CHECK((covered & setup.local_seats) == 0);
        covered |= setup.local_seats;
    }
    CHECK_EQ(covered, 0b1111u);

    // And the match they agreed on plays out the same everywhere.
    std::vector<std::unique_ptr<NetSession>> sessions;
    for (int id = 0; id < 4; ++id) {
        const LobbyStart& setup = setups[static_cast<std::size_t>(id)];
        sessions.push_back(std::make_unique<NetSession>(setup.config, setup.rules, setup.seed, setup.local_seats,
                                                        setup.peers, network.endpoint(id), setup.options, setup.match));
    }
    Rng rng;
    rng.seed(4);
    PlayerInput last[kMaxPlayers] = {};
    for (int i = 0; i < 900; ++i) {
        network.advance(1000.0 / 60.0);
        pump(network.endpoint(0), host, sessions[0].get(), network.now());
        for (int id = 1; id <= 3; ++id) {
            pump(network.endpoint(id), *guests[static_cast<std::size_t>(id - 1)], sessions[static_cast<std::size_t>(id)].get(), network.now());
        }
        for (int id = 0; id < 4; ++id) {
            NetSession& net = *sessions[static_cast<std::size_t>(id)];
            if (!net.can_advance()) continue;
            for (int seat = 0; seat < 4; ++seat) {
                if ((setups[static_cast<std::size_t>(id)].local_seats & (1u << seat)) == 0) continue;
                last[seat] = noisy(rng, last[seat]);
                net.add_local_input(seat, last[seat]);
            }
            net.advance();
        }
    }
    std::uint32_t confirmed = 0xFFFFFFFFu;
    for (const auto& net : sessions) {
        CHECK(net->problem() == NetProblem::None);
        confirmed = std::min(confirmed, net->session().confirmed_frame());
    }
    CHECK(confirmed > 600);
    std::uint64_t first = 0;
    CHECK(sessions[0]->session().confirmed_hash(confirmed, first));
    for (const auto& net : sessions) {
        std::uint64_t hash = 0;
        CHECK(net->session().confirmed_hash(confirmed, hash));
        CHECK_EQ(hash, first);
    }
}

namespace {

// True when two texts match, saying how they differ when they do not.
bool same_text(const std::string& actual, const std::string& expected) {
    if (actual == expected) return true;
    std::printf("      got:      \"%s\"\n      expected: \"%s\"\n", actual.c_str(), expected.c_str());
    return false;
}

// A host and its guests on one network, pumped together.
struct LobbyNet {
    explicit LobbyNet(int guests, const GameConfig& config, double latency = 10.0)
        : network(guests + 2, LoopbackNetwork::Conditions{latency, 0.0, 0.0, 0.0}, 1),
          host(network.endpoint(0), config, MatchRules{}, RollbackOptions{2, 8}, 7, "host", "Duel") {
        for (int id = 1; id <= guests; ++id) join(id);
    }
    void join(int id) {
        guests.push_back(std::make_unique<LobbyGuest>(network.endpoint(id), network.endpoint(id).add_peer("loop:0"),
                                                      "guest " + std::to_string(id)));
    }
    LobbyGuest& guest(int id) { return *guests[static_cast<std::size_t>(id - 1)]; }
    // Runs `frames` frames, with each member's session if it has one.
    void run(int frames, std::vector<NetSession*> sessions = {}) {
        sessions.resize(guests.size() + 1, nullptr);
        for (int i = 0; i < frames; ++i) {
            network.advance(16.0);
            pump(network.endpoint(0), host, sessions[0], network.now());
            for (std::size_t id = 1; id <= guests.size(); ++id) {
                pump(network.endpoint(static_cast<int>(id)), *guests[id - 1], sessions[id], network.now());
            }
        }
    }

    LoopbackNetwork network;
    LobbyHost host;
    std::vector<std::unique_ptr<LobbyGuest>> guests;
};

std::unique_ptr<NetSession> session_for(const LobbyStart& setup, Transport& transport) {
    return std::make_unique<NetSession>(setup.config, setup.rules, setup.seed, setup.local_seats, setup.peers, transport,
                                        setup.options, setup.match);
}

// Plays both sides of a two-member match for `frames` frames.
void play(LobbyNet& lobby, NetSession& host, NetSession& guest, int frames) {
    for (int i = 0; i < frames; ++i) {
        lobby.run(1, {&host, &guest});
        for (NetSession* net : {&host, &guest}) {
            if (!net->can_advance()) continue;
            for (int seat = 0; seat < kMaxPlayers; ++seat) {
                if ((net->session().local_seats() & (1u << seat)) != 0) net->add_local_input(seat, PlayerInput{});
            }
            net->advance();
        }
    }
}

}  // namespace

KEYUMI_TEST(a_lobby_seats_what_its_ruleset_allows_and_a_probe_finds_the_host) {
    // A duel has two seats: the second guest is turned away, saying why,
    // rather than let in to sit out every match.
    LobbyNet lobby(2, mode("duel"));
    lobby.run(60);
    CHECK(lobby.guest(1).stage() == LobbyGuest::Stage::Waiting);
    CHECK(lobby.guest(2).stage() == LobbyGuest::Stage::Refused);
    CHECK(same_text(lobby.guest(2).problem(),
                    "No open seats: Duel seats 2, all taken. Ask the host to pick a mode with more seats."));
    CHECK_EQ(lobby.host.members().size(), std::size_t{2});
    CHECK(lobby.host.can_start());

    lobby.network.endpoint(3).send(0, lobby_probe());
    lobby.run(5);
    LobbyBeacon beacon;
    bool found = false;
    int from = 0;
    std::vector<std::uint8_t> datagram;
    while (lobby.network.endpoint(3).receive(from, datagram)) found = found || read_beacon(datagram, beacon);
    CHECK(found);
    CHECK_EQ(beacon.title, std::string("Duel"));
    CHECK_EQ(beacon.host_name, std::string("host"));
    CHECK_EQ(beacon.members, 2);
    CHECK_EQ(beacon.open_seats, 0);

    // With a third seat, a third member joins.
    GameConfig bigger = mode("duel");
    bigger.player_count = 3;
    lobby.host.set_ruleset(bigger, "Three-way duel");
    CHECK(!lobby.host.can_start());  // the guest fetches it first
    lobby.join(3);
    lobby.run(60);
    CHECK(lobby.host.can_start());
    CHECK_EQ(lobby.host.members().size(), std::size_t{3});
    CHECK_EQ(lobby.host.members()[2].seats, 0b100u);
    CHECK_EQ(lobby.guest(3).config().hash(), bigger.hash());
    CHECK_EQ(lobby.guest(3).title(), std::string("Three-way duel"));

    // Back to two seats with three here: the last to join sits out, and the
    // host is told what to do about it.
    lobby.host.set_ruleset(mode("duel"), "Duel");
    lobby.run(60);
    CHECK(!lobby.host.can_start());
    CHECK_EQ(lobby.host.start_problem(),
             std::string("Duel seats 2; 3 are here: pick a mode with more seats, or remove someone"));
    CHECK_EQ(lobby.host.members()[2].seats, 0u);
}

KEYUMI_TEST(a_lobby_plays_match_after_match_and_changes_mode_between) {
    LobbyNet lobby(1, mode("duel"));
    lobby.run(60);
    CHECK(lobby.host.can_start());

    const LobbyStart first_host = lobby.host.start(lobby.network.now());
    lobby.run(20);
    CHECK(lobby.guest(1).stage() == LobbyGuest::Stage::Playing);
    const LobbyStart first_guest = lobby.guest(1).start();
    CHECK_EQ(first_guest.match, 1u);
    auto host_one = session_for(first_host, lobby.network.endpoint(0));
    auto guest_one = session_for(first_guest, lobby.network.endpoint(1));
    play(lobby, *host_one, *guest_one, 200);
    CHECK(host_one->session().confirmed_frame() > 150);

    // The results are in; the host sends everyone back and picks another mode.
    lobby.host.end_match("Player 1 won");
    lobby.run(20, {host_one.get(), guest_one.get()});
    CHECK(lobby.guest(1).stage() == LobbyGuest::Stage::Waiting);
    CHECK_EQ(lobby.guest(1).notice(), std::string("Player 1 won"));
    const GameConfig swords = mode("sword_duel");
    lobby.host.set_ruleset(swords, "Sword duel");
    lobby.run(60);
    CHECK(lobby.host.can_start());
    CHECK_EQ(lobby.guest(1).config().hash(), swords.hash());

    // The second match, with the first one's sessions still sending: what
    // they send is for match 1 and is ignored, not taken for a bad setup.
    const LobbyStart second_host = lobby.host.start(lobby.network.now());
    lobby.run(20, {host_one.get(), guest_one.get()});
    CHECK(lobby.guest(1).stage() == LobbyGuest::Stage::Playing);
    const LobbyStart second_guest = lobby.guest(1).start();
    CHECK_EQ(second_guest.match, 2u);
    CHECK(second_guest.seed == second_host.seed && second_guest.seed != first_guest.seed);
    CHECK_EQ(second_guest.config.hash(), swords.hash());
    auto host_two = session_for(second_host, lobby.network.endpoint(0));
    auto guest_two = session_for(second_guest, lobby.network.endpoint(1));
    for (int i = 0; i < 200; ++i) {
        host_one->flush(lobby.network.now());
        guest_one->flush(lobby.network.now());
        play(lobby, *host_two, *guest_two, 1);
    }
    CHECK(host_two->problem() == NetProblem::None);
    CHECK(guest_two->problem() == NetProblem::None);
    CHECK(guest_two->session().confirmed_frame() > 150);

    // A rematch straight from the results, then the guest's match fails.
    const LobbyStart third_host = lobby.host.start(lobby.network.now());
    lobby.run(20);
    CHECK_EQ(lobby.guest(1).start().match, 3u);
    CHECK_EQ(third_host.match, 3u);
    lobby.guest(1).abandon("a desync");
    lobby.run(20);
    CHECK(!lobby.host.playing());
    CHECK_EQ(lobby.host.notice(), std::string("guest 1's match failed: a desync"));
    CHECK(lobby.guest(1).stage() == LobbyGuest::Stage::Waiting);
}

KEYUMI_TEST(someone_joining_during_a_match_plays_the_next_one) {
    GameConfig config = mode("duel");
    config.player_count = 3;
    LobbyNet lobby(1, config);
    lobby.run(60);
    lobby.host.start(lobby.network.now());
    lobby.run(20);
    lobby.join(2);
    lobby.run(60);
    CHECK(lobby.guest(2).stage() == LobbyGuest::Stage::Waiting);
    CHECK(lobby.guest(2).host_playing());
    CHECK_EQ(lobby.host.members()[2].seats, 0u);  // not in this match
    CHECK(lobby.host.all_started());
    lobby.host.end_match({});
    lobby.run(20);
    CHECK_EQ(lobby.host.members()[2].seats, 0b100u);
    const LobbyStart next = lobby.host.start(lobby.network.now());
    lobby.run(20);
    CHECK(lobby.guest(2).stage() == LobbyGuest::Stage::Playing);
    CHECK_EQ(lobby.guest(2).start().match, 2u);
    CHECK_EQ(next.peers.size(), std::size_t{2});
}

KEYUMI_TEST(a_guest_that_leaves_mid_match_ends_it) {
    LobbyNet lobby(1, mode("duel"));
    lobby.run(60);
    lobby.host.start(lobby.network.now());
    lobby.run(20);
    CHECK(lobby.host.playing());
    for (int i = 0; i < 600; ++i) {  // nearly ten seconds with the guest gone
        lobby.network.advance(16.0);
        pump(lobby.network.endpoint(0), lobby.host, nullptr, lobby.network.now());
    }
    CHECK(!lobby.host.playing());
    CHECK_EQ(lobby.host.notice(), std::string("guest 1 left the match"));
    CHECK_EQ(lobby.host.members().size(), std::size_t{1});
}

KEYUMI_TEST(a_guest_that_goes_quiet_gives_its_seat_back) {
    const GameConfig config = mode("duel");
    LoopbackNetwork network(2, LoopbackNetwork::Conditions{10.0, 0.0, 0.0, 0.0}, 1);
    LobbyHost host(network.endpoint(0), config, MatchRules{}, RollbackOptions{}, 1, "host", "Duel");
    LobbyGuest guest(network.endpoint(1), 0, "guest");
    for (int i = 0; i < 60; ++i) {
        network.advance(16.0);
        pump(network.endpoint(0), host, nullptr, network.now());
        pump(network.endpoint(1), guest, nullptr, network.now());
    }
    CHECK_EQ(host.open_seats(), 0);
    for (int i = 0; i < 700; ++i) {  // over 11 seconds with the guest gone
        network.advance(16.0);
        pump(network.endpoint(0), host, nullptr, network.now());
    }
    CHECK_EQ(host.open_seats(), 1);
    CHECK_EQ(host.members().size(), std::size_t{1});
}

KEYUMI_TEST(a_guest_can_ask_for_a_seat_and_ask_the_host_to_wait) {
    GameConfig config = mode("teams_2v2");
    LobbyNet lobby(2, config);
    lobby.run(60);
    // In joining order: host, guest 1, guest 2 on seats 1, 2, 3.
    CHECK_EQ(lobby.host.members()[1].seats, 0b10u);
    CHECK_EQ(lobby.host.members()[2].seats, 0b100u);

    // Guest 2 asks for seat 4 and gets it; guest 1 asks for seat 1, which
    // the host gives up since it asked for nothing.
    lobby.guest(2).want_seat(3);
    lobby.guest(1).want_seat(0);
    lobby.run(30);
    CHECK_EQ(lobby.host.members()[2].seats, 0b1000u);
    CHECK_EQ(lobby.host.members()[1].seats, 0b1u);
    CHECK_EQ(lobby.host.members()[0].seats, 0b10u);
    CHECK_EQ(lobby.guest(1).members()[1].wanted_seat, 0);

    // Two asking for one seat: the first to have joined has it.
    lobby.host.want_seat(0);
    lobby.run(30);
    CHECK_EQ(lobby.host.members()[0].seats, 0b1u);
    CHECK_EQ(lobby.host.members()[1].seats, 0b10u);

    // A guest holding stops the start until it lets go.
    CHECK(lobby.host.can_start());
    lobby.guest(1).hold(true);
    lobby.run(30);
    CHECK(!lobby.host.can_start());
    CHECK_EQ(lobby.host.start_problem(), std::string("waiting for guest 1 to be ready"));
    lobby.guest(1).hold(false);
    lobby.run(30);
    CHECK(lobby.host.can_start());
}

KEYUMI_TEST(looks_round_trips_and_the_setup_in_words_reach_everyone) {
    // 30 ms each way: a round trip is about 60 ms, give or take a frame.
    LobbyNet lobby(2, mode("teams_2v2"), 30.0);
    lobby.host.set_look(1, 3);
    lobby.host.set_summary({"Mode: Teams", "Arena: Pillars", "  Bots:\tAdept  "});
    lobby.guest(2).set_look(4, 11);
    lobby.run(90);
    const std::vector<LobbyMember>& seen = lobby.guest(1).members();
    CHECK_EQ(seen.size(), std::size_t{3});
    CHECK(seen[0].kit == 1 && seen[0].hue == 3);
    CHECK(seen[1].kit == -1 && seen[1].hue == -1);  // never picked: its seat's own
    CHECK(seen[2].kit == 4 && seen[2].hue == 11);
    CHECK(lobby.host.members()[2].kit == 4 && lobby.host.members()[2].hue == 11);
    const std::vector<std::string> summary = {"Mode: Teams", "Arena: Pillars", "Bots:Adept"};
    CHECK(lobby.guest(1).summary() == summary);

    const int trip = lobby.guest(1).round_trip_ms();
    std::printf("      round trip %d ms on a 30 ms link\n", trip);
    CHECK(trip >= 50 && trip <= 100);
    // Each guest's measure goes round to everyone; the host has none.
    CHECK(seen[0].round_trip_ms < 0);
    CHECK(seen[1].round_trip_ms >= 50 && seen[1].round_trip_ms <= 100);
    CHECK(lobby.guest(2).members()[1].round_trip_ms >= 50);

    // A changed look goes round too, and into the next start.
    lobby.guest(1).set_look(2, 7);
    lobby.run(30);
    CHECK(lobby.guest(2).members()[1].kit == 2 && lobby.guest(2).members()[1].hue == 7);
    lobby.host.start(lobby.network.now());
    lobby.run(20);
    CHECK(lobby.guest(2).stage() == LobbyGuest::Stage::Playing);
    CHECK(lobby.guest(2).members()[0].kit == 1 && lobby.guest(2).members()[1].hue == 7);
}

KEYUMI_TEST(the_host_can_remove_a_guest_and_count_down_to_a_start) {
    GameConfig config = mode("duel");
    config.player_count = 3;
    LobbyNet lobby(2, config);
    lobby.run(60);
    lobby.host.remove(lobby.host.members()[2].index, "removed by the host");
    lobby.run(20);
    CHECK(lobby.guest(2).stage() == LobbyGuest::Stage::Refused);
    CHECK_EQ(lobby.guest(2).problem(), std::string("removed by the host"));
    CHECK_EQ(lobby.host.members().size(), std::size_t{2});
    CHECK_EQ(lobby.host.notice(), std::string("guest 2 was removed"));

    // The count reaches every guest, a second at a time.
    lobby.host.begin_countdown(lobby.network.now());
    lobby.run(20);
    CHECK_EQ(lobby.guest(1).countdown(), 3);
    lobby.run(70);
    CHECK_EQ(lobby.guest(1).countdown(), 2);
    CHECK(lobby.host.countdown_left(lobby.network.now()) > 0.0);
    lobby.host.cancel_countdown();
    lobby.run(20);
    CHECK_EQ(lobby.guest(1).countdown(), 0);
    CHECK(!lobby.host.counting_down());
}

KEYUMI_TEST(a_late_roster_does_not_take_a_guest_out_of_its_match) {
    // Jitter well past the roster's interval reorders datagrams all the
    // time; a roster from before a start arriving after it once sent guests
    // back to waiting while the host played on without them.
    LobbyNet lobby(3, mode("ffa4"));
    lobby.network.set_conditions(LoopbackNetwork::Conditions{60.0, 400.0, 0.0, 0.0});
    lobby.run(300);
    CHECK(lobby.host.can_start());
    for (int round = 0; round < 8; ++round) {
        lobby.host.start(lobby.network.now());
        lobby.run(200);
        for (int id = 1; id <= 3; ++id) {
            const bool started = lobby.guest(id).stage() == LobbyGuest::Stage::Playing &&
                                 lobby.guest(id).start().match == lobby.host.match();
            if (!started) {
                std::printf("      match %u: guest %d is not in it (stage %d, its match %u, problem '%s')\n",
                            lobby.host.match(), id, static_cast<int>(lobby.guest(id).stage()),
                            lobby.guest(id).start().match, lobby.guest(id).problem().c_str());
            }
            CHECK(started);
        }
        lobby.host.end_match({});
        lobby.run(60);
    }
}

// ---------------------------------------------------------------------------
// Joining, leaving, and links that fail
// ---------------------------------------------------------------------------

namespace {

// Plays every session given for `frames` frames, every seat idle.
void play_all(LobbyNet& lobby, const std::vector<NetSession*>& sessions, int frames) {
    for (int i = 0; i < frames; ++i) {
        lobby.run(1, sessions);
        for (NetSession* net : sessions) {
            if (net == nullptr || !net->can_advance()) continue;
            for (int seat = 0; seat < kMaxPlayers; ++seat) {
                if ((net->session().local_seats() & (1u << seat)) != 0) net->add_local_input(seat, PlayerInput{});
            }
            net->advance();
        }
    }
}

// A three-member lobby in a match: the host and two guests, each with its session.
struct ThreeWay {
    explicit ThreeWay(bool cut_first) : lobby(2, config()) {
        lobby.run(60);
        if (cut_first) lobby.network.partition(1, 2);
        setups[0] = lobby.host.start(lobby.network.now());
        lobby.run(20);
        setups[1] = lobby.guest(1).start();
        setups[2] = lobby.guest(2).start();
        host = session_for(setups[0], lobby.network.endpoint(0));
        one = session_for(setups[1], lobby.network.endpoint(1));
        two = session_for(setups[2], lobby.network.endpoint(2));
    }
    static GameConfig config() {
        GameConfig three = mode("duel");
        three.player_count = 3;
        return three;
    }
    std::vector<NetSession*> sessions() const { return {host.get(), one.get(), two.get()}; }
    // Frames played until either guest's session fails, up to `most`.
    int play_until_a_guest_fails(int most) {
        int frames = 0;
        while (frames < most && one->problem() == NetProblem::None && two->problem() == NetProblem::None) {
            play_all(lobby, sessions(), 1);
            ++frames;
        }
        return frames;
    }

    LobbyNet lobby;
    LobbyStart setups[3];
    std::unique_ptr<NetSession> host, one, two;
};

}  // namespace

KEYUMI_TEST(the_host_waits_for_a_guest_that_is_still_joining) {
    LobbyNet lobby(0, mode("duel"));
    CHECK(lobby.host.can_start());  // alone, with a bot
    lobby.join(1);
    for (int i = 0; i < 10 && lobby.host.members().size() < 2; ++i) lobby.run(1);
    CHECK_EQ(lobby.host.members().size(), std::size_t{2});
    CHECK(same_text(lobby.host.start_problem(), "waiting for guest 1 to join"));
    lobby.run(60);
    CHECK(lobby.host.can_start());
    // Fetching the next mode's rules is not joining.
    lobby.host.set_ruleset(mode("sword_duel"), "Sword duel");
    CHECK(same_text(lobby.host.start_problem(), "waiting for guest 1 to fetch the rules"));
    lobby.run(60);
    CHECK(lobby.host.can_start());
}

KEYUMI_TEST(a_match_whose_guests_cannot_reach_each_other_ends_saying_who) {
    // The host reaches both guests, so the lobby is fine, but something
    // between the guests stops their sessions ever connecting. Waiting on
    // them would freeze the match for everyone; it ends instead.
    ThreeWay match(true);
    CHECK(match.lobby.guest(1).stage() == LobbyGuest::Stage::Playing);
    CHECK(match.lobby.guest(2).stage() == LobbyGuest::Stage::Playing);
    const int frames = match.play_until_a_guest_fails(1000);
    const double waited = frames * 16.0;
    std::printf("      gave up after %.1f s: \"%s\"\n", waited / 1000.0, match.one->problem_detail().c_str());
    CHECK(waited >= NetSession::kGiveUpMs && waited < NetSession::kGiveUpMs + 500.0);
    // Nothing moved meanwhile, past the first frames' neutral inputs.
    CHECK(match.host->session().confirmed_frame() <= static_cast<std::uint32_t>(match.setups[0].options.input_delay));
    CHECK(match.host->problem() == NetProblem::None);     // the host's links are fine
    CHECK(match.one->problem() == kNetUnreachable);
    CHECK(match.one->problem_peer() >= 0);
    CHECK(same_text(match.one->problem_detail(),
                    "could not reach guest 2 at loop:2 in 8 seconds; a firewall may be in the way"));
    CHECK(!match.one->can_advance());

    // The guest tells the host, as the client does, and the host ends the
    // match for everyone with the reason.
    match.lobby.guest(1).abandon(match.one->problem_detail());
    match.lobby.run(20);
    CHECK(!match.lobby.host.playing());
    CHECK(same_text(match.lobby.host.notice(), "guest 1's match failed: could not reach guest 2 at loop:2 in 8 "
                                               "seconds; a firewall may be in the way"));
    CHECK(match.lobby.guest(2).stage() == LobbyGuest::Stage::Waiting);
}

KEYUMI_TEST(a_link_that_goes_down_mid_match_ends_it_instead_of_freezing) {
    ThreeWay match(false);
    play_all(match.lobby, match.sessions(), 300);
    const std::uint32_t confirmed = match.host->session().confirmed_frame();
    CHECK(confirmed > 200);
    match.lobby.network.partition(1, 2);

    // Four seconds on, nothing has been confirmed since, and the links say
    // who is missing and for how long.
    play_all(match.lobby, match.sessions(), 250);
    CHECK(match.host->session().confirmed_frame() <= confirmed + 12);
    CHECK(match.one->problem() == NetProblem::None);
    const std::vector<NetLink> links = match.one->links(match.lobby.network.now());
    CHECK_EQ(links.size(), std::size_t{2});
    for (const NetLink& link : links) {
        CHECK(link.connected && link.answering);
        CHECK(link.round_trip_ms > 0.0);
        if (link.member == 2) {
            CHECK(same_text(link.name, "guest 2"));
            CHECK(link.silence_ms > 3500.0);
        } else {
            CHECK_EQ(link.member, 0);
            CHECK(link.silence_ms < 100.0);
        }
    }
    CHECK_EQ(match.one->quietest_peer(match.lobby.network.now()), match.setups[1].peers[1].id);
    CHECK(match.one->silence_ms(match.lobby.network.now()) > 3500.0);

    const int frames = 250 + match.play_until_a_guest_fails(1000);
    CHECK(frames * 16.0 < NetSession::kGiveUpMs + 500.0);
    const NetSession& failed = match.one->problem() != NetProblem::None ? *match.one : *match.two;
    CHECK(failed.problem() == kNetUnreachable);
    std::printf("      \"%s\"\n", failed.problem_detail().c_str());
    CHECK(failed.problem_detail().rfind("lost touch with guest ", 0) == 0);
}

KEYUMI_TEST(a_link_down_one_way_still_ends_the_match) {
    // Guest 1 hears guest 2, but guest 2 never hears guest 1: guest 1 keeps
    // hearing hellos, yet no inputs ever come, and that counts as silence.
    GameConfig config = ThreeWay::config();
    LobbyNet lobby(2, config);
    lobby.run(60);
    lobby.network.set_link(1, 2, LoopbackNetwork::Conditions{10.0, 0.0, 1.0, 0.0});
    const LobbyStart setup = lobby.host.start(lobby.network.now());
    lobby.run(20);
    auto host = session_for(setup, lobby.network.endpoint(0));
    const LobbyStart one_setup = lobby.guest(1).start(), two_setup = lobby.guest(2).start();
    auto one = session_for(one_setup, lobby.network.endpoint(1));
    auto two = session_for(two_setup, lobby.network.endpoint(2));
    int frames = 0;
    for (; frames < 1000 && one->problem() == NetProblem::None && two->problem() == NetProblem::None; ++frames) {
        play_all(lobby, {host.get(), one.get(), two.get()}, 1);
    }
    CHECK(frames * 16.0 < NetSession::kGiveUpMs + 500.0);
    CHECK(one->problem() == kNetUnreachable || two->problem() == kNetUnreachable);
}

KEYUMI_TEST(a_member_on_the_hosts_machine_is_found_at_the_hosts_address) {
    // A guest that joined by loopback is 127.0.0.1 to the host, which would
    // mean themselves to every other guest.
    CHECK(same_text(lobby_member_address("127.0.0.1:50001", "192.168.1.20:47820"), "192.168.1.20:50001"));
    CHECK(same_text(lobby_member_address("127.0.0.53:50001", "10.0.0.5:47820"), "10.0.0.5:50001"));
    CHECK(same_text(lobby_member_address("0.0.0.0:50001", "10.0.0.5:47820"), "10.0.0.5:50001"));
    // Everyone else, and anything that is not numeric IPv4, is as listed.
    CHECK(same_text(lobby_member_address("192.168.1.30:50002", "192.168.1.20:47820"), "192.168.1.30:50002"));
    CHECK(same_text(lobby_member_address("127.0.0.1:50001", "127.0.0.1:47820"), "127.0.0.1:50001"));
    CHECK(same_text(lobby_member_address("loop:2", "loop:0"), "loop:2"));
    CHECK(same_text(lobby_member_address("127.0.0.1:50001", "loop:0"), "127.0.0.1:50001"));
    CHECK(same_text(lobby_member_address("localhost:50001", "10.0.0.5:47820"), "localhost:50001"));
    CHECK(same_text(lobby_member_address("127.0.0.256:50001", "10.0.0.5:47820"), "127.0.0.256:50001"));
}

KEYUMI_TEST(leaving_and_closing_are_noticed_at_once) {
    LobbyNet lobby(2, ThreeWay::config());
    lobby.run(60);
    // A guest leaving the lobby is gone in the host's next frames, not eight
    // seconds later.
    lobby.guest(1).leave();
    CHECK(lobby.guest(1).stage() == LobbyGuest::Stage::Lost);
    lobby.run(3);
    CHECK_EQ(lobby.host.members().size(), std::size_t{2});
    CHECK(same_text(lobby.host.notice(), "guest 1 left"));

    // One leaving a match ends it for everyone.
    lobby.join(3);
    lobby.run(60);
    CHECK(lobby.host.can_start());
    lobby.host.start(lobby.network.now());
    lobby.run(20);
    CHECK(lobby.guest(3).stage() == LobbyGuest::Stage::Playing);
    lobby.guest(3).leave();
    lobby.run(3);
    CHECK(!lobby.host.playing());
    CHECK(same_text(lobby.host.notice(), "guest 3 left the match"));
    CHECK(lobby.guest(2).stage() == LobbyGuest::Stage::Waiting);

    // The host closing tells everyone at once.
    lobby.host.close();
    lobby.run(3);
    CHECK(lobby.guest(2).stage() == LobbyGuest::Stage::Lost);
    CHECK(same_text(lobby.guest(2).problem(), "The host closed the lobby."));
}

KEYUMI_TEST(a_guest_or_host_that_is_simply_destroyed_says_goodbye) {
    LoopbackNetwork network(3, LoopbackNetwork::Conditions{10.0, 0.0, 0.0, 0.0}, 1);
    GameConfig three = mode("duel");
    three.player_count = 3;
    auto host = std::make_unique<LobbyHost>(network.endpoint(0), three, MatchRules{}, RollbackOptions{}, 1, "host",
                                            "Three-way duel");
    LobbyGuest stays(network.endpoint(2), 0, "stays");
    const auto frames = [&](int count, LobbyGuest* passing) {
        for (int i = 0; i < count; ++i) {
            network.advance(16.0);
            if (host) pump(network.endpoint(0), *host, nullptr, network.now());
            if (passing != nullptr) pump(network.endpoint(1), *passing, nullptr, network.now());
            pump(network.endpoint(2), stays, nullptr, network.now());
        }
    };
    {
        LobbyGuest passing(network.endpoint(1), 0, "passing");
        frames(30, &passing);
        CHECK_EQ(host->members().size(), std::size_t{3});
    }
    frames(3, nullptr);
    CHECK_EQ(host->members().size(), std::size_t{2});
    CHECK(same_text(host->notice(), "passing left"));
    host.reset();
    frames(3, nullptr);
    CHECK(stays.stage() == LobbyGuest::Stage::Lost);
    CHECK(same_text(stays.problem(), "The host closed the lobby."));
}

KEYUMI_TEST(a_removed_guest_that_missed_being_told_is_told_again) {
    LobbyNet lobby(2, ThreeWay::config());
    lobby.run(60);
    lobby.network.partition(0, 2);
    lobby.host.remove(lobby.host.members()[2].index, "removed by the host");
    lobby.run(30);
    CHECK(lobby.guest(2).stage() == LobbyGuest::Stage::Waiting);  // it heard nothing
    lobby.network.partition(0, 2, false);
    lobby.run(30);
    CHECK(lobby.guest(2).stage() == LobbyGuest::Stage::Refused);
    CHECK(same_text(lobby.guest(2).problem(), "removed by the host"));
}

KEYUMI_TEST(a_full_lobby_refuses_the_ninth) {
    GameConfig eight = mode("ffa4");
    eight.player_count = kLobbyCapacity;
    LobbyNet lobby(kLobbyCapacity, eight);
    lobby.run(60);
    CHECK_EQ(lobby.host.members().size(), static_cast<std::size_t>(kLobbyCapacity));
    int refused = 0;
    for (const auto& guest : lobby.guests) {
        if (guest->stage() != LobbyGuest::Stage::Refused) continue;
        ++refused;
        CHECK(same_text(guest->problem(), "The host's lobby is full: it holds 8."));
    }
    CHECK_EQ(refused, 1);
}

namespace {

// Builds a datagram by hand, as lobby.cpp and netplay.cpp lay them out, for
// what no well-behaved peer would send.
struct Bytes {
    Bytes(char magic, int type) : data{'K', static_cast<std::uint8_t>(magic), static_cast<std::uint8_t>(type)} {}
    Bytes& u8(std::uint32_t value) {
        data.push_back(static_cast<std::uint8_t>(value));
        return *this;
    }
    Bytes& u16(std::uint32_t value) { return u8(value).u8(value >> 8); }
    Bytes& u32(std::uint32_t value) { return u16(value).u16(value >> 16); }
    Bytes& u64(std::uint64_t value) {
        return u32(static_cast<std::uint32_t>(value)).u32(static_cast<std::uint32_t>(value >> 32));
    }
    Bytes& str(const std::string& text) {
        u8(static_cast<std::uint32_t>(text.size()));
        data.insert(data.end(), text.begin(), text.end());
        return *this;
    }
    std::vector<std::uint8_t> data;
};

// The datagram types, as the two files number them.
namespace kind {
constexpr int kJoin = 1, kRefuse = 3, kRoster = 4, kStart = 8;  // lobby, "KL"
constexpr int kHello = 1, kInputs = 2;                           // session, "KN"
}  // namespace kind

// A hello from a session set up as given.
Bytes hello(const GameConfig& config, const MatchRules& rules, std::uint64_t seed, const RollbackOptions& options,
            std::uint32_t seats, const std::string& version, std::uint64_t fingerprint) {
    Bytes out('N', kind::kHello);
    out.u32(0).u16(NetSession::kProtocol).str(version).u64(fingerprint).u64(config.hash()).u64(seed);
    out.u32(static_cast<std::uint32_t>(rules.best_of)).u32(static_cast<std::uint32_t>(rules.countdown_ticks));
    out.u32(static_cast<std::uint32_t>(rules.round_over_ticks));
    out.u32(static_cast<std::uint32_t>(options.input_delay)).u32(static_cast<std::uint32_t>(options.max_prediction));
    out.u32(seats);
    return out;
}

// Passes everything through to another transport, keeping count, and a copy
// of each datagram when given somewhere to put them.
class Counting final : public Transport {
public:
    explicit Counting(Transport& inner, std::vector<std::vector<std::uint8_t>>* sink = nullptr)
        : inner_(inner), sink_(sink) {}
    void send(int peer, const std::vector<std::uint8_t>& datagram) override {
        ++sent;
        biggest = std::max(biggest, datagram.size());
        if (sink_ != nullptr && sink_->size() < 4000) sink_->push_back(datagram);
        inner_.send(peer, datagram);
    }
    bool receive(int& peer, std::vector<std::uint8_t>& datagram) override { return inner_.receive(peer, datagram); }
    [[nodiscard]] std::string address(int peer) const override { return inner_.address(peer); }
    int add_peer(const std::string& address) override { return inner_.add_peer(address); }

    int sent = 0;
    std::size_t biggest = 0;

private:
    Transport& inner_;
    std::vector<std::vector<std::uint8_t>>* sink_;
};

}  // namespace

KEYUMI_TEST(a_host_answers_a_flood_of_probes_sparingly) {
    // A probe is a few bytes and a beacon a few hundred, so a host answering
    // every probe could be used to flood whoever a forged probe names.
    LoopbackNetwork network(2, LoopbackNetwork::Conditions{5.0, 0.0, 0.0, 0.0}, 1);
    LobbyHost host(network.endpoint(0), mode("duel"), MatchRules{}, RollbackOptions{2, 8}, 1, "host", "Duel");
    int beacons = 0;
    for (int i = 0; i < 60; ++i) {  // a second of probes, ten a frame
        for (int probe = 0; probe < 10; ++probe) network.endpoint(1).send(0, lobby_probe());
        network.advance(1000.0 / 60.0);
        pump(network.endpoint(0), host, nullptr, network.now());
        int from = 0;
        std::vector<std::uint8_t> datagram;
        LobbyBeacon beacon;
        while (network.endpoint(1).receive(from, datagram)) beacons += read_beacon(datagram, beacon) ? 1 : 0;
    }
    std::printf("      600 probes, %d beacons\n", beacons);
    CHECK(beacons >= 3 && beacons <= 5);
}

KEYUMI_TEST(a_guest_on_another_build_is_refused_naming_both) {
    LoopbackNetwork network(2, LoopbackNetwork::Conditions{5.0, 0.0, 0.0, 0.0}, 1);
    LobbyHost host(network.endpoint(0), mode("duel"), MatchRules{}, RollbackOptions{2, 8}, 1, "host", "Duel");
    const auto refusal_for = [&](const std::vector<std::uint8_t>& join) {
        network.endpoint(1).send(0, join);
        for (int i = 0; i < 3; ++i) {
            network.advance(16.0);
            pump(network.endpoint(0), host, nullptr, network.now());
        }
        int from = 0;
        std::vector<std::uint8_t> datagram;
        std::string reason;
        while (network.endpoint(1).receive(from, datagram)) {
            if (datagram.size() > 4 && datagram[2] == kind::kRefuse) {
                reason.assign(datagram.begin() + 4, datagram.end());
            }
        }
        return reason;
    };
    const std::string mine = kGameVersion;
    // A build from before joins carried their version.
    CHECK(same_text(refusal_for(Bytes('L', kind::kJoin).u16(3).str("old").data),
                    "The host runs Keyumi " + mine + ", a newer version than yours; you both need the same build."));
    // Another version.
    const auto join = [](const std::string& version, std::uint64_t fingerprint, const std::string& name) {
        return Bytes('L', kind::kJoin).u16(kLobbyProtocol).str(version).u64(fingerprint).str(name).data;
    };
    CHECK(same_text(refusal_for(join("0.0.1+old", build_fingerprint() + 1, "other")),
                    "The host runs Keyumi " + mine + "; you run 0.0.1+old. You both need the same build."));
    // The same version built from different code, as a modified copy would be.
    CHECK(same_text(refusal_for(join(mine, build_fingerprint() ^ 1, "other")),
                    "The host runs a different build of Keyumi " + mine + " from yours; you both need the same "
                    "build."));
    CHECK_EQ(host.members().size(), std::size_t{1});
    // The same build is let in, with its name tidied.
    CHECK(refusal_for(join(mine, build_fingerprint(), "  same\n")).empty());
    CHECK_EQ(host.members().size(), std::size_t{2});
    CHECK(same_text(host.members()[1].name, "same"));

    // A session refuses a peer on another build too.
    const GameConfig config = mode("duel");
    const MatchRules rules;
    NetSession session(config, rules, 5, 0b01, {NetPeer{1, 0b10}}, network.endpoint(0), RollbackOptions{2, 8});
    session.receive(1, hello(config, rules, 5, RollbackOptions{2, 8}, 0b10, "0.0.1+old", build_fingerprint() + 1).data,
                    0.0);
    CHECK(session.problem() == NetProblem::SetupMismatch);
    CHECK(same_text(session.problem_detail(), "peer 1 has a different build (Keyumi 0.0.1+old)"));
}

KEYUMI_TEST(a_ruleset_too_big_to_fetch_is_refused) {
    LobbyNet lobby(1, mode("duel"));
    lobby.run(60);
    CHECK(lobby.guest(1).stage() == LobbyGuest::Stage::Waiting);
    // A roster announcing four gigabytes of rules: 2^32 bytes would once
    // have been four million chunks set aside, and a number of chunks that
    // 16 bits can never count to.
    const auto roster = Bytes('L', kind::kRoster).u32(1u << 30).u32(99).u64(1).u32(0xFFFFFFFFu).str("Huge").u8(0).u32(0)
                            .str("").u8(0).u8(0).data;
    lobby.guest(1).receive(0, roster, lobby.network.now());
    CHECK(lobby.guest(1).stage() == LobbyGuest::Stage::Refused);
    CHECK(same_text(lobby.guest(1).problem(), "The host's rules are too big to fetch: 4194303 KB, where a lobby "
                                              "takes 1024 KB at most. You may need the same build."));
}

KEYUMI_TEST(a_refusal_without_words_still_says_something) {
    LobbyNet lobby(1, mode("duel"));
    lobby.run(5);
    // Nothing but control characters, which are dropped as any peer's text is.
    lobby.guest(1).receive(0, Bytes('L', kind::kRefuse).str("\x01\n\t").data, lobby.network.now());
    CHECK(lobby.guest(1).stage() == LobbyGuest::Stage::Refused);
    CHECK(same_text(lobby.guest(1).problem(), "The host would not let you in."));
}

KEYUMI_TEST(a_start_naming_a_machine_instead_of_an_address_is_refused) {
    LobbyNet lobby(1, ThreeWay::config());
    lobby.run(60);
    CHECK(lobby.guest(1).stage() == LobbyGuest::Stage::Waiting);
    // Looking the name up could stall the guest for seconds, and a hostile
    // host could aim the guest's hellos anywhere.
    Bytes start('L', kind::kStart);
    start.u32(1u << 30).u32(1).u32(1).u64(7).u8(3);
    start.u8(0).u32(0b001).u8(1).u8(0).u8(255).str("host").str("").u8(255).u8(255).u16(0xFFFF);
    start.u8(1).u32(0b010).u8(1).u8(0).u8(255).str("guest 1").str("loop:1").u8(255).u8(255).u16(0xFFFF);
    start.u8(5).u32(0b100).u8(1).u8(0).u8(255).str("far").str("example.com:47820").u8(255).u8(255).u16(0xFFFF);
    start.u8(2).u8(8);  // input delay and prediction
    lobby.guest(1).receive(0, start.data, lobby.network.now());
    CHECK(lobby.guest(1).stage() == LobbyGuest::Stage::Refused);
    CHECK(same_text(lobby.guest(1).problem(), "The host listed far at \"example.com:47820\", which is not an address "
                                              "this machine can play with."));
}

KEYUMI_TEST(a_matchs_input_delay_follows_the_round_trips_the_lobby_measured) {
    const RollbackOptions base{2, 8};
    // Nothing measured yet keeps the host's own.
    CHECK_EQ(lobby_options({}, base).input_delay, 2);
    CHECK_EQ(lobby_options({-1, -1}, base).input_delay, 2);
    // Half the longest trip, in frames, less one: a local network plays on
    // the least delay there is, and a long way off on no more than six.
    CHECK_EQ(lobby_options({3}, base).input_delay, 1);
    CHECK_EQ(lobby_options({40, -1}, base).input_delay, 1);
    CHECK_EQ(lobby_options({20, 120}, base).input_delay, 3);
    CHECK_EQ(lobby_options({200}, base).input_delay, 5);
    CHECK_EQ(lobby_options({1000}, base).input_delay, kMaxChosenDelay);
    CHECK_EQ(lobby_options({120}, base).max_prediction, 8);
    // A host asking for more than a match should take keeps to the bounds.
    CHECK_EQ(lobby_options({}, RollbackOptions{30, 62}).input_delay, kMaxInputDelay);
    CHECK_EQ(lobby_options({120}, RollbackOptions{2, 62}).max_prediction, kMaxPrediction);

    // Over a slow link, everyone starts the match with the same, longer delay.
    for (const double one_way : {2.0, 70.0}) {
        LobbyNet lobby(1, mode("duel"), one_way);
        lobby.run(120);
        CHECK(lobby.host.can_start());
        const int trip = lobby.host.members()[1].round_trip_ms;
        CHECK(trip >= static_cast<int>(2.0 * one_way));
        const LobbyStart hosted = lobby.host.start(lobby.network.now());
        lobby.run(30);
        CHECK(lobby.guest(1).stage() == LobbyGuest::Stage::Playing);
        const LobbyStart joined = lobby.guest(1).start();
        CHECK_EQ(hosted.options.input_delay, lobby_options({trip}, RollbackOptions{2, 8}).input_delay);
        CHECK_EQ(joined.options.input_delay, hosted.options.input_delay);
        CHECK_EQ(joined.options.max_prediction, hosted.options.max_prediction);
        CHECK(one_way < 10.0 ? hosted.options.input_delay == 1 : hosted.options.input_delay >= 3);
        // And the match plays on those options without a mismatch.
        auto host_session = session_for(hosted, lobby.network.endpoint(0));
        auto guest_session = session_for(joined, lobby.network.endpoint(1));
        play(lobby, *host_session, *guest_session, 120);
        CHECK(host_session->connected() && guest_session->connected());
        CHECK(host_session->problem() == NetProblem::None);
        CHECK(guest_session->problem() == NetProblem::None);
    }
}

KEYUMI_TEST(a_guest_keeps_a_hosts_options_within_bounds) {
    LobbyNet lobby(1, ThreeWay::config());
    lobby.run(60);
    CHECK(lobby.guest(1).stage() == LobbyGuest::Stage::Waiting);
    // A start asking for 50 frames of delay and 62 of prediction, which would
    // once have had the guest simulate hundreds of frames in one.
    Bytes start('L', kind::kStart);
    start.u32(1u << 30).u32(1).u32(1).u64(7).u8(2);
    start.u8(0).u32(0b001).u8(1).u8(0).u8(255).str("host").str("").u8(255).u8(255).u16(0xFFFF);
    start.u8(1).u32(0b110).u8(1).u8(0).u8(255).str("guest 1").str("loop:1").u8(255).u8(255).u16(0xFFFF);
    start.u8(50).u8(62);
    lobby.guest(1).receive(0, start.data, lobby.network.now());
    CHECK(lobby.guest(1).stage() == LobbyGuest::Stage::Playing);
    CHECK_EQ(lobby.guest(1).start().options.input_delay, kMaxInputDelay);
    CHECK_EQ(lobby.guest(1).start().options.max_prediction, kMaxPrediction);
    // One without them is not a start this build can play.
    LobbyNet older(1, ThreeWay::config());
    older.run(60);
    Bytes cut('L', kind::kStart);
    cut.u32(1u << 30).u32(1).u32(1).u64(7).u8(2);
    cut.u8(0).u32(0b001).u8(1).u8(0).u8(255).str("host").str("").u8(255).u8(255).u16(0xFFFF);
    cut.u8(1).u32(0b110).u8(1).u8(0).u8(255).str("guest 1").str("loop:1").u8(255).u8(255).u16(0xFFFF);
    older.guest(1).receive(0, cut.data, older.network.now());
    CHECK(older.guest(1).stage() == LobbyGuest::Stage::Waiting);
}

KEYUMI_TEST(hellos_to_a_silent_address_are_rationed) {
    const GameConfig config = mode("duel");
    LoopbackNetwork network(2, LoopbackNetwork::Conditions{10.0, 0.0, 0.0, 0.0}, 1);
    Counting counting(network.endpoint(0));
    NetSession session(config, MatchRules{}, 5, 0b01, {NetPeer{1, 0b10}}, counting);
    for (int i = 0; i < 60; ++i) {  // a second, nobody answering
        network.advance(1000.0 / 60.0);
        session.poll(network.now());
        session.flush(network.now());
    }
    std::printf("      %d hellos in a second\n", counting.sent);
    CHECK(counting.sent >= 9 && counting.sent <= 11);
}

KEYUMI_TEST(remote_inputs_are_clamped_to_what_a_controller_can_give) {
    PlayerInput wild;
    wild.move_x = 5;
    wild.move_y = -100;
    wild.buttons = 0xFF;
    wild.aim = 1234;
    PlayerInput tame = wild;
    sanitize_input(tame);
    CHECK_EQ(tame.move_x, 1);
    CHECK_EQ(tame.move_y, -1);
    CHECK_EQ(tame.buttons, kAllButtons);
    CHECK_EQ(tame.aim, 1234);

    // A peer sends ten frames of inputs no controller could give.
    const GameConfig config = mode("duel");
    const MatchRules rules;
    const RollbackOptions options{2, 8};
    LoopbackNetwork network(2, LoopbackNetwork::Conditions{}, 1);
    NetSession session(config, rules, 5, 0b01, {NetPeer{1, 0b10}}, network.endpoint(0), options);
    session.receive(1, hello(config, rules, 5, options, 0b10, kGameVersion, build_fingerprint()).data, 0.0);
    CHECK(session.connected());
    Bytes inputs('N', kind::kInputs);
    inputs.u32(0).u32(0).u32(0).u32(0).u32(0).u32(0xFFFFFFFFu).u16(0).u8(1);
    inputs.u8(1).u32(0).u8(10);
    for (int i = 0; i < 10; ++i) inputs.u8(5).u8(0x9C).u8(0xFF).u16(1234);
    inputs.u8(0);
    session.receive(1, inputs.data, 1.0);
    for (int i = 0; i < 8 && session.can_advance(); ++i) {
        session.add_local_input(0, PlayerInput{});
        session.advance();
    }
    CHECK(session.session().confirmed_frame() > 5);
    PlayerInput seen[kMaxPlayers];
    session.session().confirmed_inputs(5, seen);
    CHECK_EQ(seen[1].move_x, 1);
    CHECK_EQ(seen[1].move_y, -1);
    CHECK_EQ(seen[1].buttons, kAllButtons);
    CHECK_EQ(seen[1].aim, 1234);
}

KEYUMI_TEST(names_are_cut_to_size_and_a_full_roster_fits_a_datagram) {
    LoopbackNetwork network(kLobbyCapacity, LoopbackNetwork::Conditions{10.0, 0.0, 0.0, 0.0}, 1);
    Counting host_side(network.endpoint(0));
    GameConfig eight = mode("ffa4");
    eight.player_count = kLobbyCapacity;
    LobbyHost host(host_side, eight, MatchRules{}, RollbackOptions{2, 8}, 1, "host", "Free for all");
    // The setup in words as long as it may be, which every roster carries.
    host.set_summary(std::vector<std::string>(kMaxSummaryLines, std::string(kMaxSummaryLine, 'x')));
    // Seven guests whose names are far too long, in four-byte characters,
    // with a tab and a line break in them.
    const std::string bow = "\xF0\x9F\x8F\xB9";
    std::string name = "\t";
    for (int i = 0; i < 5; ++i) name += bow;
    name += "\n";
    for (int i = 0; i < 35; ++i) name += bow;
    std::string expected;
    for (std::size_t i = 0; i < kMaxNameLength; ++i) expected += bow;
    std::vector<std::unique_ptr<LobbyGuest>> guests;
    for (int id = 1; id < kLobbyCapacity; ++id) {
        guests.push_back(std::make_unique<LobbyGuest>(network.endpoint(id), 0, name));
    }
    for (int i = 0; i < 60; ++i) {
        network.advance(16.0);
        pump(host_side, host, nullptr, network.now());
        for (int id = 1; id < kLobbyCapacity; ++id) {
            pump(network.endpoint(id), *guests[static_cast<std::size_t>(id - 1)], nullptr, network.now());
        }
    }
    CHECK_EQ(host.members().size(), static_cast<std::size_t>(kLobbyCapacity));
    for (std::size_t i = 1; i < host.members().size(); ++i) CHECK(same_text(host.members()[i].name, expected));
    // Every roster arrived whole, inside the most a datagram holds.
    std::printf("      the biggest datagram the host sent was %zu bytes\n", host_side.biggest);
    CHECK(host_side.biggest <= kMaxDatagram);
    CHECK_EQ(guests.back()->members().size(), static_cast<std::size_t>(kLobbyCapacity));
    CHECK(same_text(guests.back()->members()[1].name, expected));
}

namespace {

// A datagram flipped, cut short, stretched, or retyped, a few times over.
std::vector<std::uint8_t> mangle(std::vector<std::uint8_t> bytes, Rng& rng) {
    const auto pick = [&] { return static_cast<std::size_t>(rng.below(static_cast<std::uint32_t>(bytes.size()))); };
    const auto noise = [&] { return static_cast<std::uint8_t>(rng.next_u32()); };
    for (std::uint32_t changes = 1 + rng.below(6); changes > 0; --changes) {
        switch (rng.below(7)) {
            case 0:
                if (!bytes.empty()) {
                    const std::size_t at = pick();
                    bytes[at] = static_cast<std::uint8_t>(bytes[at] ^ (1u << rng.below(8)));
                }
                break;
            case 1:
                if (!bytes.empty()) bytes[pick()] = noise();
                break;
            case 2:
                if (!bytes.empty()) bytes.resize(pick());
                break;
            case 3:
                for (std::uint32_t n = rng.below(64); n > 0; --n) bytes.push_back(noise());
                break;
            case 4:
            case 5:
                // A run of 0xff reads as huge lengths and counts; zeros as none.
                if (bytes.size() > 3) {
                    const std::uint8_t fill = rng.below(2) != 0 ? 0xFF : 0x00;
                    const std::size_t at = 3 + rng.below(static_cast<std::uint32_t>(bytes.size() - 3));
                    for (std::size_t i = at; i < std::min(bytes.size(), at + 4); ++i) bytes[i] = fill;
                }
                break;
            default:
                if (bytes.size() >= 3) bytes[2] = static_cast<std::uint8_t>(rng.below(32));
                break;
        }
    }
    return bytes;
}

}  // namespace

KEYUMI_TEST(mangled_datagrams_never_break_a_lobby_or_a_session) {
    // Real lobby and session datagrams, recorded from short games, are
    // mangled and fed to a host, a guest, and both sessions while they join,
    // wait, and play. Nothing may crash or read past a datagram's end (the
    // sanitizer build is what sees that), and what results must still make
    // sense.
    const GameConfig config = mode("duel");
    Rng rng;
    rng.seed(12345);
    std::vector<std::vector<std::uint8_t>> corpus;
    int fed = 0;
    for (int round = 0; round < 30; ++round) {
        const auto seed = static_cast<std::uint64_t>(round) + 1;
        LoopbackNetwork network(2, LoopbackNetwork::Conditions{5.0, 2.0, 0.0, 0.0}, seed);
        std::vector<std::vector<std::uint8_t>> sent;
        Counting host_side(network.endpoint(0), corpus.size() < 20000 ? &sent : nullptr);
        Counting guest_side(network.endpoint(1), corpus.size() < 20000 ? &sent : nullptr);
        LobbyStart host_setup, guest_setup;
        std::unique_ptr<NetSession> a, b;
        LobbyHost host(host_side, config, MatchRules{}, RollbackOptions{2, 8}, 41 + seed, "host", "Duel");
        LobbyGuest guest(guest_side, guest_side.add_peer("loop:0"), "guest");
        const auto step = [&] {
            network.advance(16.0);
            pump(host_side, host, a.get(), network.now());
            pump(guest_side, guest, b.get(), network.now());
            if (a && a->can_advance()) {
                a->add_local_input(0, PlayerInput{});
                a->advance();
            }
            if (b && b->can_advance()) {
                b->add_local_input(1, PlayerInput{});
                b->advance();
            }
        };
        // Stopped while joining, while waiting, or while playing.
        const int stage = round % 3;
        for (int i = 0; i < 400; ++i) {
            step();
            if (stage == 2 && !a && host.members().size() == 2 && host.can_start()) {
                host_setup = host.start(network.now());
                a = session_for(host_setup, host_side);
            }
            if (a && !b && guest.stage() == LobbyGuest::Stage::Playing) {
                guest_setup = guest.start();
                b = session_for(guest_setup, guest_side);
            }
            if ((stage == 0 && i == 0) || (stage == 1 && guest.stage() == LobbyGuest::Stage::Waiting && i > 60) ||
                (stage == 2 && b && b->session().confirmed_frame() > 60)) {
                break;
            }
        }
        corpus.insert(corpus.end(), sent.begin(), sent.end());
        if (corpus.empty()) continue;
        const int guest_peer = host_setup.peers.empty() ? 1 : host_setup.peers[0].id;
        for (int k = 0; k < 200; ++k) {
            const std::vector<std::uint8_t> datagram =
                mangle(corpus[rng.below(static_cast<std::uint32_t>(corpus.size()))], rng);
            const double now = network.now();
            const bool lobby_kind = is_lobby_datagram(datagram);
            switch (rng.below(4)) {
                case 0:
                    // From the guest, or from anyone at all.
                    if (lobby_kind) {
                        host.receive(rng.below(2) != 0 ? guest_peer : static_cast<int>(rng.below(4)), datagram, now);
                    } else if (a) {
                        a->receive(guest_peer, datagram, now);
                    }
                    break;
                case 1:
                    if (lobby_kind) {
                        guest.receive(0, datagram, now);
                    } else if (b) {
                        b->receive(0, datagram, now);
                    }
                    break;
                case 2:
                    if (a) a->receive(guest_peer, datagram, now);
                    break;
                default:
                    if (b) b->receive(0, datagram, now);
                    break;
            }
            LobbyBeacon beacon;
            (void)read_beacon(datagram, beacon);
            ++fed;
            if (k % 20 == 0) step();
        }
        CHECK(host.members().size() <= static_cast<std::size_t>(kLobbyCapacity));
        CHECK_EQ(host.members()[0].index, 0);
        for (const LobbyMember& member : host.members()) CHECK(member.name.size() <= 4 * kMaxNameLength);
        for (const LobbyMember& member : guest.members()) CHECK(member.name.size() <= 4 * kMaxNameLength);
    }
    std::printf("      %d mangled datagrams fed in, made from %zu real ones\n", fed, corpus.size());
    CHECK(fed > 5000);
}

KEYUMI_TEST_MAIN("netplay")
