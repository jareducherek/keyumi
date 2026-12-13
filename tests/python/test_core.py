"""The compiled core as seen from Python: config, batching, buffer views."""

from __future__ import annotations

import numpy as np
import pytest
from keyumi import GameConfig, load_config
from keyumi._core import (
    ACTION_COMPONENTS,
    ACTION_SIZES,
    EVENT_CHANNEL_COUNT,
    MAX_PLAYERS,
    OBSERVATION_SIZE,
    BatchSim,
    SimGroup,
)


def test_config_uses_authoring_units():
    config = GameConfig()
    # Stored as Q16.16 and ticks internally, but presented in the same units
    # the config file uses.
    assert config.move_speed == pytest.approx(8.25, abs=1e-3)
    assert config.arena_half_width == pytest.approx(10.0, abs=1e-3)
    assert config.max_hp == 1  # one hit kills
    assert config.round_time == 3600
    assert config.sword_arc == pytest.approx(100.0, abs=0.1)


def test_config_round_trips_through_text():
    config = GameConfig()
    config.move_speed = 11.25
    config.sword_startup = 3

    restored = GameConfig.from_text(config.to_text())
    assert restored.move_speed == pytest.approx(11.25, abs=1e-3)
    assert restored.sword_startup == 3


def test_new_mechanics_are_exposed_as_config():
    config = GameConfig()

    # Arena topology: a torus by default, so a gap in the floor drops you in
    # through the roof.
    assert config.wrap_x == 1
    assert config.wrap_y == 1

    # Gravity: side-on, pulling players and arrows down the same axis.
    assert config.gravity_angle == pytest.approx(270.0, abs=0.1)
    assert config.gravity_arrow > 0
    assert config.gravity_player > 0

    # The bow fires on the press, with a short wait between shots.
    assert 0 < config.bow_cooldown < 30
    assert config.arrow_speed > 0

    # Parries deflect; arrows do not ricochet unless asked to.
    assert config.parry_deflect_scale > 0
    assert config.arrow_bounces == 0


def test_walls_pickups_and_special_arrows_are_config():
    config = GameConfig()
    assert config.wall_count == 17  # the pillars arena, blocks merged from its tiles
    assert config.pickup_interval > 0
    assert config.pickup_charges > 0
    assert config.ricochet_bounces > config.arrow_bounces
    assert config.explosion_radius > 0
    assert 0 < config.explosion_self_scale < 1


def test_pickups_are_reported_as_an_event_channel():
    from keyumi._core import EVENT_CHANNELS

    assert "pickups_taken" in EVENT_CHANNELS
    assert len(EVENT_CHANNELS) == EVENT_CHANNEL_COUNT


def test_a_missing_policy_file_raises():
    from keyumi._core import MlpPolicy

    with pytest.raises(ValueError, match="cannot open"):
        MlpPolicy("definitely/not/here.kmlp")


def test_scale_fields_round_trip_as_plain_numbers():
    config = GameConfig()
    config.parry_deflect_scale = 1.4
    config.arrow_bounce_scale = 0.5

    restored = GameConfig.from_text(config.to_text())
    assert restored.parry_deflect_scale == pytest.approx(1.4, abs=1e-3)
    assert restored.arrow_bounce_scale == pytest.approx(0.5, abs=1e-3)


def test_config_hash_changes_with_any_field():
    baseline = GameConfig()
    tweaked = GameConfig()
    tweaked.arrow_damage = 35
    assert baseline.hash() != tweaked.hash()


def test_invalid_config_text_raises():
    with pytest.raises(ValueError):
        GameConfig.from_text("[players]\nnot_a_real_key = 3\n")
    with pytest.raises(ValueError):
        GameConfig.from_text("[players]\nmax_hp = \"abc\"\n")
    with pytest.raises(ValueError, match="belongs in the map"):
        GameConfig.from_text("[match]\ngravity_player = 30\n")


