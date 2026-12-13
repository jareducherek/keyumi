// The client's sound map and the files it names: every one there and readable,
// every monster kind it gives sounds of their own a kind the rules have, and
// the placeholder music the shape the client expects. Needs no window or
// audio device; with the client's raylib at hand, each file is also decoded
// the way the game decodes it.

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "keyumi/config_io.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/simulation.hpp"
#include "sound_map.hpp"
#include "test_harness.hpp"

#if defined(KEYUMI_TEST_DECODE)
#include "raylib.h"
#endif

using namespace keyumi;
using namespace keyumi::client;

namespace {

const std::string kAssets = std::string(KEYUMI_SOURCE_DIR) + "/assets";

struct WavInfo {
    int format = 0;  // 1 for PCM
    int channels = 0;
    int rate = 0;
    int bits = 0;
    std::uint32_t frames = 0;
};

std::uint32_t little(const std::string& bytes, std::size_t at, int size) {
    std::uint32_t value = 0;
    for (int i = size - 1; i >= 0; --i) {
        value = (value << 8) | static_cast<unsigned char>(bytes[at + static_cast<std::size_t>(i)]);
    }
    return value;
}

// A WAV file's format from its chunks, without decoding the samples.
bool wav_info(const std::string& path, WavInfo& info) {
    std::ifstream file(path, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (bytes.size() < 12 || bytes.compare(0, 4, "RIFF") != 0 || bytes.compare(8, 4, "WAVE") != 0) return false;
    std::uint32_t data = 0;
    for (std::size_t at = 12; at + 8 <= bytes.size();) {
        const std::uint32_t size = little(bytes, at + 4, 4);
        if (bytes.compare(at, 4, "fmt ") == 0 && size >= 16 && at + 24 <= bytes.size()) {
            info.format = static_cast<int>(little(bytes, at + 8, 2));
            info.channels = static_cast<int>(little(bytes, at + 10, 2));
            info.rate = static_cast<int>(little(bytes, at + 12, 4));
            info.bits = static_cast<int>(little(bytes, at + 22, 2));
        } else if (bytes.compare(at, 4, "data") == 0) {
            // A file cut short claims more samples than it holds.
            if (at + 8 + size > bytes.size()) return false;
            data = size;
        }
        at += 8 + size + (size & 1u);
    }
    if (info.channels <= 0 || info.bits <= 0 || data == 0) return false;
    info.frames = data / static_cast<std::uint32_t>(info.channels * info.bits / 8);
    return true;
}

SoundMap shipped(std::vector<std::string>& problems) {
    SoundMap map = default_sound_map();
    CHECK(load_sound_map(kAssets + "/sounds.toml", map, problems));
    return map;
}

bool same(const SoundPick& a, const SoundPick& b) { return a.file == b.file && a.pitch == b.pitch && a.gain == b.gain; }

}  // namespace

KEYUMI_TEST(shipped_map_reads_cleanly) {
    std::vector<std::string> problems;
    shipped(problems);
    for (const std::string& problem : problems) std::printf("      %s\n", problem.c_str());
    CHECK(problems.empty());
}

// Without the file the game falls back to the same choices, built in; and
// the file names every one of them itself rather than leaning on them.
KEYUMI_TEST(shipped_map_matches_built_in) {
    SoundMap blank;
    std::vector<std::string> problems;
    CHECK(load_sound_map(kAssets + "/sounds.toml", blank, problems));
    const SoundMap built_in = default_sound_map();
    for (int index = 0; index < kFxKindCount; ++index) {
        const auto at = static_cast<std::size_t>(index);
        const bool events_match = same(blank.events[at], built_in.events[at]);
        const bool monster_match = blank.monster[at].has_value() == built_in.monster[at].has_value() &&
                                   (!blank.monster[at] || same(*blank.monster[at], *built_in.monster[at]));
        if (!events_match || !monster_match) std::printf("      %s differs\n", fx_kind_key(static_cast<FxKind>(index)));
        CHECK(events_match);
        CHECK(monster_match);
    }
    for (std::size_t index = 0; index < blank.ui.size(); ++index) CHECK(same(blank.ui[index], built_in.ui[index]));
    for (std::size_t index = 0; index < blank.music.size(); ++index) {
        CHECK(same(blank.music[index], built_in.music[index]));
    }
    for (std::size_t index = 0; index < blank.stingers.size(); ++index) {
        CHECK(same(blank.stingers[index], built_in.stingers[index]));
    }
    CHECK(same(blank.dry_fire, built_in.dry_fire));
    CHECK(same(blank.wall_slide, built_in.wall_slide));
    CHECK(blank.bosses == built_in.bosses);
}

KEYUMI_TEST(every_named_file_is_there_and_reads) {
    std::vector<std::string> problems;
    const SoundMap map = shipped(problems);
#if defined(KEYUMI_TEST_DECODE)
    SetTraceLogLevel(LOG_WARNING);
#endif
    const std::vector<std::string> files = map.files();
    CHECK(files.size() > 60);
    for (const std::string& name : files) {
        const std::string path = kAssets + "/" + name;
        // A placeholder is a 16-bit WAV; a real sound put in its place may be
        // any file raylib plays (WAV, Ogg, MP3, FLAC), so only a WAV's header
        // is read here, and decoding below is the test for the rest.
        const bool wav = std::filesystem::path(name).extension() == ".wav";
        WavInfo info;
        const bool read = std::filesystem::exists(path) && std::filesystem::file_size(path) > 0 &&
                          (!wav || (wav_info(path, info) && info.frames > 0));
        if (!read) std::printf("      %s is missing or empty, or a WAV that does not read\n", name.c_str());
        CHECK(read);
#if defined(KEYUMI_TEST_DECODE)
        // As LoadSound and LoadMusicStream read it.
        const Wave wave = LoadWave(path.c_str());
        const bool decoded = IsWaveValid(wave) && (!wav || wave.frameCount == info.frames);
        if (!decoded) std::printf("      %s does not decode\n", name.c_str());
        CHECK(decoded);
        UnloadWave(wave);
#endif
    }
}

// The kinds given sounds of their own, and the bosses, are kinds the rules
// have: a misspelled one would be silently never heard.
KEYUMI_TEST(kinds_are_in_the_bestiary) {
    std::vector<std::string> problems;
    const SoundMap map = shipped(problems);
    GameConfig config;
    const ConfigParseResult result =
        config_apply_text("include = \"monsters.toml\"\n", config, std::string(KEYUMI_SOURCE_DIR) + "/config");
    CHECK(result.ok);
    const auto known = [&](const std::string& name) {
        for (int kind = 0; kind < config.monster_kind_count; ++kind) {
            if (name == config.monster_kinds[kind].name) return true;
        }
        std::printf("      %s is not a monster kind\n", name.c_str());
        return false;
    };
    CHECK(map.kinds.size() >= 10);
    for (const auto& [name, picks] : map.kinds) CHECK(known(name));
    for (const std::string& name : map.bosses) CHECK(known(name));
    // Every kind that fights sounds like itself as it winds up.
    for (int kind = 0; kind < config.monster_kind_count; ++kind) {
        if (config.monster_kinds[kind].ability_count == 0) continue;
        const SoundPick& windup = map.pick(FxKind::MonsterWindup, config.monster_kinds[kind].name);
        if (windup.file == map.events[static_cast<std::size_t>(FxKind::MonsterWindup)].file) {
            std::printf("      %s winds up with the shared sound\n", config.monster_kinds[kind].name);
            CHECK(false);
        }
    }
}

// Loops short enough to keep the download small, mono, at the rate the
// generator writes; stingers short.
KEYUMI_TEST(music_is_the_expected_shape) {
    std::vector<std::string> problems;
    const SoundMap map = shipped(problems);
    // Only the generator's own placeholders are held to its shape; a real
    // track dropped in its place (see .placeholders) may be any length or
    // format, and stingers only need to stay short enough not to drag.
    const auto placeholders = [](const std::string& folder) {
        std::map<std::string, bool> names;
        std::ifstream in(kAssets + "/" + folder + "/.placeholders");
        std::string digest, name;
        while (in >> digest >> name) names[folder + "/" + name] = true;
        return names;
    };
    const std::map<std::string, bool> generated = placeholders("music");
    const auto placeholder = [&](const std::string& file) {
        WavInfo info;
        if (!generated.count(file) || !wav_info(kAssets + "/" + file, info)) return false;
        return info.frames > 0;
    };
    for (const SoundPick& track : map.music) {
        if (!placeholder(track.file)) continue;
        WavInfo info;
        CHECK(wav_info(kAssets + "/" + track.file, info));
        CHECK_EQ(info.channels, 1);
        CHECK_EQ(info.rate, 22050);
        const double seconds = static_cast<double>(info.frames) / info.rate;
        CHECK(seconds >= 20.0 && seconds <= 60.0);
    }
    for (const SoundPick& stinger : map.stingers) {
        WavInfo info;
        const bool wav = std::filesystem::path(stinger.file).extension() == ".wav";
        if (!wav || !wav_info(kAssets + "/" + stinger.file, info)) continue;
        CHECK(static_cast<double>(info.frames) / info.rate <= 10.0);
    }
}

KEYUMI_TEST(lookups_fall_through_kind_monster_event) {
    std::vector<std::string> problems;
    const SoundMap map = shipped(problems);
    CHECK_EQ(map.pick(FxKind::Death, "bat").file, std::string("sfx/bat_death.wav"));
    CHECK_EQ(map.pick(FxKind::Death, "grunt").file, std::string("sfx/monster_death.wav"));
    CHECK_EQ(map.pick(FxKind::Death, "").file, std::string("sfx/monster_death.wav"));
    CHECK_EQ(map.pick(FxKind::Death, nullptr).file, std::string("sfx/death.wav"));
    CHECK_EQ(map.pick(FxKind::SwordHit, "warlord").file, std::string("sfx/sword_hit.wav"));
    CHECK(map.pick(FxKind::Jump, "grunt").gain < map.pick(FxKind::Jump, nullptr).gain);
}

KEYUMI_TEST(problems_are_reported_and_the_rest_still_reads) {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "keyumi_test_sounds";
    std::filesystem::create_directories(folder);
    const std::string path = (folder / "sounds.toml").string();
    {
        std::ofstream out(path);
        out << "[events]\nparry = { file = \"sfx/x.wav\", pitch = 9.0, gain = 0.5, loud = true }\n"
               "not_an_event = \"a.wav\"\n"
               "[monster.bat]\ndeath = \"\"\njump = 3\n[music]\nbosses = [\"brute\"]\n[nonsense]\nx = 1\n";
    }
    SoundMap map = default_sound_map();
    std::vector<std::string> problems;
    CHECK(load_sound_map(path, map, problems));
    CHECK_EQ(problems.size(), std::size_t{4});
    const SoundPick& parry = map.events[static_cast<std::size_t>(FxKind::Parry)];
    CHECK_EQ(parry.file, std::string("sfx/x.wav"));
    CHECK_EQ(parry.pitch, 4.0f);
    CHECK_EQ(parry.gain, 0.5f);
    // Chosen silence stays silent rather than falling through.
    CHECK(map.pick(FxKind::Death, "bat").file.empty());
    CHECK(map.bosses == std::vector<std::string>{"brute"});

    std::ofstream(path) << "[events\n";
    std::vector<std::string> broken;
    CHECK(!load_sound_map(path, map, broken));
    CHECK_EQ(broken.size(), std::size_t{1});
    std::filesystem::remove_all(folder);
}

// The client hears a dry fire in the state, since the simulation sends no
// event when the bow is loosed with nothing in the quiver: the press shows in
// the buttons the state keeps, and no arrow comes of it.
KEYUMI_TEST(an_empty_quiver_press_shows_in_the_state) {
    GameConfig config;
    test::classic(config);
    config.pickup_interval = 0;
    GameState state;
    game_state_reset(state, config, 1);
    PlayerInput inputs[kMaxPlayers];
    for (int seat = 0; seat < kMaxPlayers; ++seat) inputs[seat].aim = state.players[seat].aim;
    const auto fired = [&]() {
        for (int index = 0; index < state.events.fx_count; ++index) {
            if (state.events.fx[index].kind == FxKind::ArrowFired && state.events.fx[index].seat == 0) return true;
        }
        return false;
    };

    state.players[0].ammo = 0;
    state.players[0].special_ammo = 0;
    state.players[0].ammo_timer = 0;
    simulate_tick(state, config, inputs);
    CHECK((state.players[0].held_buttons & kButtonShoot) == 0);
    inputs[0].buttons = kButtonShoot;
    simulate_tick(state, config, inputs);
    CHECK((state.players[0].held_buttons & kButtonShoot) != 0);
    CHECK_EQ(state.players[0].ammo, 0);
    CHECK(!fired());

    // With an arrow, the same press looses it.
    inputs[0].buttons = 0;
    simulate_tick(state, config, inputs);
    state.players[0].ammo = 1;
    state.players[0].bow_timer = 0;
    inputs[0].buttons = kButtonShoot;
    simulate_tick(state, config, inputs);
    CHECK(fired());
}

KEYUMI_TEST_MAIN("sounds")
