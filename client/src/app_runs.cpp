// Runs against the clock: their boards, logging them, the ghost of the best, and replays kept.

#include "app.hpp"
#include "campaign_screen.hpp"
#include "ghost.hpp"
#include "keyumi/version.hpp"
#include "run_card.hpp"

namespace keyumi::client {

namespace {

std::string party_title(int players) {
    return players == 1 ? std::string(", alone") : ", " + std::to_string(players) + " players";
}

}  // namespace

// A board's rules are built the way load_mode builds them, so a run's
// hash finds its board.
BoardId App::make_board(const std::string& path, const MatchSetup& setup, std::string key, std::string title, bool longer) {
    GameConfig rules;
    load_ruleset(path, rules);
    apply_setup(rules, setup, menu.arenas);
    return BoardId{std::move(key), std::move(title), rules.hash(), longer};
}

std::string App::mode_file(const std::string& stem) {
    for (const ModeChoice& mode : menu.modes) {
        if (mode.stem == stem) return mode.path;
    }
    return std::string();
}

// Every board there is: each trial, each mission and Survival for each
// size of party, as their own boards, since the waves are sized for it.
void App::rebuild_boards() {
    services.boards.clear();
    if (const std::string trials = mode_file("trials"); !trials.empty()) {
        for (int index = 0; index < static_cast<int>(menu.arenas.size()); ++index) {
            const ArenaChoice& arena = menu.arenas[static_cast<std::size_t>(index)];
            if (!arena.trial) continue;
            MatchSetup setup;
            setup.arena = index;
            services.boards.push_back(make_board(trials, setup, "trials/" + arena.stem, arena.title, false));
        }
    }
    const auto parties = [&](const std::string& path, const std::string& key, const std::string& title, bool longer) {
        GameConfig rules;
        load_ruleset(path, rules);
        for (int players = 1; players <= std::max(rules.party_size(), 1); ++players) {
            MatchSetup setup;
            setup.players = players;
            services.boards.push_back(make_board(path, setup, key + "/" + std::to_string(players), title + party_title(players), longer));
        }
    };
    for (int index = 0; index < static_cast<int>(campaign.missions.size()); ++index) {
        const Mission& mission = campaign.missions[static_cast<std::size_t>(index)];
        parties(mission.path, "mission/" + mission.stem, "Mission " + std::to_string(index + 1) + ": " + mission.title,
                false);
    }
    if (const std::string survival = mode_file("horde"); !survival.empty()) parties(survival, "survival", "Survival", true);
}

// The board the rules in play go on, if they have one.
std::optional<BoardId> App::board_now() {
    const int players = config.party_size();
    if (campaign_mission >= 0) {
        const Mission& mission = campaign.missions[static_cast<std::size_t>(campaign_mission)];
        return BoardId{"mission/" + mission.stem + "/" + std::to_string(players),
                       "Mission " + std::to_string(campaign_mission + 1) + ": " + mission.title + party_title(players),
                       rules_hash.of(config), false};
    }
    if (menu.modes.empty()) return std::nullopt;
    const std::string stem = mode_stem();
    const int arena = menu.setup.arena;
    if (stem == "trials" && arena >= 0 && arena < static_cast<int>(menu.arenas.size())) {
        const ArenaChoice& chosen = menu.arenas[static_cast<std::size_t>(arena)];
        return BoardId{"trials/" + chosen.stem, chosen.title, rules_hash.of(config), false};
    }
    if (stem == "horde") {
        return BoardId{"survival/" + std::to_string(players), "Survival" + party_title(players), rules_hash.of(config),
                       true};
    }
    return std::nullopt;
}

// Logs the run just ended on its board, whoever played it, and returns
// it, or null for a run with no board or played online.
const RunRecord* App::log_run(const BoardId& board, Outcome outcome, int ticks) {
    if (match.playing_online()) return nullptr;
    RunRecord run;
    run.board = board;
    char when[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
    run.when = when;
    run.version = kGameVersion;
    run.seed = match.seed;
    for (int seat = 0; seat < config.party_size() && seat < kMaxPlayers; ++seat) {
        run.seats.push_back(match.specs[static_cast<std::size_t>(seat)]);
        if (match.controllers[seat].human) ++run.humans;
        const SeatStats& stats = match.stats[seat];
        run.kills += stats.kills;
        run.deaths += stats.deaths;
        run.arrows += stats.arrows;
        run.arrow_hits += stats.arrow_hits;
        run.swings += stats.swings;
        run.sword_hits += stats.sword_hits;
    }
    run.name = run.humans > 0 ? player_name + (run.humans > 1 ? " +" + std::to_string(run.humans - 1) : "")
                              : match.controllers[0].label;
    run.outcome = outcome;
    run.ticks = ticks;
    run.splits = match.splits;
    // The last target down is the run's time, which the clock reads a
    // tick later.
    if (outcome == Outcome::Cleared && match.splits_by == LocalMatch::Splits::Targets && !run.splits.empty()) {
        run.splits.back() = ticks;
    }
    // A mission's last stage ends the run rather than starting another.
    if (outcome == Outcome::Cleared && match.splits_by == LocalMatch::Splits::Stages &&
        (run.splits.empty() || run.splits.back() < ticks)) {
        run.splits.push_back(ticks);
    }
    run.replay = match.saved_replay;
    std::string error;
    if (!services.scores->submit(run, error)) notify("run not logged: " + error);
    return &services.run_log.runs().back();
}

void App::count_attempt() {
    if (campaign_mission < 0) return;
    ++progress.missions[campaign.missions[static_cast<std::size_t>(campaign_mission)].stem].attempts;
    save_campaign_progress();
}

// The replays folder within its budget: a record's replay and a starred
// one are kept whatever it costs, and the oldest of the rest go first.
// What the folder holds is counted as replays are saved, so this costs
// nothing until a save takes it over the budget, and the trim then walks
// the folder on a thread of its own rather than in the frame that saved,
// which may be the final blow's.
void App::keep_replays_in_budget() {
    replays_used.bytes += match.saved.bytes;
    replays_used.replays += match.saved.replays;
    match.saved = ReplayUsage{};
    const std::uintmax_t budget = replay_budget_bytes();
    if (replays_used.bytes <= budget || replays_trim.valid()) return;
    std::set<std::string> keep;
    for (const BoardId& board : services.boards) {
        for (const RunRecord* run : services.run_log.table(board, Showing::People, 10)) {
            if (!run->replay.empty()) keep.insert(std::filesystem::path(run->replay).filename().string());
        }
    }
    replays_trim = std::async(std::launch::async, [directory = replays_directory(), budget, keep]() mutable {
        const std::set<std::string> starred = starred_replays(directory);
        keep.insert(starred.begin(), starred.end());
        if (const int removed = enforce_replay_budget(directory, budget, keep); removed > 0) {
            std::fprintf(stderr, "replays: %d removed to keep the folder within %s\n", removed,
                         format_bytes(budget).c_str());
        }
        return replay_usage(directory);
    });
}

// A trim that has finished says what the folder holds now.
void App::follow_replays_trim() {
    if (replays_trim.valid() && replays_trim.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        replays_used = replays_trim.get();
    }
}

void App::follow_ghost() {
    if (!ghost) ghost = std::make_unique<Ghost>();
    const std::optional<BoardId> board =
        services.settings.ghost && showing() == SceneKind::Match && !match.playing_online() ? board_now() : std::nullopt;
    if (!board || board->key.rfind("trials/", 0) != 0) {
        ghost->on = false;
        ghost->run = -1;
        return;
    }
    const int live = static_cast<int>(match.now().game.tick);
    // A new best is the ghost from the next run on.
    const RunRecord* best = services.run_log.personal_best(*board);
    const int index = best != nullptr ? static_cast<int>(best - services.run_log.runs().data()) : -1;
    if (index != ghost->run && live == 0) {
        ghost->run = index;
        ghost->on = false;
        std::string error;
        std::error_code missing;
        if (best != nullptr && !best->replay.empty() && std::filesystem::exists(best->replay, missing) &&
            load_replay(best->replay, ghost->replay, error) && !ghost->replay.rounds.empty() &&
            replay_config(ghost->replay, ghost->config, error) && ghost->config.hash() == config.hash()) {
            replay_seek(ghost->replay, ghost->config, 0, 0, ghost->state);
            ghost->tick = 0;
            ghost->on = true;
        }
    }
    if (!ghost->on) return;
    if (live < ghost->tick) {
        replay_seek(ghost->replay, ghost->config, 0, 0, ghost->state);
        ghost->tick = 0;
    }
    while (ghost->tick < live && ghost->tick < ghost->replay.ticks(0)) {
        replay_step(ghost->replay, ghost->config, 0, ghost->tick, ghost->state);
        ++ghost->tick;
    }
}

// A run left before its end is logged too, as quit: an attempt.
void App::log_quit() {
    if (!match.running() || match.now().over() || match.playing_online()) return;
    const std::optional<BoardId> board = board_now();
    if (board && match.now().game.tick > 0) log_run(*board, Outcome::Quit, static_cast<int>(match.now().game.tick));
}

// A match just over: its recording saved, its run logged and placed, the
// mission's progress kept, and what to say about it.
void App::match_ended(const Match& after) {
    const std::string saved = save_recording(match);
    if (!saved.empty()) {
        services.status.say(saved, 6.0);
    }
    const bool won = after.round_winner >= 0 && after.round_winner < kMaxPlayers;
    // A run against the clock is logged on its board, however it
    // ended; a clear, or in Survival any run, has a place.
    const std::optional<BoardId> board = board_now();
    std::string board_note;
    trial_note.clear();
    // The person's best before this run, to say how it compares.
    std::optional<int> best_before;
    if (board) {
        if (const RunRecord* best = services.run_log.personal_best(*board)) {
            best_before = best->ticks;
            match.best_before_run = static_cast<int>(best - services.run_log.runs().data());
        }
    }
    bool people = false;
    for (int seat = 0; seat < config.party_size() && seat < kMaxPlayers; ++seat) {
        people = people || match.controllers[seat].human;
    }
    if (board) {
        const int ticks = static_cast<int>(campaign_mission >= 0 && after.retries > 0 ? after.tick : after.game.tick);
        const Outcome outcome = won ? Outcome::Cleared
                                : config.round_time > 0 && after.game.tick >= static_cast<std::uint32_t>(config.round_time)
                                    ? Outcome::OutOfTime
                                    : Outcome::Wiped;
        if (const RunRecord* run = log_run(*board, outcome, ticks); run != nullptr) {
            match.logged_run = static_cast<int>(services.run_log.runs().size()) - 1;
            keep_replays_in_budget();
            if (const int place = run->bot() ? 0 : services.run_log.place(*run); place > 0) {
                board_note = ordinal(place) + " on the board";
                services.status.say(format_run(ticks) + ", " + board_note + ": see Hiscores", 6.0);
            }
        }
    }
    if (campaign_mission >= 0 && config.pvm()) {
        int deaths = 0;
        for (int seat = 0; seat < match.seats; ++seat) deaths += match.stats[seat].deaths;
        const Mission& mission = campaign.missions[static_cast<std::size_t>(campaign_mission)];
        // Every attempt counts toward the time once a stage has
        // been retried.
        const int ticks = static_cast<int>(after.retries > 0 ? after.tick : after.game.tick);
        const auto next = static_cast<std::size_t>(campaign_mission + 1);
        const bool has_next = next < campaign.missions.size();
        std::string unlocked;
        // Only a run people played clears a mission, or opens the next.
        if (people && won && progress.clear(mission.stem, ticks, deaths) && has_next) {
            unlocked = "Mission " + std::to_string(next + 1) + ": " + campaign.missions[next].title;
        }
        if (people) save_campaign_progress();
        mission_result->open(won, has_next, ticks, deaths, progress.record(mission.stem), unlocked,
                            GetTime());
        if (!unlocked.empty()) services.audio.cue(Audio::Cue::Unlock);
    } else if (board && !match.playing_online() && (won || board->longer_is_better)) {
        // A trial's clear or a Survival run, against the person's best:
        // a person's run can beat it, a bot's is only told beside it.
        const int run_ticks = static_cast<int>(after.game.tick);
        const bool longer = board->longer_is_better;
        const bool new_best =
            people && (!best_before || (longer ? run_ticks > *best_before : run_ticks < *best_before));
        trial_note = longer ? "lasted " + format_run(run_ticks) + ", " : "";
        if (new_best) {
            trial_note += "a new best";
        } else if (best_before) {
            trial_note += std::string(people ? "best " : "your best ") + format_run(*best_before);
        } else {
            trial_note += "no time of yours yet";
        }
        if (!board_note.empty()) trial_note += ", " + board_note;
        if (new_best && best_before) services.audio.cue(Audio::Cue::Unlock);
    }
}

}  // namespace keyumi::client