def test_shipped_ruleset_loads():
    config = load_config()
    assert config.max_hp > 0


def test_buffers_are_views_not_copies():
    sim = BatchSim(4, GameConfig(), 1)

    # One row per seat in the match, not per seat the build could hold.
    assert sim.seats == 2
    assert sim.actions.shape == (4, 2, ACTION_COMPONENTS)
    assert sim.observations.shape == (4, 2, OBSERVATION_SIZE)
    assert sim.events.shape == (4, 2, EVENT_CHANNEL_COUNT)
    assert sim.dones.shape == (4,)
    assert sim.winners.shape == (4,)

    # Writing through one handle must be visible through another, which is
    # the whole point of exposing the C++ memory directly.
    sim.actions[0, 0, 0] = 7
    assert sim.actions[0, 0, 0] == 7


def test_stepping_advances_every_match():
    sim = BatchSim(8, GameConfig(), 1)
    assert all(sim.tick(i) == 0 for i in range(8))

    sim.actions[:] = 0
    for _ in range(10):
        sim.step()

    assert all(sim.tick(i) == 10 for i in range(8))


def test_observations_are_finite_and_bounded():
    sim = BatchSim(16, GameConfig(), 2)
    rng = np.random.default_rng(0)

    for _ in range(300):
        sim.actions[:] = rng.integers(0, 2, size=sim.actions.shape, dtype=np.int32)
        sim.step()
        assert np.all(np.isfinite(sim.observations))
        assert np.max(np.abs(sim.observations)) < 10.0


def test_matches_restart_when_they_finish():
    config = GameConfig()
    config.round_time = 20
    sim = BatchSim(4, config, 1)
    sim.actions[:] = 0

    seen_done = False
    for _ in range(60):
        sim.step()
        if sim.dones.any():
            seen_done = True
            index = int(np.flatnonzero(sim.dones)[0])
            assert sim.tick(index) == 0
            # Terminal observations are captured before the restart.
            assert np.any(sim.terminal_observations[index] != 0.0)

    assert seen_done
    assert sim.episodes_completed > 0


def test_scripted_actions_fill_one_seat_only():
    sim = BatchSim(8, GameConfig(), 1)
    seat_one_activity = 0

    for _ in range(60):
        sim.actions[:] = 0
        sim.fill_scripted_actions(1, 0.9, 1)

        # Seat 0 is the caller's to write and must never be touched.
        assert np.all(sim.actions[:, 0, :] == 0)
        seat_one_activity += int(np.count_nonzero(sim.actions[:, 1, :]))
        sim.step()

    assert seat_one_activity > 0, "the scripted bot never issued an action"


def test_actions_stay_inside_the_action_space():
    sim = BatchSim(8, GameConfig(), 1)
    sizes = np.asarray(ACTION_SIZES, dtype=np.int32)

    for _ in range(120):
        sim.actions[:] = 0
        sim.fill_scripted_actions(0, 1.0, 3)
        sim.fill_scripted_actions(1, 0.4, 4)
        assert np.all(sim.actions >= 0)
        assert np.all(sim.actions < sizes)
        sim.step()


def test_scripted_bot_beats_an_idle_opponent():
    sim = BatchSim(32, GameConfig(), 1)
    wins = {0: 0, 1: 0, -1: 0}

    for _ in range(4000):
        sim.actions[:] = 0
        sim.fill_scripted_actions(1, 1.0, 1)
        sim.step()
        for winner in np.asarray(sim.winners)[np.asarray(sim.dones, dtype=bool)]:
            wins[int(winner)] += 1
        if sum(wins.values()) >= 32:
            break

    assert wins[1] > wins[0]


def test_observations_stay_bounded_under_gravity_and_wrapping():
    # The encoder normalizes against config values, and wrapped offsets are
    # bounded by half an arena. A ruleset with everything turned on must not
    # push the observation outside the declared Box.
    config = GameConfig()
    config.gravity_player = 20.0
    config.gravity_arrow = 12.0
    config.wrap_x = 1
    config.wrap_y = 1
    config.arrow_bounces = 3

    sim = BatchSim(16, config, 3)
    rng = np.random.default_rng(1)

    for _ in range(400):
        sim.actions[:] = rng.integers(0, 2, size=sim.actions.shape, dtype=np.int32)
        sim.fill_scripted_actions(1, 0.8, 1)
        sim.step()
        assert np.all(np.isfinite(sim.observations))
        assert np.max(np.abs(sim.observations)) < 10.0


def test_reset_is_reproducible():
    sim = BatchSim(4, GameConfig(), 1)
    sim.actions[:] = 1
    for _ in range(50):
        sim.step()
    first = [sim.state_hash(i) for i in range(4)]

    sim.reset(1)
    sim.actions[:] = 1
    for _ in range(50):
        sim.step()
    assert [sim.state_hash(i) for i in range(4)] == first


def test_threads_do_not_change_results():
    config = GameConfig()
    config.round_time = 90
    serial = BatchSim(29, config, 4)
    threaded = BatchSim(29, config, 4, threads=4)
    assert (serial.threads, threaded.threads) == (1, 4)

    rng = np.random.default_rng(0)
    for _ in range(400):
        actions = rng.integers(0, 2, size=serial.actions.shape, dtype=np.int32)
        for sim in (serial, threaded):
            sim.actions[:] = actions
            sim.fill_scripted_actions(1, 0.6, 2)
            sim.step()
        assert np.array_equal(serial.actions, threaded.actions)
        assert np.array_equal(serial.observations, threaded.observations)
        assert np.array_equal(serial.dones, threaded.dones)
    assert serial.episodes_completed == threaded.episodes_completed > 29

    threaded.threads = 2
    assert threaded.threads == 2


def test_a_group_steps_exactly_as_its_batches_do_alone():
    duel = GameConfig()
    duel.round_time = 90
    lobby = load_config("config/modes/ffa4.toml")
    lobby.round_time = 120
    horde = load_config("config/modes/horde.toml")
    horde.round_time = 150

    def batches():
        return [BatchSim(13, duel, 4), BatchSim(7, lobby, 9), BatchSim(21, horde, 5)]

    alone, grouped = batches(), batches()
    group = SimGroup(grouped, threads=4)
    assert group.threads == 4

    rng = np.random.default_rng(0)
    for tick in range(300):
        entries = [(0, 0.6, 2), (2, 0.9, 3)] if tick % 3 else [(1, 0.6, 2)]
        for sim, twin in zip(alone, grouped):
            actions = rng.integers(0, 2, size=sim.actions.shape, dtype=np.int32)
            sim.actions[:], twin.actions[:] = actions, actions
        for index, skill, seed in entries:
            alone[index].fill_scripted_actions(1, skill, seed)
        group.fill_scripted_actions(1, entries)
        for sim in alone:
            sim.step()
        group.step()
        for sim, twin in zip(alone, grouped):
            for name in ("actions", "observations", "terminal_observations", "events", "dones", "winners"):
                assert np.array_equal(getattr(sim, name), getattr(twin, name)), name
    assert [sim.episodes_completed for sim in alone] == [sim.episodes_completed for sim in grouped]
    assert all(sim.episodes_completed > sim.count for sim in grouped)


def test_out_of_range_access_raises():
    sim = BatchSim(2, GameConfig(), 1)
    with pytest.raises(IndexError):
        sim.state_hash(5)
    with pytest.raises(IndexError):
        sim.player_hp(0, 9)
    # Seat 2 exists in the build but not in a two-player match.
    with pytest.raises(IndexError):
        sim.player_hp(0, 2)
    with pytest.raises(IndexError):
        sim.fill_scripted_actions(2, 0.5, 1)


# ---------------------------------------------------------------------------
# Players, teams, and modes
# ---------------------------------------------------------------------------


def test_player_fields_on_the_config_set_every_seat():
    config = GameConfig()
    config.max_hp = 140
    assert all(config.player(seat).max_hp == 140 for seat in range(MAX_PLAYERS))

    # And one seat can be changed on its own.
    config.player(1).has_bow = 0
    assert config.player(1).has_bow == 0
    assert config.player(0).has_bow == 1
    assert config.has_bow == 1  # the config-level view reads seat 0


def test_player_sections_override_one_seat():
    config = GameConfig.from_text(
        "[match]\n"
        "player_count = 3\n"
        "[player.2]\n"
        "has_sword = false\n"
        "max_hp = 70\n"
        "[players]\n"  # the template, even though it comes later
        "max_hp = 120\n"
    )
    assert config.active_players == 3
    assert config.player(0).max_hp == 120
    assert config.player(1).max_hp == 70
    assert config.player(1).has_sword == 0
    assert config.player(2).max_hp == 120


def test_teams_default_to_free_for_all_and_pvm_unites_everyone():
    config = GameConfig.from_text("[match]\nplayer_count = 4\n[player.3]\nteam = 0\n")
    assert [config.team_of(seat) for seat in range(4)] == [0, 1, 0, 3]

    config.mode = 1
    assert config.pvm
    assert [config.team_of(seat) for seat in range(4)] == [0, 0, 0, 0]


def test_mode_choices_parse_by_name():
    assert GameConfig.from_text('[match]\nmode = "pvm"\n').pvm
    with pytest.raises(ValueError, match="pvp, pvm"):
        GameConfig.from_text('[match]\nmode = "coop"\n')


def test_a_lobby_sizes_every_buffer():
    from keyumi._core import MAX_PLAYERS as capacity

    config = GameConfig.from_text(f"[match]\nplayer_count = {capacity}\n")
    sim = BatchSim(3, config, 1)
    assert sim.seats == capacity
    assert sim.observations.shape == (3, capacity, OBSERVATION_SIZE)

    for seat in range(capacity):
        sim.fill_scripted_actions(seat, 0.7, 1)
    for _ in range(100):
        sim.step()
    assert np.all(np.isfinite(sim.observations))


def test_monsters_and_stages_load_from_text():
    config = GameConfig.from_text(
        '[match]\nmode = "pvm"\n'
        "[[stages]]\n"
        "[[stages.waves]]\n"
        'spawns = [{ monster = "archer", count = 2, delay = 30, interval = 15 }]\n'
        "[monster.archer]\n"
        'brain = "sniper"\n'
        'hitbox = "capsule"\n'
        "half_height = 0.3\n"
        "hp = 25\n"
        'abilities = ["shot"]\n'
        "[ability.shot]\n"
        'type = "projectile"\n'
        "range_max = 12\n"
    )
    assert config.stage_count == 1
    assert config.monster_kind_count == 1
    archer = config.monster_kind("archer")
    assert archer.brain == 3
    assert archer.hitbox == 2
    assert archer.hp == 25
    assert archer.ability_slots == [0]
    shot = config.ability("shot")
    assert shot.type == 1
    assert shot.range_max == pytest.approx(12.0)

    sim = BatchSim(1, config, 1)
    for _ in range(60):
        sim.step()
    assert sim.monsters_alive(0) == 2
    assert sim.stage_index(0) == 0


def test_every_shipped_mode_loads():
    import pathlib

    modes = sorted((pathlib.Path(__file__).resolve().parents[2] / "config" / "modes").glob("*.toml"))
    assert modes, "no mode files shipped"
    for path in modes:
        config = load_config(str(path))
        sim = BatchSim(2, config, 1)
        for seat in range(sim.seats):
            sim.fill_scripted_actions(seat, 0.8, 1)
        sim.step()
        assert np.all(np.isfinite(sim.observations)), path.name
