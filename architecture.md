# Keyumi Architecture

Last checked against the code: 2026-11-19. How to build and test is the reference's
[Build & test](docs/reference.md#build--test); [docs/README.md](docs/README.md) lists
the other documents.

A deterministic side-on arena archery game for up to eight players, in the
manner of TowerFall: Ascension. Its kit is small: running and jumping in rooms
that wrap every way, a bow whose few arrows stick where they land and have to
be picked up or caught out of the air, a double jump, a dash any of eight
ways that a wall jump gives back, a stomp, wall jumps, and a short sword swing that parries arrows; one hit ends
a player unless a shield takes it. Game modes are rulesets that recombine
that kit, so last one standing, headhunters, team deathmatch, survival
against monsters, and a fifteen-mission quest campaign all run on the same
simulation, and so do a ruleset with no gravity at all and one with health.
A self-play reinforcement learning environment is built on the same
simulation the humans play.

This document describes what exists, not what is planned. Where a decision was
load-bearing, the reason is recorded, because those are the parts that are
expensive to rediscover later.

---

## 1. The one constraint everything else follows from

**The simulation produces bit-identical results on every machine, every run.**

That single requirement shapes the rest of the design:

- There are **no floating point numbers anywhere in the simulation**. Positions,
  velocities, and distances are Q16.16 fixed-point integers; angles are 16-bit
  binary radians. Floats appear only at the boundaries, where observations are
  handed to a neural network and where the renderer converts to pixels.
- `GameState` is **trivially copyable**: no pointers, no heap, no `std::vector`.
  Saving a snapshot is a `memcpy`, which is what makes rollback netcode a matter
  of plumbing rather than a rewrite. Every pool (players, monsters, arrows) has
  a fixed capacity and a runtime count.
- `GameConfig` is trivially copyable too, so a whole ruleset, per-seat rules
  and level geometry included, is one value passed by reference.
- Iteration order is fixed everywhere, down to the tiebreak when two bodies
  occupy the same point.

Determinism buys three things at once: rollback netcode, reproducible training
runs, and replays that are a seed plus an input log rather than a state dump.

---

## 2. Layout

```text
core/          Pure C++ simulation. No rendering, no Python, no I/O beyond config files.
  include/keyumi/
    fixed.hpp         Q16.16 arithmetic, binary-radian trig, Vec2
    trig_table.hpp    Generated quarter-wave sine table (see tools/gen_trig_table.py)
    rng.hpp           xorshift64*, with unbiased bounded draws
    shape.hpp         Hitbox shapes: circle, box, capsule, and the queries between them
    config.hpp        GameConfig: match, level, per-player, ability, monster, and stage layers
    config_io.hpp     Reading and writing a GameConfig as TOML: the field tables, the
                      reader, validate_config; kept out of config.hpp so the simulation's
                      files compile without <string>, <vector>, or the parser
    world.hpp         World: the live level (topology, gravity, walls, platforms), shortest_delta
    game_state.hpp    PlayerState, Monster, Arrow, Pickup, StageState, inputs, TickEvents and FxEvent
    simulation.hpp    simulate_tick, arena topology, geometry and combatant queries
    brains.hpp        IMonsterBrain, the scripted brains, think_monsters, BrainTrace
    replay.hpp        Recording, saving, loading, seeking, and verifying replays
    replay_scan.hpp   Moments worth finding again, and how each monster kind fought
    match.hpp         Match: rounds, countdowns, and score around a GameState, in ticks
    rollback.hpp      RollbackSession: prediction, snapshots, and rewinding to correct guesses
    netplay.hpp       NetSession over a Transport, its wire protocol, and LoopbackNetwork
    lobby.hpp         LobbyHost and LobbyGuest: joining, fetching the ruleset, seats, the start
    map.hpp           Map files: loading a TOML level into a ruleset, MapInfo
    observation.hpp   The C++/Python contract: observation and action layout
    policy.hpp        IPolicy, IdlePolicy, ScriptedPolicy
    mlp_policy.hpp    Hand-rolled MLP inference over a .kmlp file
    batch_sim.hpp     N independent matches stepped in one call
    worker_pool.hpp   The persistent threads a batch is split across
    map_check.hpp     Mistakes the map reader cannot see: buried walls and ledges, unreachable spawns
    file_io.hpp       Writing a file whole and renaming it into place, so a crash never leaves half
    version.hpp       The build's version (VERSION plus the commit) and the simulation's own
  src/
    simulation.cpp    The tick order and the round-end rules
    shape.cpp         Closest points between cores, contacts, sweeps, sectors
    level.cpp         The World from a ruleset, world events, walls, platforms, edges, gravity, rays
    movement.cpp      Player timers, steering, jump, dash, body separation
    combat.cpp        Damage, arrows, explosions, swords, pickups
    monsters.cpp      Monster locomotion and abilities, carrying out MonsterInput
    stages.cpp        The PvM stage director: waves, spawn groups, caps
    brains.cpp        The scripted monster brains, which run outside the tick
    replay.cpp        The replay file format and playback
    replay_scan.cpp   The moment scanner: live, over a replay, and the per-kind table
    match.cpp         The round flow
    rollback.cpp      The rollback session
    netplay.cpp       Hellos, input batches with acknowledgements, hash checks, time sync, the fake network
    lobby.cpp         The lobby messages, ruleset chunks, LAN probes and beacons
    wire.hpp          The little-endian datagram writer and reader netplay and the lobby share
    map.cpp           The map reader; config.cpp, the ruleset reader and writer, shares it
    sim_internal.hpp  What the tick's files share; nothing else includes it
net/           keyumi_net: UdpTransport, the one part of the core's networking that touches
               sockets (POSIX or Winsock); the client links it, the core does not
bindings/      pybind_module.cpp: the pybind11 module (keyumi._core), zero-copy numpy views;
               rollout_nets.cpp: RolloutNets, training's own C++ forward pass and sampler
python/keyumi/ Rulesets and suites, the vectorized env, the actor-critic and PPO, rewards, opponent pool,
               weight export, where the repository is (paths.py); training/: the trainers, evaluation,
               trials, the ladder, recipes, moments in replays, and a run's evolution over its checkpoints
client/        raylib client: menu, modes, matches, LAN lobbies, replay playback, the sprite
               viewer, sprites and their animation rules, particles, sound. app.hpp is the
               session, a frame_ method a scene, its methods in app_*.cpp by concern
assets/        Sprites and sounds the client loads; every file is optional
bots/          The shipped bots: the difficulty ladder (ladder.txt plus its .kmlp files), the rival,
               the speedrunner, and their best runs
config/        ruleset.toml, the base values; monsters.toml, the bestiary; modes/*.toml, the game
               modes; maps/*.toml, the levels modes play on. All TOML.
tools/         Replay checker and verifier, balance runner, soak, map checker, Aseprite importer,
               sprite, sound, and music generators, trig table generator, config dumper
replays/       Matches the client recorded (not committed)
tests/cpp/     C++ cases, a binary for each part
tests/python/  The env and suites, reward math, export round-trip, modes, the training tools
docs/          The index of these documents
```

---

## 3. Numeric foundation

### Fixed point

`fx` is an `int32_t` holding a Q16.16 value: 16 integer bits, 16 fractional
bits, so `kFxOne == 65536` and the smallest representable step is about
0.0000153 world units.

The default arena is 20 by 15 world units and the largest shipped one is 32 by
19. Everything is sized so that intermediate products fit comfortably in
`int64_t`, which is what `fx_mul` and `fx_sq` use internally before shifting
back down.

`fx_sqrt_q32` takes the exact integer floor of a square root of a Q32.32 value,
so that `length()` can square two coordinates without overflowing first. It
starts from a 256-entry table of roots, takes two integer Newton steps from
above, and steps down to the exact floor: about six times faster than the
bit-by-bit loop it replaced, which builds that table at compile time and
which `test_fixed` holds it to, value for value.

### Angles

`angle_t` is a `uint16_t` covering a full turn in 65536 steps. Wraparound is
free: it is what the integer type does anyway, so there is no normalization step
to forget. A quarter turn is 16384.

`fx_sin` reduces to the first quadrant and interpolates within a committed
1025-entry table. **The table is generated once and checked in** rather than
computed at compile time, because compile-time floating point evaluation is not
guaranteed bit-identical across compilers, and the entire determinism guarantee
rests on those numbers being the same everywhere. Regenerate with
`tools/gen_trig_table.py` only if you intend to invalidate every existing replay.

`angle_from_vec` uses Rajan's polynomial approximation of atan2, scaled to
binary radians. It is accurate to within 16 steps, about 0.088 degrees.

Measured accuracy, verified in `tests/cpp/test_fixed.cpp`: sine and cosine are
within 1 LSB across all 65536 angles, and `fx_sqrt` is within 1 LSB of the
reference across the tested range.

---

## 4. Game modes and the ruleset

A game mode is a ruleset, and a ruleset is one `GameConfig` with six layers:

| Layer | Declared in | Holds |
| :--- | :--- | :--- |
| Match | `KEYUMI_CONFIG_FIELDS` | mode, player count, round time, friendly fire, arrows in flight, special arrows, pickups, stage pacing |
| Level | `KEYUMI_LEVEL_FIELDS`, and the geometry arrays | arena size and wrapping, gravity, walls, platforms, spawns, monster entrances, world events; always from a map |
| Players | `KEYUMI_PLAYER_FIELDS`, one `PlayerRules` per seat | team, loadout, hitbox, movement, jump, dash, sword, parry, bow |
| Abilities | `KEYUMI_ABILITY_FIELDS`, up to 32 named `AbilityRules` | type, range band, reach and arc, damage, frame data, cooldown, projectile speed, count and spread, summon kind and cap |
| Monsters | `KEYUMI_MONSTER_FIELDS`, up to 24 named `MonsterRules` | hitbox, health, contact damage, locomotion style and speed, brain preset, aggro and preferred range, flee threshold, up to 4 abilities |
| Stages | `StageRules`, up to 12 | up to 8 waves with triggers, 16 spawns, a cap on monsters alive |

The level's geometry is fixed-capacity arrays: up to 32 walls, 24 one-way
platforms, a spawn point per seat, 24 monster spawn points in up to 8 named
groups, and up to 16 **world events** that change the level on a schedule
(section 5).

Each X-macro declares a field once and generates the struct member, the parse
table entry, and the Python property, so adding a knob means adding one line.
Values are authored in human units (world units, units per second, ticks,
degrees, true or false, or a named choice such as `mode = "pvm"`) and
converted to simulation units on load.

### Why per-seat rules rather than shared stats with toggles

Every player stat lives in `PlayerRules`, and every seat has its own copy. One
seat can be a sword-only bruiser with 125 health and a fast dash while another
is an archer with a quicker draw, and nothing in the simulation special-cases
either: it reads `config.player(seat)` wherever it used to read a global. The
alternative, global stats plus a few loadout toggles and multipliers, would have
been smaller, but every asymmetric mode beyond "has a bow or not" would have
needed a new special case.

### The file format

Every file under `config` is TOML: `ruleset.toml` (the base values),
`monsters.toml` (the bestiary), `modes/*.toml`, and `maps/*.toml` (below).
TOML has comments, named and typed values, and lists, and every editor and
language reads it, so nothing about a ruleset depends on knowing a private
syntax.

```toml
include = ["../ruleset.toml", "../monsters.toml"]   # files applied first, in order
map = "pillar_court"                                # the level, from config/maps

[ruleset]                     # what menus call it
name = "Co-op stages"
description = "Players against three stages of monsters from the bestiary."

[match]                       # KEYUMI_CONFIG_FIELDS
mode = "pvm"
player_count = 2
stage_revive = true

[players]                     # KEYUMI_PLAYER_FIELDS, for every seat
move_speed = 8

[player.2]                    # an override for one seat
has_sword = false
hitbox = "capsule"
hitbox_half_height = 0.3

[ability.arrow]               # an ability, created on first mention
type = "projectile"
range_min = 3
range_max = 13
startup = 30

[monster.archer]              # a monster kind, likewise
hitbox = "capsule"
half_height = 0.3
brain = "sniper"
abilities = ["arrow", "bite"] # by name, in slot order

[[stages]]                    # stages, in order
max_alive = 10

[[stages.waves]]              # the first wave starts with its stage
spawns = [{ monster = "grunt", count = 3, delay = 60, interval = 25, per_player = 1 }]

[[stages.waves]]
trigger = "cleared"           # or "start", "after" with ticks, "remaining" with alive
spawns = [{ monster = "archer", count = 2, interval = 60, at = "east" }]
```

A spawn needs a monster and a count; `delay` defaults to 0, `interval` to 30,
and `per_player` adds that many more for every player past the first.

Four rules make layering predictable:

- **`include` resolves relative to the file that names it**, and nests up to 8
  deep, so a mode is a small overlay on `ruleset.toml` rather than a copy of it.
- **`[player.N]` overrides are held back and applied last.** A seat override
  wins over a `[players]` value no matter which file in the include chain set
  which, or in what order.
- **Names are resolved at the end.** A spawn's monster kind and group, a
  monster's abilities, and a summon's kind can all be defined after the line
  that names them, or in another file. Kinds and abilities are numbered in the
  order the files write them.
- **A file's stages replace the stages it included**, since a mode's stages
  are its own; abilities and monsters merge by name.

Within one file the order is fixed, whatever order the file writes its tables
in: includes, then the level, then `[match]`, `[players]`, seats, abilities,
monsters, and stages.

Errors are collected rather than thrown: an unknown key, a value of the wrong
type, a bad choice, a seat out of range, a level value under `[match]`, or a
name that points at nothing all report themselves with a file and line number
while the valid values still apply, so a typo during live tuning does not take
the client down. A file that is not valid TOML reports where and applies
nothing.

Every value is also held to the range the simulation is built for
(`validate_config`): counts that size a loop or fill a fixed pool, an arena
neither vanishing nor too wide for Q16.16 distances, walls and ledges of real
size, stage spawns that name what exists. Where a ruleset comes from decides
what else it may do. This machine's files keep their full freedom: includes,
a map, a map's base. Rules that came from somewhere else, a host's ruleset in
a lobby or the one inside a replay someone shared, are read as untrusted
(`ConfigSource::Untrusted`): naming any file is an error, and reading them
never touches the filesystem. Nothing legitimate is lost, since
`config_to_text` writes the level out inline.

`config/monsters.toml` is the shared **bestiary**: the abilities and monster
kinds PvM modes include, so a mode lays out stages and nothing else. It holds
ten kinds covering every hitbox, locomotion style, brain preset, and ability
type: grunt, archer, bat, brute, imp, slime, wolf, totem, shaman, and the
finale's warlord. Under one-hit rules a kind counts **hits** rather than
damage: `hits = 1` dies to any hit, and the bosses take a few (the totem 2,
the brute 3, the warlord 6), each arrow, swing, or burst one hit whatever its
damage, shown over them as pips. `hits = 0` keeps counting damage against
`hp`. Every attack winds up for at least sixteen frames, since a blow that
lands ends a life.

`config_to_text` writes a whole ruleset back out as TOML: seat 1 as the
template, the other seats only where they differ, the level as a `[level]`
table in a map's schema, then abilities, monsters, and stages. The output
reads back to the same hash, and writing it again gives the same text.
`config/ruleset.toml` is that output for the compiled-in defaults, with a
`[ruleset]` name, generated by `build/keyumi_dump_config`, and a test checks
that it reads back to exactly the defaults.

`GameConfig::hash()` walks the declared fields of every layer and the geometry
in use **rather than the raw bytes**, because 16-bit angle fields leave padding
in the struct and two identical rulesets would otherwise hash differently.
Replays carry this text and this hash (section 12), and refuse to play when
the text no longer reads back to the hash.

### Maps

A ruleset says how a match plays and a map says where. A map is one TOML file
in `config/maps` holding a whole level and nothing else, and `map = "NAME"`
replaces whatever level came before. A bare name is found in a `maps`
directory beside the ruleset or beside its parent, which is how both
`config/modes/*.toml` and `config/ruleset.toml` find `config/maps`; a name
with a slash or `.toml` is a path.

**Every mode takes its level from a map.** The reader refuses level values
under `[match]`, and a test fails if a mode writes out a `[level]` of its own
instead of naming a map. `[level]` exists because it is the form a ruleset is
written out in: `config_to_text` expands a map into it, which is what a replay
carries, so a replay never needs the map file it was played on, and tests use
it to build levels inline. A ruleset that names no map, like the compiled-in
defaults, plays on the pillars arena, and a test holds `pillars.toml` to that
level wall for wall; `keyumi_dump_config --map FILE` prints a map as the C++
initializers the compiled-in level is written in.

A level can be drawn rather than listed: a `[tiles]` table holds the arena as
text, one character per cell, the top row first. `#` is a solid block, and
neighbouring blocks merge into as few walls as line up; `-` is a one-way ledge
along the top of its cell; `1` to `8` are the seats' spawns, standing on the
floor of their cell; a letter is a monster entrance in the group `monsters`
names for it, and `*` one in no group. `cell` sets the world units per
character (1 by default), and the grid sets the arena's size unless `[arena]`
says otherwise. Walls and ledges listed by hand come first, so events still
name them by number, then the grid's.

```toml
[tiles]
monsters = { e = "east" }
rows = """
###....######....###
#..1............2.e#
#####..######..#####
"""
```

A map can build on another with `base`: the base's level comes first, then the
map's own, its tables overriding the base's values key by key and its lists
adding to the base's. That is how a layout gets variants, such as the same
walls with spawns for teams, without copying it. Events can name the base's
walls and platforms by id. What a map says about itself in `[map]` is its own
and never inherited.

```toml
[map]                         # about the map; none of it affects play
name = "Flip Arena"           # required
base = "pillars"              # optional: another map in this directory to build on
description = "..."
tags = ["platforming", "gravity", "duel"]
players = [2, 2]              # fewest and most it suits, or one count
symmetry = ["mirror_x", "mirror_y", "rotate_180"]   # also rotate_90; tested

[arena]                       # all optional; omitted keys keep the ruleset's
half_width = 16
half_height = 9
spawn_separation = 14
wrap = { x = true, y = false }

[gravity]                     # optional, as the ruleset's gravity fields
angle = 270
player = 32
arrow = 8
terminal_speed = 40

[[walls]]
id = "floor_bump"             # optional, unique; events refer to it
center = [0, -7.5]
half = [0.6, 1.5]

[[platforms]]
id = "left_low"
center = [-8, -5.5]
half_length = 3
vertical = false

[[spawns]]                    # one per seat, in seat order
at = [-12, -8.5]

[[monster_spawns]]
at = [14, 7]
group = "east"                # stage lines ask for one with at=east

[[events]]                    # world events (section 5)
at = 720
every = 720                   # optional
warn = 90                     # optional
turn_gravity = 180            # exactly one of: gravity, turn_gravity,
                              # player_gravity, arrow_gravity, wrap_x, wrap_y
                              # (true, false, or "toggle"), wall, platform
# wall = "floor_bump", to = [x, y], half = [hx, hy]       (half optional)
# platform = "left_low", to = [x, y], half_length = 4     (half_length optional)
```

Every value is named, so nothing depends on the order of numbers on a line,
and a wall or platform is referred to by its id or its place in the list from
1. Units are the ruleset's: world units, units per second, ticks, degrees. A
map with no walls is an open arena. Every key is
checked, so a typo is reported with its file and line, and as elsewhere the
valid parts still apply; a file that is not valid TOML applies nothing.

toml++ reads the files. It is one pinned single header that CMake downloads,
and only `config.cpp` and `map.cpp` include it.

`test_maps.cpp` holds every shipped map to its claims. Each loads without an
error and has a name and tags; its listed spawns sit inside the arena, clear of
walls, one per seat for as many players as it says it suits; and each symmetry
it names holds exactly for the places of its walls, platforms, and monster
entrances, with a quarter turn also needing a square arena. That check is what lets the library
grow without each map being reviewed by hand.

`map_check.hpp` finds what the reader cannot: a wall inside another, a ledge
buried in a wall, spawns or monster entrances in a wall or off the arena, and
spawns a player cannot get between, in both directions. Top-down that is a
flood fill of where the body fits; under gravity it runs the movement code
from every place a player can stand, walking, jumping with and without the
air jump, dashing, and dropping through ledges, so a ledge one unit too high
for the mode's jump is caught. `test_maps` runs it on every map with the
standard ruleset and on every mode with its own, the map browser lists what
it finds, and `build/keyumi_check_maps [FILE...]` runs it from the shell.

| Map | Used by | What it is |
| :--- | :--- | :--- |
| `pillars.toml` | `duel`, `sword_duel`, `bow_vs_sword` | The standard arena and the compiled-in level: a 20 by 15 room that wraps every way, a block in the middle, ledges either side, and floor gaps under roof gaps |
| `pillars_teams.toml` | `teams_2v2` | Pillars, with each team starting on its own side |
| `pillar_court.toml` | `coop_stages` | Pillars, with the players on the middle ledge and monsters coming in through the sides, the roof, and the floor |
| `ledges.toml` | `platform_duel` | Mirrored one-way ledges a jump apart in a 24 by 16 room that wraps every way |
| `flip_arena.toml` | `gravity_flip` | Symmetric top to bottom, so a flipped level plays the same, and wrapping every way |
| `quarter_box.toml` | `gravity_shift` | A square box that looks the same from all four sides, with horizontal and vertical ledges |
| `loop.toml` | `loop_arena` | A 20 by 15 torus with no floor at all, ledges in tiers round a block, posts at the middle and the seam |
| `yard.toml` | `brawl8` | A 32 by 19 room in tiers for up to eight, wrapping every way |
| `crossroads.toml` | `ffa4` | A 24 by 16 room for four, wrapping every way |
| `horde_field.toml` | `horde` | A wide closed hall in tiers with monster entrances at every corner and edge |
| `drawbridge.toml` | `drawbridge` | Keeps with parapets either side of a bottomless chasm, two bridges sliding across it every six seconds |
| `pinwheel.toml` | `pinwheel` | An 18 by 18 room alike from every side and wrapping every way, gravity turning a quarter every ten seconds |
| `spire.toml` | `spire` | A tower up the middle of a small wrapping room, its top the high ground |
| `thornwood.toml` | `thornwood` | A great tree: branches up its trunk to a crown, hedges either side, gaps under it |
| `sunken_keep.toml` | `sunken_keep` | Two towers with windows over a sunken court, gaps in its floor |
| `glade.toml` ... `throne.toml` | `config/campaign/` | One map per campaign mission, tagged `campaign`, each naming a theme |

### Shipped modes

As in TowerFall, a versus match is a mode, an arena, and a variant. The menu
lists a short set of modes; the rest are still files, played with `--mode`,
kept for tests and training, and marked `listed = false` in their
`[ruleset]` table.

| File | In the menu | What it is |
| :--- | :--- | :--- |
| `duel.toml` | Last one standing | Two to four players, one hit each; the last one up takes the round, three rounds the match |
| `headhunters.toml` | Headhunters | Two to four; the fallen come back, and the first to five kills wins (a kill of yourself costs one) |
| `teams_2v2.toml` | Team deathmatch | Two on two, the last team standing takes the round; teammates' arrows and blades pass through each other |
| `horde.toml` | Survival | PvM, alone or together: one hit each against waves that never stop, until everyone has fallen |
| `trials.toml` | Trials | Alone against a minute's clock: break eight targets (the bestiary's `target`, which hangs still and breaks to anything), with only the three arrows carried (`arrow_pickup = false`: spent arrows break where they land), the sword, and stomps, on any map tagged `trials` (Pillars, Thornwood, Crossroads, Spire, Sunken Keep, and Ledges; each puts one target in each of groups `t1` to `t8`); the result says the time against that trial's best |
| `coop_stages.toml` | | PvM: three stages of waves from the bestiary |
| `sandbox.toml` | Sandbox | Endless practice with the tuning panel (Tab): about forty ruleset fields as sliders that change the rules mid-match, each marking where it started; Save writes what moved to `tuning.toml` beside the settings file (falling back to `config/tuning.toml` in a checkout that has no saved one), laid over the sandbox whenever it loads. Player fields take hold on the next tick, gravity (the level's) when closing the panel restarts the round; a game-speed slider tries a faster or slower pace without saving it |
| `sword_duel.toml` | | Blades only: no bows, no chests |
| `bow_vs_sword.toml` | | Asymmetric: a shielded, quicker swordsman against an archer with quicker shots |
| `platform_duel.toml` | | Higher jumps and an air dash on mirrored one-way ledges |
| `ffa4.toml`, `brawl8.toml` | | Four and eight players, on Crossroads and the Yard |
| `gravity_flip.toml`, `gravity_shift.toml`, `pinwheel.toml` | | Gravity that turns: upside down, or a quarter at a time |
| `loop_arena.toml`, `drawbridge.toml`, `spire.toml`, `thornwood.toml`, `sunken_keep.toml` | | A duel on that arena |

The quest is the campaign, on its own menu entry.

Under the mode, the menu has four rows of its own (`client/src/match_setup.cpp`):

- **Arena**: any map tagged `duel`, `lobby`, or `teams` and not `pvm`, which
  replaces the mode's map. A team mode only offers arenas with a spawn for
  every seat.
- **Players**: two up to as many as the arena has spawns, in a mode whose
  seats are not tied to teams; bots take the seats nobody at the machine
  does.
- **First to**: how many rounds take the match (1 to 10), or in headhunters
  how many kills win it (3 to 20), written into `rounds_to_win` or
  `kills_to_win`.
- **Variant**: one of standard, no swords, swords only, shields on (every
  life behind a shield), bomb arrows and ricochet arrows (every life's quiver
  is of that kind, `start_arrows`), wings (`start_wings`), or no chests.

Each is a ruleset option a mode file could set itself, laid over the mode
as it loads, so the match records, replays, and goes online like any other.

The rules for a match's length and for headhunters are in `[match]`:
`rounds_to_win` (0 leaves it to the client's best-of), `kills_to_win` (0 is
last one standing), and `respawn_time`. In headhunters a kill scores one for
the killer and a death by your own hand, a teammate's, or the arena costs
the fallen one; the fallen come back after `respawn_time` at the spawn
farthest from every foe still standing, untouchable for a second, and the
HUD shows each seat's kills and how soon it is back. The clock goes to the
most kills, a tie to nobody.

The campaign's missions live in `config/campaign/`, listed in order by
`config/campaign.toml`; see [docs/reference.md](docs/reference.md).

Every shipped mode is parsed by a C++ test and played by scripted bots in a
Python test, so a mode that stops loading or produces a non-finite observation
is caught.

---

## 5. Simulation

### The tick

One tick is 1/60th of a second. `simulate_tick` runs eleven phases in a fixed
order, and **the order is part of the game's behavior**: changing it changes
outcomes, so it is documented in `simulation.hpp` rather than left implicit.

1. Clear per-tick events, record which buttons went down this frame, and carry
   out any world events due this tick, so the whole tick plays in the changed
   level.
2. Advance player timers (cooldowns, ammo regeneration, sword phases, dash),
   and bring back the fallen whose time is up where the mode does
   (Headhunters, and a mission's rivals).
3. Apply movement and jumps, add gravity, integrate, then resolve the arena
   edge, interior walls, and one-way platforms.
4. Monsters: carry out their brains' inputs. Advance ability phases, land or
   launch abilities, start new ones, then move by locomotion style.
5. Stomps, then separate overlapping bodies, players and monsters alike, and
   resolve again.
6. Collect arrows lying about; chests fall, open to a touch, expire, and spawn.
7. Start or continue player actions (swing, bow shot, dash).
8. Run the stage director: spawn waves, clear stages, restore players.
9. Advance arrows under gravity, sweep them against interior walls, players,
   and monsters, then resolve the arena edge and wrapping. Explosive arrows
   burst on any contact.
10. Resolve sword arcs: deflect arrows, then pick and land hits.
11. Check round-end conditions.

Diagonal movement is normalized, so holding two directions is not faster than
one. Arrows use **swept collision** against each body's hitbox rather than
point tests, because an arrow covers more than twice a player's width
per tick and would otherwise tunnel straight through. In a crowd an arrow stops
at whichever body it reaches first along its step.

The tick does not decide anything for monsters. It takes a `MonsterInput` per
monster slot, produced outside the tick by a brain (section 7), and carries it
out. The three-argument `simulate_tick` runs the built-in scripted brains first,
for tests and training; the client calls `think_monsters` itself and passes the
inputs in, as a host would.

### Hitboxes

Every body has a **shape** rather than a radius. A shape is a convex core
swept by a radius: a circle is a point grown by its radius, a box is an
axis-aligned rectangle whose corners are rounded by the radius (zero for sharp
corners), and a capsule is a segment grown by its radius. Players set theirs
with `hitbox`, `player_radius`, `hitbox_half_width`, and `hitbox_half_height`;
monsters with the same four fields under their own names.

Treating every shape as core plus radius means each query reduces to closest
points between a point, a segment, and a box, plus two radii. That covers:

- **Contact between bodies**, which gives a normal and a depth. It separates
  overlapping bodies and pushes bodies out of walls, a wall being a box with no
  rounding.
- **Sweeps**, which give where a moving arrow first touches a body.
- **Sectors**, for whether a body overlaps a sword or claw arc. The test is
  exact for any convex shape: the body is in the sector if its nearest point is,
  or if it crosses one of the sector's edges. A long box whose center is outside
  a swing but whose end is in it gets hit.
- **Surface distance**, which explosions and pickups measure.
- **Extents along each axis**, which keep a body inside a solid edge and put
  its feet on a platform.

All of it is integer arithmetic. Products of two Q32.32 values are carried in
128-bit integers, which are exact, so the change cost determinism nothing.
Circles behave exactly as the old radius checks did, apart from the sector
test, which now also catches a body that only grazes the edge of an arc.

Shapes are fixed in the world: a box does not turn with its owner's aim.

### The level is state

The ruleset says how a level starts: the arena's size, which edges wrap,
gravity's direction and strengths, the walls, and the platforms. At reset that
is copied into `GameState::world`, and **the tick only ever reads the World**,
never the ruleset's copy. So anything in the match can change the level
mid-round, and a snapshot, a rollback, or a replay carries the change like any
other state.

What changes it today is a **world event**: an action on a schedule, listed in
a map's `[[events]]`.

```toml
[[events]]
at = 720                 # the tick it first fires on
every = 720              # optional: then this often
warn = 90                # optional: this many ticks of telegraph first
turn_gravity = 180       # exactly one action:
#   gravity = DEGREES                 point gravity along an angle
#   turn_gravity = DEGREES            turn it, e.g. 180 for a flip
#   player_gravity = SPEED            set the pull on players; 0 turns platforming into top-down
#   arrow_gravity = SPEED             set the pull on arrows
#   wrap_x = true | false | "toggle"  open or close the side edges
#   wrap_y = true | false | "toggle"  open or close the top and bottom
#   wall = ID or N, to = [x, y], half = [hx, hy]      move a wall, optionally resizing it
#   platform = ID or N, to = [x, y], half_length = L  move a platform
```

An event fires at the start of the tick whose number is `at`, and again every
`every` ticks, before anything moves, so the whole tick plays in the new
level. Several due on the same tick fire in the order listed. Each one emits a
`WorldChanged` effect. `apply_world_event` is the one function that carries
out an action, so a lever, a zone, or a destructible wall added later is a new
trigger for the same actions rather than new level code.

`warn` is the telegraph. For that many ticks before an event, the client counts
it down under the clock with an arrow to where gravity is about to point, and
outlines where a wall or ledge is about to land or which edges are about to
open; the observation carries the same warning (section 8). A level change
with no warning is a coin flip, and a telegraphed one is a read.

The World carries a `revision` that every change bumps, and **the state hash
only includes the World once it has changed**. Until then it is exactly the
ruleset's level, which the ruleset hash already covers, so every replay
recorded before the World existed still verifies. Editing the World directly,
rather than through `apply_world_event`, has to bump the revision too.

### Arena topology

Each axis independently either **wraps** or is a **solid wall**. The default is
a torus: `wrap_x = 1` connects left and right and `wrap_y = 1` top and bottom,
so a gap in the floor drops you in through the roof. Clearing `wrap_y` leaves
a floor and ceiling; clearing both gives a boxed arena.
Wrapping top to bottom works under gravity too: with nothing to land on, a body
falls out of the bottom and back in at the top, at most `terminal_speed`. A
world event can open or close either axis mid-round.

Wrapping is not a rendering trick; it changes what "distance" means. On a
wrapping axis there are two distances between any pair of points, and the
simulation always means the shorter one. **Every relative-position computation
goes through `shortest_delta`**, and subtracting two positions directly is a
bug: two players either side of the seam are touching, but their coordinates
are a full arena apart. The sword reaches across the seam, arrows fly through
it, collision separation resolves through it, monsters chase through it, and
the observation encoder reports offsets through it.

The renderer handles the seam by drawing the whole world again shifted by one
arena and clipping to the arena rectangle, so anything standing on the seam
appears on both sides without any shape needing a special case. The view
always shows the whole arena; only the final blow's brief slow-motion closes
in.

The PvP arenas wrap both ways; the campaign's maps close their edges unless a
mission is about wrapping, and the boxes gravity turns in (`quarter_box`,
`pinwheel`) stay closed. A wall that runs into a closed edge has no way out
past it there, so a body pushed into one leaves by the nearest face that keeps
it inside the arena; otherwise it would be clamped straight back in every
frame. The map checker follows a wrap because it runs the movement code, and
the scripted bot does too: with nothing to climb toward a target overhead and
gravity's axis wrapping, it goes down, off the open end of what it stands on
and through a gap in the floor, to come in through the roof. A wall top only
counts as a way up if one of its ends has open air beside it to rise past.

### Gravity

One shared direction, two independent strengths: `gravity_player` and
`gravity_arrow` both pull along `gravity_angle`, which defaults to straight
down. Only the component along gravity is capped by `terminal_speed`, so a cap
never throttles a dash or a flat arrow.

The default is `gravity_player = 32` and `gravity_arrow = 8`: the game is
played side-on, as a platformer, described next. Every shipped mode and map is
side-on. Setting player gravity to zero still gives the top-down game the
engine started as, which the mechanics tests use to read straight-line
trajectories off the page. Both strengths and the direction live in the World,
so a world event can turn gravity, flip it, or switch platforming on and off
mid-round. Steering, jumping, landing, dropping through ledges, and the bots
all work along whatever gravity currently is, not along y. Walking monsters fall under `gravity_player`;
flying ones ignore it.

### Movement

**Top-down** (`gravity_player = 0`): the stick steers both axes directly,
accelerating at `move_accel` toward the held direction and slowing at
`move_friction` when nothing is held. There is no ground, so there is nothing
to jump off: the jump button does nothing, and the client binds it to the dash
in these modes so the player keeps one button for the one movement tool they
have.

**Under player gravity**, steering only authors the axis across gravity; the
gravity axis belongs to physics, the jump, and the dash. `grounded` reports
contact with whatever gravity pulls toward: the arena edge, the top of a wall,
or a platform. Resting on a wall leaves the body exactly touching it, which the
contact test does not count as overlapping, so the top of a wall is found with
a probe a hair below the body.

- **The jump fires on the press, not while held.** `PlayerState` keeps last
  tick's buttons, so a press is the frame a button goes down, and holding
  through a landing never bounces you back up. A jump sets the upward speed to
  `jump_speed`.
- **Releasing early cuts it short.** Letting go while rising keeps only
  `jump_cut` of the upward speed, so how long the button is held decides how
  high the jump goes.
- **Coyote time.** For `coyote_time` frames after walking off a ledge, a jump
  still counts as a ground jump.
- **Input buffer.** A jump or dash pressed up to `input_buffer` frames before
  it becomes usable still happens when it does: just before landing, or just
  before a dash cooldown ends.
- **Air jumps.** `air_jumps` extra jumps are allowed before landing; landing
  refills them. The default is one, a double jump.
- **Heavier falling.** Gravity is multiplied by `fall_gravity_scale` on the
  way down, which keeps the arc from feeling floaty.
- **Air control.** Steering accelerates at `air_control` of its ground rate
  while airborne.
- **Hang at the top.** While jump is held and the speed along gravity is under
  `apex_speed`, gravity is scaled by `apex_gravity_scale`, so a full jump
  floats for a moment at its peak.
- **Fast-fall.** Holding down while falling scales gravity by
  `fast_fall_scale` and lifts the cap on falling to `fast_fall_speed`.
- **Walls.** `resolve_body` reports which side, across gravity, a wall or a
  solid edge touches the body on (`wall_side`), found with a probe a hair to
  each side as standing is. Falling while pushing into it caps the fall at
  `wall_slide_speed`; a jump pressed in the air against it launches up at
  `wall_jump_speed` and away at `wall_jump_push`, and steering is held off
  for `wall_jump_lockout` frames so pressing in does not cancel the push. A
  ground jump (or coyote time) comes first, then a wall jump, then an air
  jump. A wall jump gives back the air dashes as landing does
  (`wall_jump_dash`), so wall to wall a player can dash off every one.
  `wall_jump_speed = 0` turns wall jumps off.

**The dash** overrides steering for `dash_duration` frames at `dash_speed` in
the held direction, or along the aim with nothing held, and then locks out for
`dash_cooldown`. Under gravity it ignores gravity while it lasts, and a dash
started in the air spends one of `air_dashes`, which landing refills. When a
dash ends it keeps `dash_end_scale` of its speed, so it flows into running or a
jump instead of stopping dead. Jumping out of a dash ends it and keeps that
speed too. Its first `dash_invulnerable` frames (6 of the 8 by default) cannot
be hit by anything, so a well-timed dash goes through an arrow or a blow. An
arrow that touches a dash in its first `dash_catch` frames (6) is **caught**
instead, into the quiver, when there is room for it: any arrow that could hurt
the dasher, a monster's included, keeping a special arrow's kind. A full
quiver dashes through it untouched while the untouchable frames last. A
parry takes an arrow the same way (see Combat).

**The dash-jump.** A ground jump in the first `dash_jump_window` frames of a
dash (6) is a dash-jump: it keeps `dash_jump_carry` of the dash's speed (0.9,
against `dash_end_scale` for a jump any later), rises `dash_jump_lift` faster
than a plain jump, and holds steering off for what was left of the dash, so
the carried speed is not braked away at once. It emits `FxKind::DashJump`,
which the client draws as a lighter stomp. The other order works too: a dash
across (level or downward, not up) within `dash_jump_grace` frames of a
ground jump (3, counting the jump's own frame) turns the jump into the same
dash-jump, rising as fast as the jump still was plus `dash_jump_lift`, and
gives back the air dash it would have spent, so pressing both at once or the
jump a frame early still gets the boost. A dash up out of a jump is still the
lift below. Otherwise a dash started in the air never counts, and
`dash_jump_window = 0` turns both off. The observation tells a seat when a
jump would be one.

**The dash as a third jump.** A dash straight up out of a jump rises further
than the jump did: the dash itself, then the speed it keeps coasting up. It goes
any of eight ways, so the same press is a lift, a sideways escape, or a dive.
The map checker tries it, up and up-and-across at three points in a jump, and
the scripted bot spends it at the top of a jump to reach a ledge one jump will
not. Running starts and stops in about three frames (`move_accel` and
`move_friction` 160, against a top speed of 8.25).

**One-way platforms** are ledges, horizontal by default or `vertical`. A
horizontal one catches bodies while gravity runs mostly along y and a vertical
one while it runs along x; the rest of the time it is drawn dashed and catches
nothing, so a level for turning gravity lists both kinds. A body falling onto
the side gravity pulls it toward lands; anything rising, moving along the
ledge, or dropping through passes. "Down" plus jump on a platform drops
through it for `drop_through` frames instead of jumping, where down means
toward gravity. Arrows always pass through platforms. A landing is measured
through the seam, so a ledge right by a wrapping edge holds a body whose
center has wrapped to the other side.

### The bow

The frame the button goes high looses an arrow at `arrow_speed` for
`arrow_damage`, and the bow then waits `bow_cooldown` frames (12) before the
next, so shots are quick but a quiver cannot be emptied in a blink. Holding
the button fires once. There is no shot mid-swing, and an empty quiver fires
nothing.

### Arrows to pick up

A quiver starts full (`bow_max_ammo`, three) and does not refill by itself
(`bow_regen = 0`; a mode can turn it back on). A player's arrow outlasts its
flight, and an `Arrow` says where it is in its life with its `state`:

- **Flying**, as above.
- **Stuck**, in the wall or solid edge it met with no bounce left, its head a
  quarter unit in, still pointing the way it flew.
- **Loose**, dropped where a body it hit stood, out of a fallen player's
  quiver (fanned up and out, special arrows first), or out of the air when its
  flight time runs out. A loose arrow falls with the pull on bodies, lands on
  walls and ledges, and slides to a stop.

Stuck and loose arrows are **resting**: they hurt nobody, a swing does not
touch them, the observation reports them as unable to hurt and closing on
nothing, and walking through one with room in the quiver picks it up (the
nearest body, an exact tie to the lower seat, measured like a pickup). A
special arrow picked up adds a charge of its kind when the quiver holds none
or the same kind. A full quiver leaves it lying. Explosive arrows are spent
in their burst and monsters' arrows still break. Arrows pass through ledges in
flight, as before. Resting arrows stay until the round ends, or until the pool
of 128 is full, when the next shot takes the one the allocation cursor reaches
first.

**A refilling quiver** (`bow_regen` above 0, as in the campaign, horde, and
co-op stages) keeps nothing on the floor: its arrows break wherever they would
have stuck or dropped, a fallen player spills nothing, and a quiver chest tops
the quiver up instead of throwing three arrows out. Its arrows in the air still
count against it (`arrows_held`), so the quiver refills only while it and they
are short of `bow_max_ammo`, a catch or a pickup needs room on the same count,
and a player never has more than three arrows at once.

### Arrows meeting

Two arrows from different shooters that meet in the air knock each other
down, as in TowerFall: each falls loose, knocked back a little and up, for
anyone to pick up, and a bomb arrow bursts where it is met (`arrow_clash`,
on by default). A shooter's own arrows never meet, so a volley leaves
together. The test sweeps each pair over the whole tick, from where both
started to where both ended, since two arrows closing at a unit a frame
would otherwise pass through each other. Between bots it is common, as
they loose along the same line at once: in 300 duels at 0.85, kills by
arrow fell from 214 to 157 and by sword rose from 89 to 146.

Two swings on the same frame both land, whichever seat is resolved first,
and a respawn torn between two spots as far from every foe goes to the one
nearer the seat's own spawn, so a mirrored match respawns mirrored.

### Shields

A shield takes one hit, whatever it is (an arrow, a swing, a burst, a stomp,
a monster's blow), then pops: the hit does nothing, and its bearer cannot be
hit for `shield_invulnerable` frames (45). A player starts each life with
`start_shield` of them (0 by default; the shields variant gives everyone
one), and one chest pair in four holds a shield, opened only by someone
holding none. The client draws a bubble with a glint around the bearer, a flickering
ghost of it after it pops, a bubble pip in the HUD, and a burst, a flash, and
a pop when it breaks.

### The quest

The campaign plays as TowerFall's Quest. Monsters come through **portals**: a
monster placed by a wave or a summon spends `portal_time` frames (40) coming
out, in which it neither moves, hurts, nor can be hit, and the client draws a
swirl that opens and closes with the monster fading in through it. One hit
ends a player; a fallen partner is back when the stage is cleared
(`stage_revive`), and everyone down starts the mission again at once
(`stage_retry = "mission"`). A quest quiver refills slowly, an arrow every
four seconds, and its spent arrows break rather than lie about. The fifteen arenas are drawn as
tiles in the four themes and wrap every way, their side borders open wherever
they are one cell thick, so a seam is a way through at any height.

### Rivals

As in TowerFall's quest, some missions end with a **rival**: a skilled archer
on the monsters' side who plays the whole kit as a player does, arrows to
pick up, catches, dashes, stomps, and a sword. A rival is a player seat, the
last of the match, so it records, replays, and goes online like any other
seat, and the built-in bot plays it at `rival_skill`; the client gives no
person that seat, and the lobby seats guests only in the party's.

- `rival_count` of the last seats are rivals in a PvM ruleset. The party is
  everyone else (`GameConfig::party_size`), and that is what scales the
  waves, what the monsters hunt, what stage clears revive, and whose fall
  loses the mission. A rival is on the monsters' team, so neither side's
  attacks hurt their own and the rival opens no chests.
- A rival is out of the match until its stage (`rival_stage`, from 1, or
  the last when 0) begins; `rival_delay` frames later (two seconds) it comes
  in at the monster entrance farthest from the party, untouchable for a
  second and behind `rival_shields` shields, with a quiver of
  `rival_arrows` (normal, ricochet, or explosive) and wings if
  `rival_wings`. The client announces it,
  draws it in a shadowy violet of its own, and labels its seat "rival".
- Its stage is not cleared while it stands or is on its way. Down, it stays
  down; a retry brings it back with its stage.

Missions 5, 10, and 14 end with one, at skill 0.45, 0.6, and 0.75, none
shielded: the crypt-keeper's archer throws bomb arrows, the frost archer's
arrows come off the walls, and the warlord's champion flies. Started on its stage, two party bots at 0.9 win 7, 5, and 3 times
in 12; a shield made a rival a wall for bots (0 to 2 in 12) and a 0.9 rival
won every time, so neither ships. A trained duel policy makes a weaker rival
than the scripted bot (it never saw monsters, or allies), but one trained
for lobbies holds its own: a mission in `config/campaign.toml` can name who
plays its rival (`rival = "ladder:Hero"`), and a trained tier plays it with
its lobby policy. Mission 14's champion is a policy trained as a rival
(`bots/rivals/champion.kmlp`, the `rival` recipe: 40M steps from the
lobby policy, the learner in the rival's seat beside monsters against a
scripted party, over the `rival` suite's campaign maps). Started on their rival's stage, a party
of two 0.9 bots beat it 2, 2, and 3 times in 12 on missions 5, 10, and 14,
where Legend's lobby policy lost 4, 4, and 3. Missions 5 and 10 keep the
built-in bot, gentler as early bosses should be. The
balance runner and the campaign test always play the built-in bot.

### Stomping

A player coming down on a head, under gravity, with their feet on its top
(mostly above it, touching, and over it rather than off to one side), kills
it outright whatever its health, credited to them, and bounces up at
`stomp_bounce`. The bounce counts as a jump, so letting go of jump cuts it
short and holding it goes high. A stomp ends any dash it came out of (keeping
`dash_end_scale` of its speed, as a dash does) and, with `stomp_dash`, gives
the dash back: the air dashes and no cooldown left to wait out, so a dash into
a head can be followed by another at once.

**Jumping off a head.** Within `stomp_jump_window` frames of a stomp, either
side of it, a jump press goes off the head at `stomp_jump_speed`: higher than
the bounce and a ground jump, and without spending the air jump. After the
stomp it is coyote time for heads (`stomp_timer`). Before it, a press made
while the feet will reach a head within the window at the speed they are
closing does not spend the air jump, which would rise away from the head; it
waits in the input buffer and goes off the head on contact. The Jump effect's
detail 4 marks one. `stomp_jump_speed = 0` leaves a stomp only its bounce.

**A head-on clash.** Coming down on anyone dashing, the whole dash and not
only its untouchable frames, or on a monster in the active frames of a lunge
(the wolf's pounce, the warlord's charge), kills neither: the two are thrown
apart. The stomper bounces as off a head, dash back and jump-off window
included, and the other is knocked out of its dash or lunge (the lunge into
its recovery) and down along gravity at 8 units a second. A lunging
monster's strike passes over a player whose feet are on its head or a frame
from it, so the landing is read before the blow. It emits
`FxKind::HeadClash`, sparks and a ring where the two met.

A teammate, or anyone untouchable for another reason (after a shield pops,
or on a respawn), is only stood on, and `stomp_bounce = 0` turns stomping
off. A monster kind's `stomp` says what landing on it does: `kill` (the
default) or `bounce`, which throws the stomper off and leaves it unharmed;
the brute and the totem bounce. It runs as phase 5 starts, before bodies
are separated, so a landing is read before it is pushed apart.

### Combat

**One hit kills.** `max_hp` defaults to 1, and every source of damage deals at
least 1: any arrow, the sword, a burst short of its very edge, a
monster's blow, or touching a monster with `contact_damage`. Health stays in
the rules: a mode that raises `max_hp` plays with damage counting down from
it, which is how co-op stages and horde still play. The client drops the health bar, the number in the HUD,
and the damage numbers for a player under one-hit rules; the hit pause on a
death is the beat a kill freezes for.

The sword has fighting-game frame data: startup, active, and recovery, plus a
cooldown. The swing direction latches when the swing starts, so committing to a
swing means committing to a direction. A swing hits each body at most once and
stops after `sword_max_targets` of them; the default of one keeps a duel
honest, and raising it lets a swing cleave through a crowd of monsters. **A
parry is resolved independently of a hit**, so clearing a volley and connecting
on the same swing are both possible.

**Every blade picks its targets before any damage lands.** Two players who
connect on the same frame trade blows, and a mutual kill is a draw. An earlier
version applied each swing in seat order, so in any simultaneous trade the lower
seat killed first and the other swing never landed. Between two identical
sword-only bots, the one in the first seat won every game because of it.

A parry **takes the arrow**. Knocked out of the air, it goes into the
parrier's quiver, a special arrow keeping its kind, as a dash catches one,
while the quiver has room for it (`arrows_held` short of `bow_max_ammo`). The
Parry effect's detail is 1 for one taken. With a full quiver, or no bow, or
`parry_catch = false`, the parry **deflects** it instead: the arrow leaves
along the committed swing direction, speeds up by the parrier's
`parry_deflect_scale`, and changes hands, so it can kill the player who fired
it, and the kill is credited to whoever sent it back. Damage carries over
from the original shot, so a monster's weak arrow stays weak when it is
returned. Only an arrow that could hurt you can be parried, so a teammate's
shot is left alone. A monster's arrow can be parried like any other.

`arrow_bounces` lets an arrow survive contact with a solid wall, reflecting the
normal component and keeping `arrow_bounce_scale` of its speed. It defaults to
zero; raising it turns every plain arrow in the match into a ricochet.

### Interior walls

Walls are axis-aligned boxes, listed by the map or merged from its tiles. The
compiled-in level, used when a ruleset names no map, is the pillars arena.

Left-right symmetry is what keeps a duel fair under the observation mirror
(section 8), and it is also what keeps mirrored pickup pairs fair. A
map claims its symmetries, and `test_maps` holds every shipped map to them.

Players and monsters are pushed out of walls along the shortest way after
movement, losing only the velocity component into the wall, so they slide
along a wall rather than stick to it. Standing on top of a box counts as
grounded under player gravity.

Arrows sweep against every box with a fixed-point slab test before the body
sweep runs, and the body sweep is cut short at the wall, so **a wall shields
whoever stands behind it** even from an arrow fast enough to cross both in one
tick. An arrow that can bounce reflects off the face it struck and is placed
just outside that face, so the next tick's sweep does not find the same contact
again. Every wall test goes through `shortest_delta`, so a box near the seam
blocks from both sides.

### Special arrows

An arrow has a kind. Plain arrows are what the quiver regenerates; the other
two come from chests, as a stock of `pickup_charges` special arrows that each
release spends before falling back to plain ones. A special arrow still costs
regular ammo.

- **Ricochet** arrows survive `ricochet_bounces` walls, interior or edge,
  regardless of `arrow_bounces`.
- **Explosive** arrows never bounce. They burst on contact with a body, a
  wall, or when their lifetime runs out, dealing `explosion_damage` falling off
  linearly to zero at `explosion_radius`. Distance is measured to the edge of
  each body, so a direct hit takes the full burst. The burst ignores draw
  strength. It hurts its owner too, scaled by `explosion_self_scale`, and
  hurting yourself is counted as damage taken, never dealt, so it cannot be
  farmed for reward. Teammates are spared unless friendly fire is on.

### Treasure chests

What used to be bare pickups are **treasure chests**, as in TowerFall. They
always arrive as **a pair mirrored left to right**, both holding the same
thing, so on a level mirrored as side-on levels are, whatever one side can
reach the other can reach equally. A pair arrives `pickup_interval` ticks
after the field last emptied, placed from the state RNG clear of walls, of
every player, and of the middle, where the two halves would overlap. Each
falls with the pull on bodies onto whatever is below it, ledges included, and
waits `pickup_lifetime` ticks (15 seconds) to be opened.

A touch opens a chest. What it holds is hidden until then, from players,
from the observation, and from the scripted bot, which goes for any chest it
could open:

| Holds | Share | On opening |
|---|---|---|
| Arrows | 3 in 10 | Three plain arrows spill out, fanned up, to be picked up by whoever gets to them |
| A shield | 2 in 10 | The opener's, if they hold none; someone already shielded cannot open it |
| Wings | 1 in 10 | For the rest of the life every jump in the air is a beat of them, at `wing_flap`, never cut short; someone with wings cannot open another pair |
| Special arrows | 4 in 10 | `pickup_charges` ricochet or explosive arrows, replacing whatever special arrows were held |

A player without a bow cannot open a chest of arrows or special arrows. When
two players reach the same chest on the same tick the nearer one opens it, and
an exact tie goes to the lower seat. The client draws a closed chest that
rocks while it falls, glints now and then, blinks for its last two seconds,
and opens in a spray of light the colour of what it held, with the name of it
called out. `can_open` in `simulation.hpp` is the one rule for who may.

Setting `pickup_interval = 0` removes chests from the game.

### Matches, rollback, and netplay

A `GameState` is one round. A **`Match`** (`match.hpp`) wraps it with
everything around the round: the countdown before it, the pause after it, the
score by team, and the best-of rule that ends the match. All of it advances in
ticks and none of it reads a clock, so a whole match is a deterministic
function of its inputs and is snapshotted with a `memcpy` like a round. Each
round's seed comes from the match seed, so every peer agrees on when each
round starts as well as on the fight. Round N's seed is the Nth output of
splitmix64 started from the match seed (`match_round_seed`), rather than the
match seed plus N, which xorshift would turn into first draws that agree between
neighbouring rounds far more often than chance; replays keep each round's seed,
so they play the same whichever way it was made.

The beats are short, as TowerFall's are: a round ends on the tick it is
decided, a second's pause follows (the final blow's slow-motion plays inside
it), and the next round counts in over a second, with no key. In PvM,
`stage_retry` says what happens when every player falls: `none` ends the run,
`stage` starts the stage they fell on again with everyone back, and `mission`
starts the whole run again. A retry is a new round with half the usual pause,
back in play inside two seconds; the match counts `retries`, and each replay
round records the stage it started on (replay format 4 on; 2 and 3 still load).
The campaign's missions retry the stage.

A **`RollbackSession`** (`rollback.hpp`) plays a match before every input has
arrived. It keeps every seat's inputs by frame, a ring of snapshots, and the
inputs each simulated frame was actually given. A seat whose input for a frame
has not arrived is predicted to keep doing what it was last known to be doing.
When the real input arrives and differs, the session restores the snapshot
from the first wrong frame and simulates forward again, so every peer ends on
the same state for every **confirmed** frame, one whose inputs are all known,
however late they came:

- **Local inputs are delayed** by `input_delay` frames (2 online, 0 locally)
  before they are used, which gives remote inputs that long to arrive before
  anyone has to guess them. All peers use the same delay, so the first frames
  are neutral for everyone.
- **Prediction is capped** at `max_prediction` frames (8) past the last
  confirmed frame. Past that a peer stalls until it hears more, rather than
  running away from a peer that has gone quiet.
- **Rounds only change on confirmed frames.** The pause after a round is
  always longer than the prediction cap, so a host's per-round state, such as
  a bot's memory, is never reset on a frame that is later undone.
- **Bots belong to one peer.** A scripted bot keeps memory outside the game
  state, so it is not recomputed during a rollback; its owner runs it once per
  frame on its own view of the match and sends its inputs like a player's.
  Monster brains are a pure function of the state and are recomputed freely.

The client plays every match through a `RollbackSession`, all seats local,
which never predicts: local play and online play take one path.

A **`NetSession`** (`netplay.hpp`) connects a rollback session to other peers
through a `Transport`: unreliable, unordered datagrams between numbered peers,
which UDP, Steam's networking, or anything else can provide. Peers form a mesh:

- **A hello comes first**, with the protocol version, the ruleset hash, the
  seed, the match rules, the input delay, and the seats the sender plays. A
  peer whose setup differs is refused with what differs, since the two could
  never agree, and no input moves until every peer has been heard.
- **Inputs are repeated until acknowledged.** Each input datagram carries
  every input of the sender's seats the receiver has not yet acknowledged, up
  to 64 frames, and acknowledges what the sender has received in turn, so a
  lost datagram costs only the time until the next.
- **Confirmed frames are hashed** every 30 frames and the hashes traded. A
  mismatch is a desync, a determinism bug or a tampered client, and is
  reported on the first frame it can be seen.
- **Clocks are kept in step.** Every input datagram also carries the sender's
  frame, a timestamp, and the last timestamp it heard, which gives each peer
  the round trip to every other and how many frames it runs ahead of them. A
  peer more than a frame ahead of the slowest skips a frame, at most one in
  eight (`should_wait`), so the two drift back together instead of the fast
  one predicting to its cap and stalling. With a 50 ms clock offset over 60 ms
  each way, the test predicts 1.6 frames on average with it and 8 without,
  and stalls 3 times instead of 40.

A **lobby** (`lobby.hpp`) gets everyone into the same `NetSession`, match
after match. Its datagrams start with their own magic so one socket carries
both:

- **A guest joins** the host with its name, protocol, game version, and build
  fingerprint, and is given a member index, which is never reused. The
  fingerprint (`build_fingerprint()`: `kSimVersion`, now 3, bumped by hand
  whenever the same inputs would play differently; the core's fixed sizes,
  and every config field's name and kind) is what decides: two builds that
  would play differently refuse each other at the door ("The host runs Keyumi
  X; you run Y") instead of falling out of step mid-match. A full lobby
  (eight) is refused with the reason. The host cleans each name to 20
  printable characters. Someone joining during a match plays from the next
  one, and a guest still joining holds the start until it has the rules.
- **The roster** is the lobby's state, repeated every quarter second and
  whenever it changes: the members, their seats, and who is ready; the
  ruleset's version, hash, size, and title; whether a match is on and its
  number; and a notice, such as who left or how the last match ended.
- **The ruleset is fetched** in 1000-byte chunks of the version the roster
  names, requested again until they arrive, and checked against the hash
  before the guest says it is ready with that version. A ruleset over 1 MB is
  refused rather than fetched, and the guest reads it as untrusted: it may not
  name files to include, a map, or a base map, so a host can never make a
  guest's machine read its own files. Guests play the host's
  rules, whatever their own files say. When the host picks another mode, the
  version goes up and everyone fetches again.
- **Seats** go to members in join order, as many as the ruleset has; anyone
  past that sits out, and the host cannot start until the mode seats everyone.
  The host's bots play the seats nobody took.
- **A start** carries the match's number, the ruleset version, its seed, and
  every member's seats and address, so each builds the same mesh of peers. It
  is repeated until every guest in the match acknowledges it. Each match has
  its own seed, and each `NetSession` is told its match's number and ignores
  datagrams from any other, so a straggler from the last match cannot reach
  the next.
- **A match ends** when the host says so: everyone is sent back to the lobby,
  or straight into a rematch. A guest whose session fails, a desync say,
  tells the host, which ends the match for everyone with the reason. Leaving
  says so: a guest that leaves sends a goodbye (three times, in case one is
  lost) and the host drops it at once, and a host that closes its lobby tells
  every guest. A guest that goes quiet for 8 s is dropped, and a match it was
  in ends. Inside a match, a peer whose inputs have not arrived for 8 s, or
  never have, a link between two guests that a firewall blocks say, ends the
  match with who could not reach whom, rather than leaving everyone waiting.
- **On a LAN**, a searching guest broadcasts a probe and every host answers
  with a beacon: its name, the mode, members, open seats, and whether a match
  is on. A host answers any one sender at most four times a second.
- **Strangers** are kept apart from peers: the UDP transport remembers at most
  64 unknown senders at a time, recycling the longest quiet, and a sender
  becomes a peer only when the lobby or a session accepts it, so a scan or a
  flood cannot grow its tables. Inputs from peers are clamped to what a
  controller can give, and a start names members only by numeric address.

A campaign is the same lobby driven by a script rather than the host's
choices: set the next mission's ruleset, start, read the result, repeat.

`UdpTransport` (`net/`) is the real transport: IPv4, non-blocking, a new
sender becoming a new peer, and a broadcast for the probe. It reports a
refusal to send rather than failing quietly, since some sandboxes refuse every
datagram. `test_udp` plays a lobby and a match over real loopback sockets and
skips, saying why, where sending is not allowed.

`LoopbackNetwork` is a network inside one process, with latency, jitter, loss,
and duplication, driven by its own clock so a test runs as fast as the machine
allows and a seed gives the same network every time. The netplay and lobby
tests play peers across it with hundreds of rollbacks and require every
confirmed frame to hash the same everywhere and match a replay of the
confirmed inputs. `keyumi_client --netsim MS[:LOSS]` plays seat 1 on one side
of such a network and every other seat on the far side, to feel a
connection's lag without a second machine.

Online, each machine plays its first seat with its own controls and the host
plays the open seats with bots; pausing, frame stepping, restarting, and
reloading the ruleset are off. Every match, online or not, is recorded from its
confirmed frames, so a replay never holds a guess.

What is not here yet: Steam's transport and matchmaking, NAT traversal,
choosing seats or teams in the lobby, spectators, and reconnection.

---

## 6. Players and teams

`kMaxPlayers` is 8, a capacity. `player_count` says how many seats are in the
match; seats past it are absent and nothing iterates them. Spawns come from
`spawn` lines when a mode lists them, and otherwise are spread evenly around a
circle of diameter `spawn_separation`, starting from the left, all facing the
center. For two players that puts them either side of the middle facing each
other.

Every player has a **team**. `team = -1`, the default, puts each player on a
team of their own, so the default is a free-for-all and a duel is a
two-player free-for-all. A mode sets teams with `[player.N]` tables. PvM puts
every player on team 0 regardless.

**Everything that can deal or take damage has a combatant id**: players are
their seat, and monster slot *i* is `8 + i`. Arrows record their owner as a
combatant id, and a swing remembers what it has hit as a 64-bit mask over them.
`can_hurt(attacker, victim)` is the one rule for who can hurt whom: never
yourself directly, always an opposing team, and a teammate only when
`friendly_fire` is on. Monsters never hurt each other. Damage to a teammate
counts as damage taken but never as damage dealt.

`GameState::winner` is a **team**: the last team standing wins, and a timeout
goes to the team with the most health left between its players. A draw is -1.
A match with only one team in it is practice and only ends on the clock. In a
free-for-all a team is a seat, so a duel reports its winner exactly as it
always did.

---

## 7. PvM

`mode = pvm` turns the match into players against monsters.

A monster is **a body plus a brain**. The body is data: the kind's hitbox,
locomotion, and abilities, which the simulation plays out. The brain decides
what the body does each frame. Brains run outside the simulation, on whoever
hosts the match, and hand over a `MonsterInput`, the monster counterpart of
`PlayerInput`. A trained policy can therefore drive a monster kind as easily as
a scripted behavior, and the simulation never knows which.

```mermaid
flowchart LR
    Brain["Brain: scripted preset or host override"] -->|MonsterInput| Tick["simulate_tick"]
    Kind["Kind data: hitbox, locomotion, abilities"] --> Tick
    Tick -->|"state, memory"| Brain
```

### Bodies

`GameState` holds a fixed pool of 32 monsters. Each has a kind, a position and
velocity, health, the ability slot in use with its phase and timer, a cooldown
per ability slot, a facing, a stun timer, and eight integers of **brain memory**.

**Locomotion** is one of four styles:

- `walk` runs, falls under player gravity, hops when told to, and drops
  through the ledge it stands on when told to.
- `hover` flies freely, ignoring gravity.
- `hop` moves only in bounds, resting `hop_interval` frames between them.
- `still` never moves, and cannot be shoved.

**Abilities** are named sections a kind lists in up to four slots. Each has a
type, a range band it is used in (measured surface to surface), and frame data:
a telegraphed windup, active frames, recovery, and a cooldown. The five types
are:

- `melee`: an arc in front of the body that hits each player once.
- `projectile`: a volley of `count` arrows fanned `spread` apart, which can be
  parried like any arrow.
- `lunge`: a dash that hits whatever it runs into. `lunge = "straight"`
  drives dead along the facing, through gravity; `"ground"` runs along the
  floor the way the facing leans and falls off ledges, which is the
  Warlord's charge; `"leap"` launches along the facing and then arcs under
  gravity, ending where it lands, which is the wolf's pounce. A lunge that
  runs into a wall stops dead, dazed for its `wall_stun` frames, and one
  landed on from above throws its stomper off and ends (a head-on clash,
  section 5).
- `slam`: a burst all around the body.
- `summon`: calls in `count` allies of another kind, up to `summon_cap` alive.

The facing latches when the windup starts, so a player who reads the tell can
step out of the way. `track = 1` keeps it turning toward the target through the
windup, for abilities that should be harder to sidestep. A kind with a
`turn_time` turns round in that many frames rather than at once, and starts an
ability only once it faces within an eighth of a turn of where it means to
strike. While winding up or striking, a monster plants its feet (and does not
jump); while recovering it moves at half speed. A kind can also deal
`contact_damage` to anyone touching it, at most once a second. A monster comes
out of its portal facing the nearest player.

**Hit reactions.** A hit a monster lives through emits `MonsterHurt`. With
`stagger`, it cuts off any windup or strike (that ability comes back in half its
cooldown) and stuns the monster for that many frames, in which it neither
moves, turns, nor starts anything; `armor = "startup"` makes a windup
unstoppable, so only a hit before or after one staggers. `knockback` throws it
along the blow (an arrow's flight, a swing's aim, or away from the attacker),
off its feet a little under gravity. The brute staggers and is armored through
its windups; the Warlord only gives ground, and is stopped only by a wall it
charges into.

Monsters collide with walls, platforms, players, and each other by their
hitboxes, and take damage from arrows, explosions, and swords like players do.

### Brains

`think_monsters` fills one `MonsterInput` per active monster. It uses a
host-supplied `IMonsterBrain` for any kind that has one, and the built-in
scripted brain otherwise. A `MonsterInput` carries where to go (a direction
scaled up to one), where to face, which ability slot to start, whether to hop,
and the brain's memory. The simulation copies that memory back into the
monster, so whatever a brain needs to remember (its committed target, which way
it is circling, a timer) lives in the game state and rolls back with it.

The scripted brain is **utility scoring plus steering**, tuned by a preset
rather than written per monster:

- **Targeting.** It picks the nearest player it can sense (`aggro_range`),
  holds that target for 45 frames so a pack does not dither, and by preset
  prefers whoever hurt it last or the weakest target.
- **Ability choice.** Each ready ability is scored by whether the target is in
  its range band, with a clear line for anything that shoots or charges (and,
  for a charge along the floor, the target on its level); summons come first
  while there is room. The best one starts. Projectiles are aimed with lead and
  drop compensation, and so are leaps, under player gravity.
- **Movement.** It blends weighted urges:
  - close to, or open up to, the preferred range (from `preferred_range` or the
    abilities' bands);
  - circle the target, changing direction now and then;
  - fan out around the target (each pack member takes its own angle);
  - keep allies between itself and the target;
  - spread from packmates;
  - sidestep incoming arrows;
  - back off while its attacks cool down;
  - flee below `flee_health`;
  - turn early rather than grind along a wall.
- **On foot.** Under gravity a walker or hopper only moves along the floor, so
  circling there is pacing: it circles at a third of its preset's strength,
  changes direction every two to four seconds rather than every one or two,
  turns round when a wall is ahead, and stands its ground rather than step
  back and forth for a small urge. It keeps facing the way it does until the
  target is clearly on its other side, so a jump overhead does not spin it.
  A wall ahead is hopped when a jump clears it, and otherwise walked away
  from, the other way round, for a second and a half.
- **Climbing.** A target more than 1.5 above a walker sends it up by way of
  the level: it picks the ledge (or wall top) its jump reaches that is nearest
  the target's height, walks under it (or beside a wall, to jump onto it),
  and jumps, drifting over its top. It keeps its choice for a second unless
  the ledge has gone out of reach. A target below sends it down through the
  ledge underfoot. With nothing in reach, it drops if it can and otherwise
  walks on, so a level it cannot climb sends it round rather than freezing
  it under the target.

Six presets set the weights:

| Preset | Plays like |
| :--- | :--- |
| `brute` | walks straight in, holds a grudge |
| `skirmisher` | circles, dodges, darts in, backs off while reloading, goes for the weakest |
| `swarm` | surrounds the target with its packmates |
| `sniper` | holds long range with a clear line, circling to find one |
| `turret` | stays put and fires at whatever is in range |
| `support` | hangs back behind its allies |

Twenty monster kinds need these presets and no code of their own. The scripted
brain is a **pure function of the state**: its randomness is derived from the
state, not drawn from it, so running it twice, during a rollback or on another
peer, gives the same answer, and a test checks that it changes nothing.

### The stage director

A stage is a sequence of **waves**, each a set of spawns. Wave 0 starts
with the stage. Each later wave starts when its trigger fires, and never before
the wave ahead of it:

- `"start"`: immediately.
- `"after"`, with `ticks`: that many frames into the stage.
- `"cleared"`: once everything from earlier waves, summons included, is dead.
- `"remaining"`, with `alive`: once that many or fewer are left.

A spawn brings in `count` monsters of a kind, plus `per_player` more for
each player past the first. The first arrives `delay` frames after its wave
starts and the rest `interval` frames apart. They come in at spawn points in a
named group (`at = "east"`) when asked, or any spawn point otherwise, chosen by the
state RNG and jittered so a wave does not arrive stacked. With no spawn points
listed at all, they come in at random clear spots away from the players.
Spawning waits while the stage's `max_alive` cap is reached or the monster pool
is full.

A stage is cleared when every wave has started, every line has spawned, and
nothing is left alive. Then the living heal `stage_heal`, fallen players come
back at half health if `stage_revive` is on, and the next stage starts after
`stage_intermission` frames. Clearing every stage wins for the players. Losing
every player, or the round clock running out when `round_time` is set, wins for
the monsters.

Monsters, their memory, and stage progress are part of `GameState::hash()`, so
a PvM match replays and rolls back exactly like a duel.

Measured with `build/keyumi_balance --games 20 coop_stages horde`, two scripted
bots at skill 0.85 under one-hit rules: they clear `coop_stages` one time in
ten, reaching 1.4 of its 3 stages on average, and last about 20 seconds of
Survival (`horde`), falling to its archers in the third and fourth waves.
Bots dodge far worse than people; the campaign's numbers are with the quest,
above. Before the abilities and brains, the bots walked through `coop_stages`
at full health, because monsters arrived one at a time, died to one hit, and
telegraphed attacks the bots always stepped out of.

**How monsters fight, measured.** `keyumi_balance --monster-stats` (and
`keyumi_replay --monster-stats` over replays) adds, per kind, the seconds a
minute it spent stuck (two seconds without coming nearer anyone or moving,
out of reach and not attacking), how often a minute it turned round, the share
of its strikes and shots that landed, how long a kill took, and the players it
felled. The polish above was measured with it, 40 games of each mode: the
turning came down from 18 to 4 a minute in Survival and by a third to a half in
the campaign, where most of it was each monster turning once to face its first
target; stuck time stayed near zero once walkers stopped turning aside into
the floor and freezing under a target they could not reach, except in The Pit,
whose ledges are higher than a grunt's jump. Win rates stayed within the
noise of the baseline once the imp's firebolt wound up 28 frames instead of
24 (Crypt of Imps had gone from 60% to 32% for the bots).

---

## 8. Observations and actions

This is the contract between C++ and Python. Both sides read the constants from
`observation.hpp`; nothing is duplicated in Python.

### The mirror

Every seat observes the world from its own point of view, and a seat whose view
is **mirrored sees the world reflected left to right** and has its actions
reflected back. By default a seat is mirrored when its spawn is right of
center; `mirror_observation` forces it either way. In a duel this means the
seat spawning on the right believes it spawned on the left, so **one network
plays both sides**. A reflection is exact integer negation of x, and the angle
reflection *a → 180° − a* is exact in binary radians, so the mirror introduces
no rounding.

An earlier version rotated the second seat's world 180 degrees. That assumed
exactly two players, and under player gravity it showed that seat a world
where gravity pulled up. A reflection keeps down pointing down for every seat.

### Observation

The blocks below add up to `kObservationSize` (`OBSERVATION_SIZE` in Python).

| Block | Count | Contents |
| :--- | ---: | :--- |
| Self | 33 | Position, velocity, aim, HP, ammo, bow timer, whether a jump now would be a dash-jump, sword phase (one-hot) and timers, dash timers, committed swing direction, alive, grounded, held special arrow, loadout (sword, bow, dash, jump), air jumps and air dashes left, coyote window, on a platform |
| Other players | 7 × 31 | Nearest first, the living before the fallen: occupancy, ally or enemy, relative offset and distance, bearing relative to our aim, their velocity and aim, how close their aim is to us, HP, ammo, bow ready to fire, sword phase and timer, dash timer, alive, grounded, held special arrow, loadout |
| Monsters | 6 × 14 | Nearest first: occupancy, relative offset, distance, velocity, HP, ability phase (one-hot windup, active, recovery) and timer, whether it has a projectile ability, bounding radius, whether it hovers |
| Arrows | 8 × 14 | Nearest first: occupancy, relative offset, distance, direction, closing rate, ours, able to hurt us, speed as a fraction of `arrow_speed`, bounces left, kind (one-hot) |
| Chests | 2 × 7 | Nearest first: occupancy, relative offset, distance, still falling, about to vanish, lifetime left |
| Wall rays | 16 | Distance to the nearest wall, solid edge, or platform along 16 directions in the seat's own frame, as a fraction of 12 units |
| World | 9 | Gravity's direction in the seat's frame, player and arrow gravity as a fraction of 40, which edges wrap, how close the next telegraphed world change is (0 until its warning starts, rising to 1 as it lands), and where gravity will point after it if it turns |
| Global | 8 | Round clock remaining, pickup spawn delay remaining, PvM, stage progress, monsters on the field, intermission remaining, fraction of enemies standing, fraction of allies standing |

The wall rays put level geometry into the observation, so a policy can be
trained across levels rather than memorizing one, and the World block does the
same for gravity and topology, which can change under it mid-round. The warning
is the one a human sees on screen, no earlier.

`ray_distance` defines each sensor exactly, in fixed point. The encoder
computes all sixteen at once in floats instead: walls out of range are
skipped and each remaining wall meets every ray in one vectorized loop, where
the fixed-point version made four 64-bit divisions per ray and wall. Sensing
had been most of an observation's cost. A test holds the fast sensors to
`ray_distance` over hundreds of random levels, mirrored and not, to within
2e-5 of the sensor range. Lengths in the observation likewise use a float
square root rather than the simulation's bit-by-bit one. None of this touches
the simulation: observations are output, and the tick never reads them.

The size is pinned in `test_observation.cpp`. **Changing it invalidates every
saved policy**, which the `.kmlp` loader then refuses to load.

Four conventions matter here:

- **Directions are written as (cos, sin) pairs, never as raw angles**, so the
  network never has to learn that 0 and 65535 are adjacent.
- **Everything is sorted nearest first**, so slot order carries meaning instead
  of exposing whichever pool index happened to be free.
- **All offsets are wrapped**, so an opponent just across the seam reads as
  near rather than as an arena away.
- **Allegiance is relative.** Other players are allies or enemies, and arrows
  are ours, harmless, or able to hurt us, so the same network can sit on any
  team.

Whether the opponent's bow is ready is deliberately visible, as it is to a
human who saw the last shot. So is a monster's windup, and so is what each
player is carrying.

Everything is normalized against the relevant config value, which keeps the
whole vector in roughly [-1, 1] without running normalization. That matters
for deployment: there are no running statistics that have to travel alongside
the weights.

### Action: MultiDiscrete [9, 64, 2, 2, 2, 2]

| Component | Size | Meaning |
| :--- | ---: | :--- |
| Move | 9 | Eight compass directions plus neutral |
| Aim | 64 | Aim direction, quantized |
| Swing | 2 | Sword |
| Shoot | 2 | Bow; the frame it goes high fires |
| Dash | 2 | Dash; the frame it goes high starts one |
| Jump | 2 | Jump, held: the frame it goes high jumps, and letting go early cuts it |

A policy therefore chooses jump height the same way a player does, by deciding
when to let go, and no extra action dimension was needed to express it. A button a seat's loadout does not have simply does nothing.

Policies aim in 64 buckets, 5.625 degrees apart. **Human mouse aim is not
quantized**; it keeps full resolution. The asymmetry is deliberate: a
discretized aim axis is far easier to learn than a continuous one, and 64
buckets is fine enough that the difference is not what decides a fight.

### Events

The simulation reports raw per-tick counts per seat (damage dealt, damage
taken, arrows fired, arrows parried, sword hits, arrow hits, swings started,
pickups taken, kills) and **Python decides what they are worth**. Reward
shaping is the part of an RL setup that gets rewritten most often, so keeping it
out of C++ makes a change a config edit instead of a recompile.

Alongside the counts, each tick records up to 64 `FxEvent`s: what happened,
where, which combatant caused it, a direction, and an amount. Arrows fired,
hits, breaks, bounces, swings, parries, dashes, jumps, landings, explosions,
pickups, deaths, monster spawns, windups, and strikes, and stages starting and
being cleared each produce one. Nothing in the simulation reads them; they
exist so the client can put a spark where a hit landed and play the matching
sound without diffing two snapshots. They live in `TickEvents`, which the state
hash excludes, so they cost determinism nothing.

---

## 9. Batched simulation

`BatchSim` holds N independent matches and steps all of them in one C++ call,
with observation encoding, event collection, and auto-reset of finished matches
fused into the same pass. Python pays interpreter overhead once per batch rather
than once per match. Every buffer has one row per seat in the match, as many as
the ruleset's `player_count`.

The buffers belong to C++. pybind exposes them as numpy views over that same
memory, so a training step writes into `sim.actions`, calls `sim.step()`, and
reads `sim.observations` without a single copy or allocation. The GIL is
released for the duration of the step.

**A step is split across a persistent worker pool** (`worker_pool.hpp`),
`threads` wide counting the caller. Workers park between steps, since a whole
step is a fraction of a millisecond and starting threads for each would cost a
real share of it, and they take matches eight at a time from a shared counter
so a slow core does not hold the rest back. **The thread count cannot change a
result.** Each match's tick, events, and observations touch only that match;
the one thing that depends on order, the seed stream that finished matches
reset from, is drawn after the parallel part, in match order. A test steps a
busy lobby with constant resets on one thread and on four and requires every
buffer to agree byte for byte. `fill_scripted_actions` and `fill_mlp_actions`
use the same pool.

**A suite steps as one batch.** Training spreads its matches over many
rulesets, one `BatchSim` each, and the duel suite's seven or the co-op suite's
seventeen batches of a few dozen matches each would each wake a pool for a
sliver of work and leave most threads idle. `SimGroup` lays every batch's
matches end to end on one pool and steps them in one hand-out, then lets each
batch reset its finished matches from its own seed stream in match order;
`BatchSim::step_matches` and `finish_step` are the two halves of `step()` that
make this possible. The scripted bot fills a seat across the whole suite the
same way. A test requires a group's buffers to agree byte for byte with each
batch stepped alone.

**Measured:** `test_determinism` prints what the machine it runs on reaches,
for the compiled-in duel with random inputs and observation encoding
included: about 486 thousand match-steps per second on one thread of an M3
Pro at the last check, and several times that across its six performance
cores. An eight-player brawl steps about a sixth as many matches a second,
with four times the seats in each. Past the performance cores it gets no
faster, so `DEFAULT_THREADS` is their count where the platform reports it. In
a duel the tick and the encoder cost about the same per match; in PvM the
tick, monster brains included, is most of it. The test asserts a
single-thread floor of 100 thousand to catch an accidental allocation or a
quadratic creeping into the tick; it is not a performance target.

---

## 10. Training

Self-play against only the newest policy tends to cycle: a counter-strategy
beats the current opponent, the opponent learns the counter, and the two chase
each other without either getting better in general. So the other seats are
drawn from an **opponent pool**: the hand-written scripted bot as a permanent
floor, plus up to a dozen frozen snapshots of earlier versions of the learner,
weighted toward recent ones. An opponent is chosen when a match starts and held
for the episode; in a lobby, every other seat of a match shares that draw.

```bash
uv run python -m keyumi.training.train_selfplay --config duel --steps 20000000
uv run python -m keyumi.training.recipes --list       # how every shipped bot is made
uv run python -m keyumi.training.evaluate elo scripted:0.6 scripted:1.0 runs/<run>/policy-*.kmlp
```

The ruleset decides the game being learned. `--config` takes mode files and
**suites**, the named lists of rulesets in `keyumi/rulesets.py`:

| Suite | Rulesets |
| :--- | :--- |
| `duel` | The seven duel arenas: Pillars, Thornwood, Spire, Sunken Keep, Pinwheel, Drawbridge, Loop |
| `ffa` | The four-seat free-for-all on eight maps |
| `teams` | Two on two on the same maps, a round a match |
| `campaign` | The fifteen missions |
| `coop` | The missions and both survival modes |
| `solo` | The same rulesets for a party of one, a mission's rival in the second seat |
| `rival` | A rival against a scripted party, on each of fifteen campaign maps |
| `trials` | The Trials mode on each of the ten trial maps |

A suite lays a mode over each of its maps, which the maps' named entrances
make work for any mode, so there is no file per level: `config/training/`
holds only the two templates no shipped mode matches. Given several rulesets,
`KeyumiVecEnv` splits the matches between them, so a ruleset listed twice gets
twice the matches. A policy trained on one arena learns that arena (the
Pillars duel policy beat full-skill bots on Pillars and lost to them
elsewhere); spread over all seven it learns the game.

Rewards score a win as **the learner's team winning**, so a teammate's kill
that ends the round is a win, and a PvM round is won by clearing the stages.
`--reward kill=0.3` pays for kills, which a lobby or PvM wants and a duel's
win already says. A ruleset's rivals are part of the mission, not opponents:
they play the scripted bot at the ruleset's own rival skill, as in the client.

**Missions are long for PPO.** The default discount, 0.995, weighs a reward
200 ticks off at a third and one a minute off at nearly nothing, so a mission
won at the end teaches a policy almost nothing about winning it; what it
learns from is kills and hits. Four things make a mission learnable, and the
`mission` recipe uses all of them. `--reward stage_clear=X` pays every seat
of the party for each stage cleared (the `stages_cleared` event), a step
close enough to see, and `--gamma 0.999` looks about 17 seconds ahead.
`--learner-seat party` puts the learner in each party seat in turn, a match
at a time, so a partner learns to lead as well, and with a low
`--scripted-weight` its teammates are mostly its own snapshots, as a party
of bots is in the client. `--stage-starts` starts each PvM ruleset's
matches at each of its stages in turn (`BatchSim.start_stages`, which is
not part of the ruleset), so a mission's last stage is practised as often
as its first rather than only by the games that get that far. And `--focus
LABEL` spreads the matches over the rulesets by how often LABEL fails each
in the latest `report missions`, plus a floor of 0.15 so what it clears is
still played; given a bot the report has not measured, it measures it
first.

### Where a training step goes

Training is written out rather than taken from a library, so a new algorithm
is a new trainer over the same pieces. `keyumi/policy.py` is the network every
trainer shares: `ActorCritic`, two separate MLPs over the observation (the
actor ending in the 81 logits, the critic in one value), started orthogonally
as policy-gradient methods usually are, and saved as a `.pt` checkpoint that a
trainer can add to. Keeping the actor a plain chain of layers is what lets it
export to `.kmlp` as it stands. `keyumi/ppo.py` is PPO over it, about 200
lines: GAE, then `n_epochs` passes of clipped policy-gradient minibatches with
a value loss and an entropy bonus, advantages normalized per minibatch and
gradients clipped, the usual implementation's details kept so its results
carry over. Its checkpoints hold its settings and optimizer, and with them
what it takes to carry a run on exactly. `--resume CHECKPOINT` with no
`--name`, or with the checkpoint's own run name, does that: the step count,
the opponent pool, and the random state come back, and `--steps` is the
run's total. With another `--name` it starts a new run from those weights, at
step 0 with a fresh pool, which is what each recipe step below does. Either
way a setting given on the command line takes over. Imitation's checkpoints
hold only the network, and start fresh settings. A run directory that
already holds a run is refused unless `--force` says otherwise, carrying that
run on being the exception, so a reused `--name` can no longer write
`policy-N.kmlp` files over ones that meant something else. The trainer
prints the config root it reads rulesets from as it starts.

These choices keep a step fast for this environment's shape:

- **The action distribution.** Six `Categorical` objects per call and
  `torch.multinomial` cost more per step than the network producing the
  logits. The network computes log-probabilities and entropy straight from
  the logits, split by component, and `CategoricalSampler` samples by inverse
  CDF, one uniform per component. Tests hold them to torch's `Categorical`.
- **Where each half runs.** A rollout is hundreds of small forward passes and
  an update a few dozen large ones. Apple's GPU runs the update over twice as
  fast as the CPU and the rollout about half as fast, so a copy of the policy
  plays rollouts on `--rollout-device` (the CPU), the update runs on
  `--device` (`mps` when available), and the copy takes the new weights
  after each update. A rollout crosses to the training device once, and
  minibatches are gathered there. The update steps fused Adam, one kernel for
  every parameter where the default launches several per parameter.
- **Rollout inference in C++.** On the CPU, torch spends as long on a 512 by
  256 tanh as on the matrix multiply before it, and a dozen snapshots of a
  few dozen rows each pay its fixed cost per call a dozen times a tick.
  `RolloutNets` (`bindings/rollout_nets.cpp`) holds the learner's actor and
  critic and every snapshot in numbered slots and plays every row of every
  network in one call across `--rollout-threads` threads (the performance
  cores, `DEFAULT_THREADS`, unless told otherwise): register-blocked
  multiplies with fused multiply-adds, a rational tanh within 4e-7 that vectorizes, and the
  same inverse-CDF sampling, its uniforms drawn from the same torch
  generators in the same order, so the pool's choices match the torch path
  it replaced. It is training's alone: the client and the ladder play
  exported bots through `MlpPolicy`, which stays bit for bit.
- **Overlap, when asked.** `--overlap` plays the next rollout on the CPU while
  the GPU trains on the last, which nearly halves an iteration. Each update
  then learns from a rollout played by the weights from before the previous
  update; the clipped ratio is still taken against the policy that played
  it. One seed of 8M duel steps learned as well either way against the
  scripted bot, which is not yet evidence enough to make it the default.

Measured on an M3 Pro at 512 environments with a full pool of twelve
snapshots, as most of a run has: about 73 thousand steps per second over the
seven duel arenas and 66 to 77 thousand over the seventeen co-op rulesets, up
from 46 and 40 thousand before rollout inference moved to C++ and the suites
stepped as one batch; with `--overlap`, 135 to 147 thousand. 8M duel steps,
snapshots and checkpoints included, take 103 seconds, or 74 overlapped.
Imitation runs at about 80 thousand states per second, so each step of a
recipe below takes between five and fifteen minutes.

### Measuring a bot

`keyumi.training.evaluate` is the one place bots are named and played, and
every tool uses it:

```text
scripted:SKILL         the hand-written bot, SKILL in [0, 1]
PATH.kmlp              an exported policy, greedy; PATH.kmlp@tT samples at temperature T
ladder:TIER[:ROLE]     a tier of bots/ladder.txt, ROLE one of lobby, teams, partner, or solo
LABEL=BOT              any of these under another name
```

`evaluate elo` plays every pairing half its games on each seat, cancelling
any seat advantage, and fits Elo ratings by iterated Bradley-Terry updates,
pinned with the first bot at 1500 and averaged over the rulesets. `evaluate
wins` puts the bot in `--seat` and `--others` (the scripted bot at 0.9) in
every other seat, and counts the games its side wins: a lobby or team policy
as P1 (`--seat 1`, the default) on `ffa` or `teams`, a partner as P2
(`--seat 2`) on `campaign`. Seats on every tool's command line count from 1,
as the game numbers them; the Python functions underneath count from 0.
Every game starts from fixed seeds, the same for every bot.

**Ratings are measured the way the client plays.** Exported `.kmlp` files are
played through `BatchSim.fill_mlp_actions`, the same C++ forward pass and
action choice as the client, so a number describes the exact file a player
will face. An earlier version sampled actions during evaluation while the
client played the argmax, which rated a different bot from the one that
shipped.

**The scorecard** is the measurement to compare bots by. `scorecard BOT`
plays a bot in every mode the same way every time, once on each of two seed
sets: duel Elo against the scripted bot at 0.6 (1500), 0.9, and 1.0 over the
duel suite; the share of games won in lobbies and team matches among scripted
bots at 0.9; the share of missions cleared as a partner beside a lead at 0.9
and at 0.6; and the trials' summed median times. A ladder tier plays each mode
with the policy the client gives it there. Each result goes to
`runs/scorecards.jsonl` with the date and commit, and `--show` lines up the
latest of every bot. A bot takes about three minutes.

**The results tables** break the same measurements down by course.
`report missions BOT...` plays every mission, Survival, and Co-op stages
(64 games each, about a minute a bot) with the bot in every party seat, as
Watch the bots does, or beside `--lead` in P1 as a partner beside a person,
`--party N` for another size of party; a mission's rival plays as the client
plays it, the policy `campaign.toml` names. The batch has no retries, so its
share is the share cleared at the first try, given with its 95% (Wilson)
interval, and a bot's row says too how long clears took, how many stages a
failure got through, kills a game, and games that outlasted the clock.
`report trials BOT...` grades every trial run against `bots/trial_bands.toml`:
pro within 1.5 times the trial's par (the best bot's median when the file
was written, `--calibrate` writing it again), mid within 3 times, beginner
any slower clear, or a miss, with each bot's 10th to 90th percentile times;
`--replays` keeps the run in the middle of each grade on each trial, from
the whole field, with a playlist the client plays, so a pro run and a
beginner's can be watched one after the other. Each report is written to
`runs/reports/` as Markdown, every result appended to
`runs/reports/results.jsonl` with the date and commit, and `report show`
lines up the latest missions result of every bot and lineup.

**Then allow for the noise.** 600 partner games move about ±10 between seed
sets, and neighbouring checkpoints of one run differ by up to ±30, more than
that: a policy oscillates as it trains. Pick a checkpoint on one set of seeds
and confirm it on another, or a lucky draw ships. A best-of-five chosen on
one seed set looked 55 clears better than the scripted bot; on fresh seeds
the margin was 30.

**Watching a run learn.** Numbers say how much better a checkpoint is, not how
it plays. `keyumi.training.evolution RUN` plays a run's checkpoints (six spread
from first to last, or those nearest `--steps 5M 20M`) on the same games from
the same seeds, `--modes` of them (trials, `campaign:NAME`, any mode or suite)
from `--seat` beside `--others`, keeps every game as a replay under
`RUN/evolution/STEPS/`, and scans them for moments (section 12): a table of the
share won, how long the seat lasted, its falls and kills, and its stomps,
catches, parries, dash-jumps, and near misses per game, kept in
`summary.json`. `--watch stomp` then plays a stomp from each checkpoint in
step order, as a playlist, so a skill can be seen arriving and sharpening.
`train_selfplay --evolution-every N` runs a small pass at every Nth snapshot
and logs it under `evolution/` beside the training curves. It checks
`--evolution-modes` against the learner's seat before training starts, since
a trial has one seat and a partner or rival run has to name other modes, and
a pass that fails is logged rather than ending a run hours in.
`keyumi.training.moments PATHS` is the same search over any replays: a count
of each kind of moment by folder, filtered by `--kind`, `--seat`, and `--by`
(a monster kind), written to `moments.toml` and `playlist.toml` under
`runs/moments/` (or `--out`) rather than into the folder searched, and
`--watch` plays them. On the duel run's checkpoints at 5M, 25M, and 40M steps, the
trials showed it: targets broken a trial went from 3.3 to 4.9 to 5.7.

### Recipes

`keyumi.training.recipes` holds how every shipped bot is made from nothing,
and runs it: each step is a run under `runs/`, skipped once its `final.pt`
exists, so an interrupted rebuild picks up where it stopped. A step that
carries on from another resumes that step's `final.pt` under its own name, so
it is a new run from those weights, at step 0 with a fresh pool.

| Recipe | Steps |
| :--- | :--- |
| `duel` | Imitate the scripted bot at 1.0 on `duel`, 30M states; then PPO on `duel`, 40M steps, the scripted bot at 1.0 drawn two games in five |
| `lobby` | PPO from `duel` on `ffa`, 40M steps, kills paying 0.3 |
| `teams` | PPO from `duel` on `teams`, 40M steps, kills paying 0.2 |
| `partner` | Imitate as P2 (`--seat 2`) on `coop`, 30M states, 512 wide; then PPO as P2 (`--learner-seat 2`) beside the scripted bot at 0.6, kills 0.3, damage taken −0.5, gently (rate 1e-5, clip 0.1, entropy 0.002), 40M steps |
| `mission` | PPO from `partner` on `coop`, 40M steps, taught to finish missions: each stage cleared pays 0.5 (`stage_clear`), `--gamma 0.999` so the discount reaches about 17 seconds ahead rather than 3, the learner in every party seat (`--learner-seat party`) beside its own snapshots three games in four (`--scripted-weight 0.5`), matches starting at every stage (`--stage-starts`), and spread by how often the partner fails each one (`--focus`, which measures it with `report missions` first), at rate 3e-5 |
| `rival` | PPO from `lobby` as P3, the last seat (`--learner-seat 3`), on `rival`, 40M steps; installed as `bots/rivals/champion.kmlp` |
| `speedrunner` | Imitate on `trials`, 30M states, 512 wide; then PPO gently, each target paying 0.1 and a tick costing 0.003, 30M steps; installed as `bots/speedrunner.kmlp` |
| `ladder` | `build_ladder` over the four runs above |
| `solo` | Imitate the scripted bot at 1.0 alone (`solo-bc`, 30M states, 512 wide); then PPO on `solo` as the `mission` recipe teaches, a tick costing 0.0005, 40M steps, with live evals and milestone probes. Not in `all`: the solo lab runs it |
| `solo-tune` | The same PPO from the solo lab's champion, `bots/solo/champion.pt`, 20M steps |

```bash
uv run python -m keyumi.training.recipes all -- --sim-threads 4
```

The shipped bots are these recipes' output, every one: `ladder.txt` names
each tier's source run and checkpoint. The bots they replaced came from runs
resumed across rule changes; on the same seeds the recipes' duel policy beat
the old Mythic by about 300 Elo, their lobby and team policies won 12 points
more often, and their partner tied the old one, the best of a night's
experiments.

### The difficulty ladder

```bash
uv run python -m keyumi.training.build_ladder runs/duel --full --lobby runs/lobby --teams runs/teams --partner runs/partner
```

`build_ladder.py` rates the duel run's exported checkpoints, the scripted bot
at several skills, and optionally the final policy sampled at a few
temperatures, all on one scale over the `duel` suite. A full round robin grows
quadratically, so by default it plays a **gauntlet**: the scripted bots play
each other and everyone, which anchors the field, and checkpoints also play
their neighbors in training order, where ratings are hardest to tell apart.
Elo only needs the results graph to be connected, not complete; `--full` plays
every pairing. Every scripted skill becomes a tier, and above them `--trained`
checkpoints (four by default) at even steps in Elo from the strongest scripted
tier up to the strongest checkpoint, each the one rated nearest its step. A
tier is just an opponent at a measured strength.

A trained tier also carries a policy for each **role** a duel policy cannot
fill. A duel policy won 8 of 200 four-player games against three scripted
0.9 bots, where chance is 50, so a versus match of three or more plays the
tier's lobby policy (`lobby_path`). A lobby policy, which never had a
teammate, lost 126 and won 71 of 200 two-on-two games, so a team match plays
its team policy (`team_path`). Against monsters it plays its partner policy
(`monsters_path`), and a tier without one plays the scripted bot at 1.0.
`build_ladder` measures every candidate a role is given (`--lobby`, `--teams`,
`--partner`, each runs or `.kmlp` files) with `evaluate wins` on the role's
suite, and hands them to the trained tiers weakest first, evenly spread up to
the best, recording each one's share of games won.

**The shipped ladder** is five scripted tiers and four trained ones, made by
the recipes again on the rules where a parry takes the arrow and a dasher or
a charger landed on is thrown off (sim version 4), and rated in a full round
robin on the seven duel arenas, 60 games a pairing: Novice (skill 0, Elo
1229), Apprentice (0.3, 1368), Adept (0.6, 1500), Expert (0.9, 1625), Master
(1.0, 1639), then Champion (1833), Hero (2140), Legend (2398), and Mythic
(2633), the duel run's checkpoints at 10M, 25M, 30M, and 40M steps. Each
checkpoint beat every earlier one in all 60 games, so the order of the top
tiers is certain and the gaps between them are not. Their lobby policies win
49 to 58% of four-player games against three scripted 0.9 bots across the
`ffa` maps, where chance is 25%; their team policies 61 to 70% of two-on-two
games beside and against them; and their partners clear 57 to 64% of
missions beside a 0.9 lead. The lobby run's best policies are again its
first checkpoints, 58% at 5M and 10M steps falling to 44% by 40M, and fall
short of the 71% the lobby policy before them won: worth a look before the
next lobby run. The rival and the speedrunner were not made again.

Mythic's partner is the `mission` recipe's checkpoint at 37.5M steps, put in
by hand after the ladder was built. On two seed sets of `report missions`,
with it in both party seats, it clears 64% of missions at the first try
(64% and 64%), where the `partner` recipe's best cleared 58% and 56% and two
scripted bots at 1.0 clear 62%; beside a scripted lead at 0.6, 58% against
51%. The gains are in the hard missions: The Bog 12 to 38%, The Forge 17
to 38%, Glacier Loop 11 to 27%, The Gauntlet 6 to 14%, The Warlord 12 to
25%, Co-op stages 11 to 19%. Beside a scripted lead at 0.9, the ladder's
own measure, the two tie (63.0% and 63.7%): a strong lead carries a
mission either way, and the new partner's gain is in carrying one itself.

Each trained tier also has a **solo** policy, for a party of one against
monsters: `build_ladder --solo RUNS...` measures each candidate's solo score
(the solo lab's, above) and gives the trained tiers, weakest first, the
candidates nearest even steps from the scripted bot's score up to the best.
Without a duel run it adds them to the ladder already there, rating nothing
again. The shipped ones run from Champion at 37.7 through Hero (40.3) and
Legend (49.4) to Mythic at 55.6, the lab's champion, against the scripted
bot's 31.0 on the same games. The client plays a tier's `solo_path` whenever
a PvM party is one player, so a mission set to one player and Watch the bots
shows the bot alone, labelled "Mythic solo"; a tier without one plays as it
would as a partner.

Each tier records the hash of the ruleset it was rated under, and the client
marks a tier stale when the rules change, so the figures above belong to the
rules the ladder was last rated under. Temperature
sampling fills gaps between checkpoints: `MlpPolicy` can sample each action component from
`softmax(logits / temperature)` with a generator seeded at reset, which
weakens a policy smoothly and reproducibly.

### What the experiments found

Nights of experiments asked how far each recipe goes and when a change needs
retraining at all, one idea at a time. A partner was scored with `evaluate
wins` on `campaign`, 40 games a mission on two seed sets; a versus policy by
its score on each duel arena against the scripted bot at 1.0 and against
Mythic.

**Partners (clears of 1200, scripted bot 602).**

| Recipe | Clears |
| :--- | ---: |
| PPO from scratch, 40M steps | 320 |
| Imitation, the bot playing every move (plain cloning) | 224 |
| Imitation by DAgger, no help from the bot at the start | 366 |
| Imitation by DAgger (the default), 30M states | 420 |
| ... at 60M states | 414 |
| ... 128 wide | 374 |
| ... 512 wide | 434 |
| ... three layers of 256 | 410 |
| Then PPO, 20M steps, learning rate 3e-4 | 597 |
| ... 1e-4 | 635 |
| ... 3e-5 | 638 |
| ... 1e-5 | 669 |
| ... 1e-5 for 60M (best checkpoint, 30M) | 687 |
| ... 3e-6, 40M | 634 |

- Imitation is what makes a partner possible at all; PPO alone stalls at
  half the bot's clears. Cloning without DAgger is worse than either: a
  network that never plays never sees its own mistakes.
- Imitation stops gaining at about 30M states, at 70% of the bot. The rest
  is PPO's, and a gentle rate matters most: 1e-5 beat 3e-4 by 70 clears.
- Kills paying 0, 0.3, or 1.0 made no difference (639, 638, 634).
- Training beside a weaker lead (the scripted bot at 0.6) costs nothing
  beside a strong one and helps beside a weak one: 659 and 562 at the two
  leads, against 638 and 533.
- Width helps a little once PPO has its turn: 512 wide beside a 0.6 lead
  cleared 871 to 897 of 1800 fresh games where 256 wide cleared 830 and the
  scripted bot 713.
- The ceiling of this setup is near 680 of 1200: four recipes that reach it
  differ by less than the noise.

**Versus.** Imitating the scripted bot at 1.0 reaches 33% against it in 30M
states; PPO from there beats it in 93% of games after 10M steps and 99%
after 40M, where PPO from nothing is at 18% after 40M. Two lessons came from
the runs behind the shipped tiers:

- **Keep the scripted bot in the pool.** Drawn one game in seven, a duel run
  got worse against it over 60M steps (a 0.9 bot won 60 to 0) while it
  learned to beat its own snapshots; drawn two in five (`--scripted-weight
  1.0`), it beat skill 1.0 in every game within 30M.
- **Play it the way it was trained, or rate it the way it is played.** Early
  in a run a policy played greedily is far weaker than sampled (1053 against
  1480 at 55M steps), a gap that closes as it trains.

**Does a change need retraining?** Five copies of the rules stood in for
patches: players 15% faster and jumping 10% higher, monsters 30% faster with
20% faster shots, every arrow ricocheting once, a double jump, and every
monster taking twice the hits. On each, the shipped partner, untrained on it,
still beat the scripted bot by as much as on the real rules or more, and
retraining on the new rules gained nothing beyond the noise. New levels are
the same: a partner trained without three missions cleared as many of them as
one trained on them. Monsters play by fixed brains, so what a partner learned
about them carries over. Versus is different: on the ricochet and double-jump
rules, Mythic's own policy resumed for 7.5M steps at 1e-4 beat the untouched
Mythic in 86% and 84% of games, though both did as well against the scripted
bot. An opponent that learns punishes a policy that has not.

So, after a patch:

```bash
# Is the partner still ahead of the scripted bot? (20 s)
uv run python -m keyumi.training.evaluate wins scripted:1.0 ladder:Mythic:partner --config campaign --seat 2 \
    --others scripted:0.6
# A new partner, if it is not.
uv run python -m keyumi.training.recipes partner --runs runs/patch
# Versus, if players move or shoot differently: resume each tier's run on the new rules, then rebuild.
# A new --name makes it a new run from those weights, at step 0 with a fresh pool.
uv run python -m keyumi.training.train_selfplay --resume runs/duel/final.pt --config duel --scripted-skill 1.0 \
    --scripted-weight 1.0 --learning-rate 1e-4 --steps 10000000 --snapshot-every 2500000 --name duel-patch
```

### The solo lab

The solo lab improves one bot: the bot alone, a party of one, on the 15
missions, Co-op stages, and Survival, measured in a way that an agent can
work against overnight without a person watching. Alone, the scripted bot at
1.0 clears 30% of missions at the first try and Mythic's partner, trained to
play beside someone, 15%, so there is a long way to go.

The probes have already shown things the numbers did not: the first solo
policies spend 80 to 90% of their time in the air, jumping some 90 times a
minute, where the scripted bot is on the ground three quarters of the time,
and their own arrows kill them in about one death in nine.

**One number to climb.** The solo score is `100 * mean over the 16 courses
of clear * (0.8 + 0.2 * speed)`, speed being `min(1, par / median clear)`
against `bots/mission_pars.toml`, the fastest median any bot alone has
posted. Clearing dominates, and speed separates bots that clear equally;
Survival's time lasted sits beside the score. Every measurement is a row of
`RUN/metrics.jsonl`, an eval or a probe at a step count on one course, and
the run's `summary.json`, `dashboard.md`, and `dashboard.html` are drawn
from those rows alone (`docs/metrics.md` has every field). An eval plays 32
games of each course from fixed seeds; a probe, at log-spaced milestones,
plays 4 recorded games of each, the same games every time, and keeps what
the bot did: its action mix, how much of the time it is in the air, its skill
moves, its deaths by cause and stage, and where it spent its time, which the
dashboard draws as a heatmap over each map's walls and ledges
(`GameConfig.walls` and `platforms`; `BatchSim.player_states` samples every
match at once). The courses of a measurement play at once, a thread each: a
batch lasts as long as its longest game and a few dozen games keep one core
busy, so this took an eval from 115 seconds to 41 with the same results.

**The judge.** `lab run` trains an experiment, takes its best checkpoint on
the evals, and plays it and the champion on seeds A and B, 64 games a course,
the same games for both. It is promoted to `bots/solo/` when it scores at
least 1.0 higher on both, no course's clear share falls more than 15 points,
and the holdout seeds C agree within 1.5. Seed sets put the scripted bot one
to three points apart (29.2, 27.5, and 24.7 on A, B, and C), and playing both
bots on the same games takes most of that out of the difference. The first
champion is the `solo` recipe from scratch, 27 minutes of training: 39.7,
38.9, and 38.4. The seeds, the score, the pars, and
the rule are the measuring stick: no experiment changes them, nor the mission
content and the game rules, and everything else is the experiment's to change.

### Speedrunning the trials

`keyumi.training.trials` races bots against the clock offline. A stage is the
`trials` suite's Trials mode on one trial map: eight targets, one player, a
minute. Every competitor runs every stage from the same seeds, many at once in
one `BatchSim`, and a run scores the tick its last target broke, or a miss.
The table ranks the field by its median times summed over the stages (a miss
counting the whole minute); `--bracket` seeds it by that rank into single
elimination, each match a race over three stages, a different three each
round. Seven bots over the ten stages, 32 runs each, take about 40 seconds.

```bash
uv run python -m keyumi.training.trials scripted:0.9 scripted:1.0 bots/speedrunner.kmlp@t1.0 --runs 64 --bracket
```

`--replays DIR` keeps each bot's fastest run of every stage as
`DIR/STAGE/BOT.kreplay`, recorded by the batch simulation itself
(`BatchSim(..., record=True)`) and verified to the tick it was timed at, so
`keyumi_client --replay` plays exactly the run the table counted.
`--hiscores bots/hiscores.toml` puts the bots' bests on the game's boards with
those replays in `bots/best-runs/`, and Hiscores plays any of them from its
board.

The scripted bot clears the stages in a median of 6 to 14 seconds but misses
3 to 28% of runs (half of them on Drawbridge), and policies trained for duels
or for monsters miss nearly all of them. Summed medians over the ten stages,
in seconds:

| Bot | Total | Misses |
|---|---|---|
| Scripted bot at 1.0 | 129 to 147 | 2 to 55% a stage |
| Imitation, sampled | 147 | up to 25% |
| PPO, 10M steps, sampled | 72 | a few |
| PPO, 30M steps, sampled (a tick costing 0.0002 to 0.003) | 56 to 59 | a few, on Sunken Keep and Yard |

The time penalty hardly mattered: winning sooner is already worth more under
the discount. What mattered was how the policy is played. Greedily (the
likeliest action every tick, as the client plays a tier by default), the
imitation policy missed 97% of runs, because a shot is a press held and then
released and the likeliest action never lets go; sampled at temperature 1.0
it cleared nearly all of them. `bots/speedrunner.kmlp` is the bracket's
champion: its best Trials runs are the bots' hiscores, sampled, a run to beat. An
`mlp:` seat spec takes `@tT` for the temperature, as the tools do.

Above the generalist sits a specialist tier, the Champion speedrunner
(`keyumi.training.specialists`, `bots/specialists/STAGE.kmlp`): a policy a
stage, each carried on from the Speedrunner's weights on that stage alone
(`--config trials@STAGE`). One network for ten stages splits its capacity and
keeps a layout change's damage (the December 2026 Pillars retune left the
generalist clearing 47% there); a specialist has one route to learn. Training
is two phases, because a single annealed run settles on the first adequate
route: a hot exploratory run (learning rate 1e-4, entropy 0.01, a tick costing
0.01) whose snapshots are graded on fixed seeds, then an annealed
consolidation (5e-5, entropy 0.005) from the best snapshot — on Pillars the
exploratory snapshot was still missing 14% of runs but had found a route a
second faster than anything settled, and consolidation made it the median.
The winner is validated on fresh seeds (256 runs, clear share then median
then best) before it is installed with its provenance in
`bots/specialists/specialists.toml` and its best validated run is entered on
its stage's hiscores board, replacing only that tier's entry. As trained in
December 2026 the tier clears 98 to 100% a stage at medians summing to about
32 seconds over the ten stages, against the generalist's 65 sampled and 113
greedy; the cost is the mirror of the duel policies above — a specialist is
hopeless off its stage, so the tier is ten policies, not one.

### The scripted bot

The scripted bot is a real opponent, not a placeholder. It targets the nearest
enemy, a player on another team or a monster. It solves the intercept rather
than aiming where you are: it leads the target by the arrow's flight time and
raises the shot by how far it will fall on the way, iterating twice, and fires
when the bow is ready and the shot is lined up. It walks hostile arrows forward frame by frame along their parabola over
a 20-frame horizon and either parries, hops over them under gravity, or dashes
clear, and it backs out of a melee monster's windup. All of it runs in the
wrapped frame, so it will shoot and chase through the seam when that is
shorter.

It plays the loadout it has: without a bow it closes to sword range, and
without a sword it keeps its distance and dodges. Under gravity it jumps toward
a target overhead, holds the jump to the top of the arc, spends an air jump if
the target is still above, and steers to get underneath; given a target on a
ledge it climbs to it.

Side-on it plays the whole kit. With spent arrows not coming back it
fetches the nearest one lying about when it runs dry (or a close one when
short), climbing or dropping to it like a foe, and keeps its last arrow for a
shot close enough to be sure of. An arrow about to land with room in the
quiver is caught with a dash on a share of frames that grows with skill; one
it cannot catch or dodge in time it dashes through while the dash is
untouchable. Over a foe below and falling, it fast-falls onto its head; on
the way up beside a wall it kicks off it; with nothing to climb toward a
target overhead in an arena that wraps top to bottom, it drops through a gap
in the floor to come in through the roof, and it leaves the underside of a
block by an open end. Up close it swings on a share of frames in reach (so
two bots do not swing on the same frame and trade), more often and earlier
against a foe closing on it the more skilled it is, and it looses a shot on a
random quarter of lined-up frames for the same reason.

Its `skill` parameter controls **reaction delay** against that fixed horizon,
along with aim jitter, shot tolerance, how close it lets a foe come before
spending its last arrow, how often it catches, dashes through, and swings, how early it swings, and **how often
it decides anything**: below full skill it thinks every few frames and
repeats itself in between, 1 + 10 × (1 − skill)² frames, so 0.85 barely
notices and skill 0 holds each decision for eleven. An earlier version scaled
the lookahead itself with skill, which made high-skill bots evade constantly
instead of attacking and left the knob with no measurable effect; before the
decision hold, skills 0 to 0.45 rated within 140 Elo of each other. Rated by
the ladder builder, skill now orders cleanly from 1233 at 0 to 1719 at 1.

Everything the bot measures to choose between two ways is taken from its
foe's side rather than in world terms: which way it strafes, sidesteps, and
turns from a wall, the sign of its aim error, and the tie-break between two
climbs as good as each other. A game and its mirror image therefore play out
as each other's reflection until fixed-point rounding, which floors toward
the left, splits them by a bit. Before that, both bots strafed the same way
in world terms, one drifting up while its mirror drifted down, and the seat
on the right of the pillars won duels 65 to 35.

---

## 11. Running a trained policy in the client

Policies are small MLPs over the observation vector, so the client reads the
weights directly and does the forward pass by hand rather than linking an
inference runtime. The format is deliberately boring.

`.kmlp`, all little-endian:

```text
magic         4 bytes    "KMLP"
version       uint32     2
input_dim     uint32     must equal the observation size
layer_count   uint32
action_count  uint32     number of MultiDiscrete components
action_sizes  uint32 * action_count
per layer:    out_dim uint32, activation uint32   (0 tanh, 1 relu, 2 none)
per layer:    weights float32[out_dim * in_dim] row-major, then bias float32[out_dim]
```

Version 1 was the two-player observation without a jump. The loader validates
the magic, version, input dimension, action layout, and total logit count
before accepting a file, so a stale policy is rejected with a reason rather
than silently playing a different game. Actions are a per-component argmax over
the concatenated logits, or a seeded sample when a temperature is set.

Weights are transposed on load so the forward pass walks memory in order and
vectorizes across outputs. Each output still starts at its bias and adds its
input terms in the original order, and FP contraction is off, so the result is
bit-identical to a row-by-row dot product.

**Rating many matches at once uses a batched pass.** `forward_batch` runs
blocks of four observations by sixteen outputs held in registers across the
whole input loop, so each weight is loaded once per block rather than once per
observation. The accumulation order per output is the same, and a test
requires its logits to match `forward` bit for bit. `fill_mlp_actions`
encodes, runs, and picks a tile of matches per worker; sampled play keeps one
generator per match, seeded as a policy copy would be, rather than one copy of
the weights per match. For a 256-wide policy over 512 matches that is about
1 millisecond on six threads, from about 9 on one with the single pass.

A test reimplements the C++ forward pass in numpy and compares it against torch,
which is what guarantees the client plays the policy that was trained and not a
transposed or mis-sliced version of it.

---

## 12. The client

raylib, 60 Hz fixed timestep with an accumulator capped at 5 catch-up ticks.
Every match runs through a `RollbackSession` (section 5): humans are read once
per drawn frame and bots act every tick on what they can see.

```bash
build/keyumi_client                                      # menu: local or online, who plays, then the mode
build/keyumi_client --mode sword_duel --p1 human --p2 bot:0.8
build/keyumi_client --mode coop_stages --p1 human --p2 bot:0.9
build/keyumi_client --mode brawl8 --p1 human             # the other seven seats are bots
build/keyumi_client --p1 human --p2 bot --netsim 80      # seat 2 across a simulated 80 ms link
build/keyumi_client --p1 mlp:runs/<run>/policy-latest.kmlp --p2 bot:1.0
```

A session starts **local** or **online**, and the players come first. Local
play opens the join screen, where everyone at the machine presses a button
on a keyboard seat or a gamepad (whoever opened it is in already); online,
the host opens a lobby and others join it. Then the match is set up, on the
Local page or in the left column of the host's lobby, beside its players: a
**mode selector** at the top (left and right cycle through the listed modes
in `config/modes`, titled by each file's `[ruleset]` name and description,
and the **campaign**, whose missions open in order), then only the rows that
mode uses: the mission, the arena, the players (in PvM, alone or a smaller
party; never fewer seats than the people here), the match length, a variant,
and the bots, a ladder tier by name and Elo (or, against monsters, the
partner) in every seat nobody took. Locally, Start plays it and Watch the
bots puts bots in every seat; in the lobby, Enter starts it for everyone.
A mission's end offers the next mission, another try, or the menu. Each
mode remembers its own choices, by name, in the settings file, and the menu
opens on the mode played last; a run started with `--mode` or seat flags
plays what they ask for. A tier whose policy will not load is greyed out with
the reason. The settings file is written while you play, soon after a change
and again on exit, whole and renamed into place over the old one (kept as
`settings.toml.bak`), so a crash loses nothing set in the game; a file edited
by hand is read on the next run, and one that will not parse is left alone,
its problems reported, while the defaults stand in.

PvP matches are best of three by team (`--best-of N`), with a countdown before
each round and a rematch or back-to-menu choice at the end. A PvM match is one
run through the stages, ending in victory or defeat with a retry. Escape backs
out to the menu.

`--mode` takes a mode by name or any ruleset path (`--config` is the same flag
under its older name). `--p1` through `--p8` each take a spec: `human`,
`mouse`, `keys`, `pad[:N]`, `bot[:SKILL]`, `mlp:PATH`, `ladder:NAME`, or `idle`.
Seats the mode has but the flags leave out are scripted bots. A failed `mlp:`
or `ladder:` load falls back to the scripted bot rather than refusing to start.

### Controls

| Action | Mouse and keyboard | Keyboard seat | Gamepad |
| :--- | :--- | :--- | :--- |
| Move | WASD | arrow keys | left stick |
| Aim | mouse | auto-aim at the nearest enemy | right stick |
| Swing | left click | `.` | RB |
| Shoot | right click | `/` | LB |
| Jump | Space | Right Ctrl | A |
| Dash | Left Shift (or Space without gravity) | Right Shift | B (or A without gravity) |
| Menu | Esc | Esc | Start |

Those are the defaults (`default_layout` in `client/src/controls.cpp`);
Settings, Controls rebinds both keyboard seats, and How to play shows the keys
as bound. On the join screen each player picks an outfit with up and down and
a colour with left and right. Started from the command line, the first human
seat takes the mouse; later human seats take gamepads in order and fall back
to the keyboard binding when none is connected.

### What is on screen

Eight seat colors keep a full lobby readable. Wrapping edges are drawn as
dashed seams rather than solid walls, platforms as thin ledges with a lip on
the walkable side, arrows that can still bounce carry a halo, an explosive
arrow shows its blast radius, and held special arrows show as colored pips
beside the player. In the air under gravity, the jumps and dashes a player has
left show beneath them.

Without a sprite, bodies are drawn as their hitboxes (circles, rounded boxes,
capsules), so what you see is what can be hit. Monsters use muted colors no
seat uses; flying ones get wings and a shadow, and still ones a heavy outline.
With or without a sprite, a windup is drawn over the body in the shape of what
is coming, filling in as it gets closer to landing:

- a melee arc;
- a slam's ring;
- one line per shot of a volley;
- a lunge's path;
- sparks gathering for a summon.

Damaged monsters show a health bar. F1 outlines every hitbox.

The HUD has a panel per seat with its number and who plays it, small
pictures of what it fights with (a sword, a bow, each only when it carries
one), its quiver as arrows, its shields, health (when the mode has any), and
round pips for that seat's team, around a central round clock. In PvM
it shows the stage, the monsters left, and the countdown between stages.

### Presentation

Everything below the simulation is optional and falls back cleanly, so the
game runs with no art at all.

- **Sprites.** See "Art" below. Any missing texture falls back to the
  primitive it replaces.
- **The screen.** The arena is drawn into a texture at one art pixel to a
  pixel (14 to a world unit) and put on the screen at a whole multiple,
  letterboxed, so sprites, particles, and the shake all move by whole art
  pixels and nothing shimmers; the final blow's close-up steps in by whole
  multiples as it eases toward the middle. What has to read at any size, the
  HUD, text, and health bars, is drawn over it at the screen's own
  resolution. The window asks for the display's full resolution
  (`FLAG_WINDOW_HIGHDPI`), so a Retina screen gets every pixel rather than an
  image the system scaled up, and a window too small for the art at even its
  own size takes the scene straight to the screen at the fractional fit.
- **Effects.** A float particle pool driven by `FxEvent`: sparks, splinters,
  parry rings, dust for dashes, jumps, and landings, explosion bursts and
  scorch marks, monster arrivals, plus screen shake and a white hit flash.
  Particles live in world units and are drawn inside the seam loop, so they
  wrap like everything else.
- **Sound.** One-shots keyed off `FxEvent`, panned by position, with a few
  overlapping voices per sound and a little random spread in pitch and level
  on every play, from a generator of the client's own. `assets/sounds.toml`
  maps each event to a file, with overrides for any monster and for each kind;
  the rulesets name no sounds, so a new sound changes no ruleset hash and
  breaks no replay.
  A dry fire and a wall slide have no event; the client hears them in the
  players' state. The music crossfades between a menu, a match, and a boss
  loop, ducks under stingers and big moments, and slows with the final blow.
  `-` and `=` change the master volume, the settings panel the music's and
  the effects' shares; `--mute` skips audio entirely.

`tools/gen_placeholder_sfx.py` synthesizes placeholder sounds in the final
layout; real files replace them one at a time.

### Art

`assets/sprites.txt` has a section per sheet: `[player]` and `[player kit=N]`
for the five outfits (tinted with the seat color), `[rival ...]` and
`[player_blade ...]` beside each for a rival in it and for rules with no bow,
`[player N]` for one seat's own art, and a section named after any monster
kind. The file's header is the format reference. A section gives the sheet's
frame size, how many world units a frame covers, where the body's center sits
in it, its facings, and a list of named animations, each a block of rows, one
per stored facing.

**Who is who.** What a seat looks like is presentation, kept out of the state:
`client/src/looks.hpp` gives each seat a `PlayerLook`, an outfit and a cloak
colour, which the renderer reads and the simulation, replays, and checksums
never see. The five outfits differ in silhouette (a pointed hood, a wide brim,
a horned helm, a long scarf, a feathered cap), and the twelve colours
(`palette.hpp`) come in a light and a deep tier, clean and bright where the
monsters are earthy or dark. The default looks give the eight seats eight
colours that stay apart for deuteranopia and protanopia, alternating tiers,
and neighbouring seats different outfits, so seats differ in shape as well as
colour; the safe palette setting swaps each colour for a twin pushed toward
the Okabe and Ito palette. A rival wears its own look, masked, in a shadowy
version of its colour. In a match of three or more each head also carries its
seat's shape, and a name tag shows over it through the count-in and for a
second after coming back.

**Perspective is a property of the sheet, not the game.** A sheet has 1, 2, 4,
or 8 facings, and with `mirror = 1` the left-facing ones are the right-facing
rows flipped. The shipped art is side-on (the rules head `tools/gen_sprites.py`
and `sprites.txt`): 14 art pixels to a world unit, TowerFall's scale, figures
facing right and mirrored to the left, and eight facings with mirroring used
for the aim, so the five stored rows (E, NE, N, S, SE) turn only the arms and
the bow while the body stays side-on. An animation in which nothing aims (a
monster's idle or walk, a wall slide, a death) says `facings=2` and stores one
row, mirrored with the rest of the sheet.

**Animations are asked for by name, and fall back.** Players ask for idle,
run, jump, fall, slide (down a wall, facing it), swing, dash, shoot and
shoot_air (the bow's release, its recoil, a hand back to the quiver, and the
next arrow on the string), and dead; monsters for idle, move, jump and fall,
land (a hopper's first moments down), hurt (while staggered or dazed, before
whatever it was doing), dead, and one per ability named after it. A sheet
missing one uses a related one (jump uses fall, dash uses run, shoot_air uses
shoot, a missing shot shows what the body is doing, `cleave` uses `melee`,
then `attack`, hurt and land use idle, dead uses hurt), and with nothing at
all the game draws the shape, so art can land an animation at a time.
`client/src/animation.cpp` holds the tables. The arrow on the string is a
third layer of the player's sheets, drawn only while the quiver holds one.

**What is not in the state is drawn from the effects.** A monster that falls is
gone from the game, so its body is the client's: the death effect leaves a
corpse that plays the kind's six dead frames over under half a second (the
blow, then toppling, tumbling out of the air, rolling over, splashing flat,
crumbling, or splitting, each drawn posed and outlined after), thrown along
the blow that felled it and fading, and each kind comes apart its own way (a bat's feathers, a slime's
splash and puddle, a totem's stone chunks, an imp's embers, the brute's and
the Warlord's heavy fall). A hit a monster lives through flashes it white;
monsters squash on landing and stretch on a jump (the simulation emits Jump
and Land for them as for players); the last fifth of a windup trembles; and a
dazed monster sways. Telegraphs follow the lunge: a charge's along the floor,
a leap's as the dotted arc it will fly.

**What has frame data follows it.** Idle, move, land, and hurt loop at their
fps, each figure offset by its seat or slot so a crowd does not move in step.
A run or a walk with `stride=D` steps a frame for every D world units the body
covers, so feet keep pace with the ground. Jump's frames go from the take-off
to the top as the rise slows; fall's first frame is the top of the arc and the
rest flutter. A swing or an ability with `phases=S,A,R` spreads S frames over
its startup, A over the ticks it can hit, and R over its recovery, however long
the ruleset makes each, so the frame that shows a blow is always a frame it
can land, and tuning a windup in the bestiary never desyncs the art from the
hitbox. A shot follows the bow's cooldown and the dash its own progress. The
pose is a pure function of the state and the tick, so a replay or a rollback
redraws exactly what was shown, and the client keeps no animation state; the
one thing it adds is how long ago a fallen player fell, from the death effect,
which only times the six frames of going down (a body nobody saw fall, after a
seek, is already still).

**Iterating.** The client checks `sprites.txt` and every texture it loaded
twice a second, and reloads whatever changed, keeping the old texture if a file
is caught halfway through being written; F5 forces it. The **sprite viewer**
(`--viewer`, or the menu) shows each player seat and monster kind large, with
its hitbox and anchor, every animation the game can ask for (each marked
missing or with what it falls back to), all eight facings, the frames with
their phases, the timing against the bestiary, and every problem with the
files. Its previews are real combatants in the state each animation stands for,
drawn by the match's own functions, so it shows what the game will.
`--view grunt:claw` opens on one sprite and animation.

**Aseprite.** `tools/import_aseprite.py` takes an Aseprite export, or the
`.aseprite` file itself (running Aseprite's command line to export it), and
writes the sheet and its section. Each animation is a tag, `idle` or `idle_NE`
for a facing; the facings tagged decide the sheet's facings and mirroring;
frame durations become fps; and options Aseprite has no field for go in the
tag's user data (`phases=2,1,2`). It repacks frames into the client's layout
itself, so the export layout does not matter, and it keeps anything set by
hand in the section. `--watch` re-exports on every save, which with the
client's reloading makes saving in Aseprite enough to see the change in game.

A new monster kind gets its art in `tools/gen_sprites.py` (`MONSTER_ARTISTS`):
it rewrites `sprites.txt` whole, and says which kinds it has no art for. A
monster sheet has a four-frame idle, a six-frame move, a two-frame jump and
fall for anything gravity holds, seven frames an ability (`phases=3,1,3`: a
windup that builds over three, the blow, and three of follow-through), and
hurt and dead, which the script builds from the kind's standing and limp poses
(`DEATHS` says how each kind goes down). `--only NAME` redraws one sheet and
`--preview` writes every frame of every sheet it drew to /tmp/keyumi_sprites/.
The same script draws each theme's tiles (a row of `THEMES`: wall variants,
top, sides, underside, corners, ledge, and a back layer wider than any arena),
the arrows at 14 pixels a unit with their heads untinted, the pickup icons,
the effects, the logo, and `sprites/font.png`, a pixel font in the logo's hand
laid out for raylib's `LoadFontFromImage(image, MAGENTA, 32)`.

**Fixed frames for comparison.** `--replay FILE --round N --seek M:SS` opens a
replay paused at that moment, and with `--quit-after 2 --screenshot out.png` it
saves that frame and exits: the same frame of a real fight before and after an
art change.

### Hosting the monsters

The client is the host of every local match, so it runs the brains itself:
each tick it calls `think_monsters` and passes the result to the four-argument
`simulate_tick`, which is the seam a networked host or a learned brain would
use. The simulation never thinks for a monster on its own.

### The brain overlay

F3 (or `--brains`) draws, for each monster, a line to its target, a ring at
the distance it is trying to hold from that target, an arrow for the heading
it asked for, its kind and brain preset, STAGGERED, FLEE, BACK OFF, DROP,
CLIMB (with a line to the spot on the ledge it is making for), or DODGE when
those override its approach, and every ability (a lunge with its style) with
why it was or was not picked:
GO, ready, cooling, too close, too far, no line, or at cap. The overlay calls
`scripted_brain` with a `BrainTrace`, the same function the tick's inputs come
from, so what it shows is what the monster did rather than a separate
explanation of it. It works in replays too.

### Replays

Every match the client hosts is recorded and written to
`replays/YYYYMMDD-HHMMSS-MODE.kreplay` when it ends, when you leave it, restart
it, or close the window; a second save in the same second gets `-2`, `-3`, and so
on, each name claimed before it is written so no replay ever overwrites another. `--no-record` turns that off. Reloading the ruleset
with F2 mid-match saves what was played under the old rules and starts a new
file, because a replay holds one ruleset.

A replay is the ruleset as text, each round's seed, every tick's player inputs,
and each round's final state hash (`core/include/keyumi/replay.hpp` has the
byte layout). Monster inputs are not stored: the scripted brains are a pure
function of the state, so playback thinks them again. A match played with
host-supplied brains would need its monster inputs recorded, which is what the
format's version number is for. The ruleset travels as TOML, its level written
out, so a replay plays without its mode or map file; `config_to_text` writes
each number with the fewest decimal places that read back to the same stored
value, and the stored hash catches a build whose config layout has changed.
Version 2 is the TOML form; a version 1 replay, from before rulesets were
TOML, is refused with that reason.

The ruleset is most of a short replay (15.6 KB of an 18.6 KB trial), so the
client writes format 5: the ruleset kept once by its hash in
`replays/rules/<hash>.toml` and named by the replay, and each player's inputs
as runs of the same input, which most ticks are. A trial's replay is about
1.4 KB and a two-player mission's 7 KB, a tenth of format 4's; `save_replay`
keeps the ruleset inline unless asked to share it, so a replay written to be
passed around, or uploaded, plays alone. Formats 2 to 4 still load.

The folder is kept within a budget the player sets in Settings (250 MB to
3 GB, 1 GB by default, `replay_budget_mb` in the settings file), checked at
start and after every save: past it, the oldest replays go first, except any
on a board's top ten of people's runs (so every personal best) and any the
player starred, which the Replays screen does with S and keeps in
`replays/kept.txt` (`client/src/replay_store.{hpp,cpp}`). At a few kilobytes a
run, the budget is a backstop. The Replays screen lists the folder without
reading it: a replay of a run against the clock is found by its run in the
log, which says what it was, its time, and its place, and only a versus
match's file is opened, as it comes into view. It narrows to the runs, a
group of boards, the versus matches, or the starred, and Tab opens a run's
board.

`build/keyumi_client --replay PATH` plays one back. Space or P pauses, `]` and
`[` step one frame forward or back, Left and Right jump five seconds, Up and
Down change speed from a quarter to eight times, N and B move between rounds,
F1 and F3 work as in a match, and Escape quits. A seek lands on the nearest
earlier keyframe, a state kept every three seconds as playback or seeks pass
(`ReplaySeeker`, client/src/replay_seek.cpp), and steps on from there, or from
where playback already is when that is nearer, so a jump anywhere in a minute-long
Survival round takes well under a millisecond; `test_replay_seek` holds every
landing to what simulating from the round's start gives. When a round reaches its end the footer says whether the
state matches the recording, or that this build plays the round differently.
`--seek M:SS` opens it paused there, and `--play` plays on from it.

**Moments and the timeline.** `core/include/keyumi/replay_scan.hpp` is one
scanner of what happened worth finding again, fed the state after every tick
and never changing it, so it works live or over a replay: a player falling
or hurt, a kill, a stomp, a catch, a parry, a dash-jump, a wave begun or a
stage cleared, and three the effects do not say outright: a monster stuck, a
strike that hit nobody (a whiff), and a player who came within half a unit of
a strike or a monster's arrow and was not hit (a near miss). It also keeps the
per-kind numbers of section 7. Playback scans each round as it comes up and
draws a timeline over the footer, a mark a moment in its colour; `.` and `,`
jump to the next or previous mark (two seconds before it), M cycles which show
(all, falls and hits, skill, monsters, stages), hovering one names it, and a
click seeks. `--playlist FILE` plays clips from many replays one after another,
each from two seconds before its moment to a little after, with its label in
the footer and Tab to skip; `keyumi.training.moments` and
`keyumi.training.evolution` write them (section 10).

`build/keyumi_replay FILE...` prints each replay's rounds and checks every one
against its recorded hash without opening a window, exiting nonzero on a
mismatch. Run over a folder of old replays after a change to the simulation, it
answers whether the change altered how recorded matches play out. `--moments`
lists each round's moments, and `--monster-stats` adds up how every monster
kind fought across the files.

`build/keyumi_verify FILE --rules HASH --ticks N --cleared` holds a run's
claim to its replay, as a board would before taking a score: the replay
re-simulates to its recorded states (`replay_outcome` in core), under the
rules the board is for, to the time claimed, and clears when it says it did.

### Hiscores, and the run log

Every course against the clock has a **board**: each trial (fastest clear),
each mission and Survival for each size of party (fastest clear, longest run),
42 in all. A board is its key and its ruleset hash, so a change to its rules
starts a fresh board rather than ranking runs played under different rules
together, and a run's hash finds its board because a board's rules are built
the way `load_mode` builds the match's (which is why a map laid over a mode
finds its stage spawns' entrances again by name, section 7).

**The run log is the one record** (`client/src/run_log.{hpp,cpp}`). Every run
on a board is logged once, when it ends, however it ends (cleared, out of
time, wiped, or quit by leaving or restarting it): the board and its rules,
when, the build, the seed, each party seat's spec and how many were people,
the outcome and the time in ticks, the splits (each target broken, stage
cleared, or wave begun, on the run's own clock), the counts the results
show, and the replay it was saved as. It is appended to `runs.toml` beside
the settings a run at a time and never rewritten, so a crash loses at most
that run. A log whose only damage is at its end, a run cut off by a crash or a
power cut, keeps every whole run: the torn tail is moved aside to
`runs.toml.torn-STAMP` and logging goes on. A log broken anywhere else is left
for the player and not appended to, though the runs in it that read are shown.
Everything else is worked
out from it as it loads: personal bests, which only people's runs set (a
bot's run, watched, ranks with the bots and is told against your best), each
board's table, places, tries, the best of each split, and the campaign's
unlocks, which only a run people played earns. The bots' best runs on the
trials ship in `bots/hiscores.toml`, the same format, one entry a bot on a
board, written by `uv run python -m keyumi.training.trials
"Scripted bot=scripted:1.0" "Speedrunner=bots/speedrunner.kmlp@t1.0"
"Steady bot=scripted:0.6" --hiscores bots/hiscores.toml` — run it again
after a rules or map change, since a board's rules hash leaves runs
written under older rules unranked.

What the player sees comes from it. During a run the clock counts up in
hundredths and each split shows its gain or loss on the best's. A run ends on
its card (`run_card.{hpp,cpp}`): the time first, its difference from the
best before it, its place, the splits against that best's, and the board's
top five with this run lit. Hiscores (title page) is an index, a tab each for
Trials, Campaign, and Survival and a row a board with your best, place,
tries, and par (the best bot's), and a board's own page has its times for
everyone, you, or the bots (at most one entry a bot on a board, its best),
your runs on it, your best's splits, and the sum
of best splits; Enter on a time plays its replay. The Local page's Hiscores
row opens the board page for the mode, arena, and party now set up (the
index when the mode has no board). In a trial, the best run
also plays alongside as a ghost: a second simulation stepped with its replay's
inputs, drawn faint, and nothing else.

**Online** is the same run sent to a shared board, with the replay as the
proof. Runs already go to the boards through a `ScoreService`
(`score_service.hpp`), the local log its one implementation; an online one
would sit beside it, asynchronous, the local log always written first. Steam's leaderboards fit it closely: a leaderboard a
board, named by its key and its ruleset hash (so a patch opens new boards and
the old stay readable), sorted ascending or descending, `KeepBest` uploads,
the replay attached to the entry as user content, and global, friends, and
around-me views for free. What Steam cannot do is check a score. Because the
simulation is deterministic and portable, a small server can: it replays the
uploaded inputs headless through `keyumi_core`, as `keyumi_verify` does, and
accepts the time only if the replay reaches it under the board's rules, which
makes faked scores as hard as playing the run. The bots' runs would stay local, as marks to chase
rather than entries on a board people compete on.

### The balance runner

`build/keyumi_balance MODE...` plays `--games` matches of each mode with
scripted bots of `--skill` in every seat and prints, for PvP, wins by team,
draws, and match length, and for PvM, the clear rate, stages reached, damage
taken, and per monster kind how many spawned, died, and how much damage they
dealt. `--min-win` and `--max-win` make it exit nonzero when a mode's win rate
leaves a range, so it can guard a mode against a bestiary edit that makes it
trivial or impossible. `--record DIR` saves every game as a replay, to watch
what a number means. `--monster-stats` adds how each kind fought (section 7:
seconds stuck and turns a minute, strikes and shots landed, how long a kill
took, players felled), from the same scanner the replay timeline uses. Bots
are not people: treat the output as a regression signal and a rough guide,
not as the difficulty a player will feel.

The baseline, bots at 0.85 in every seat, wins by seat out of 100
games or, where no total is given, 200:

| Mode | Wins | Draws | Rounds last |
| :--- | :--- | :--- | :--- |
| Last one standing (`duel`) | 45 to 51 in 100 | 4% | 3 s |
| Headhunters, 2 players | 46 to 54 in 100 | 0% | 33 s |
| Team deathmatch | 49 to 51 in 100 | 0% | 2 s |
| `ffa4`, spawns drawn each round | 48, 49, 48, 45 | 5% | 2 s |
| `bow_vs_sword` | 90 to 110 | 0% | 3 s |
| The arena duels | 38 to 50 a side in 100 | 3 to 13% | 2 to 6 s |

Rounds between bots are far shorter than between people, since one hit ends
a round and bots shoot on sight. A free-for-all of three or more draws who
starts where from the round's seed, so no seat holds the best spawn.

---

## 13. Testing

The C++ cases live in a binary for each part, beside a short soak, the
shipped best runs played again, and checks that the generated files
(`trig_table.hpp`, `config/ruleset.toml`, and the sprite sheets) match what
their generators write. CMake asks each binary for its cases (`--list`) after
it builds and registers every case as a test of its own, `BINARY.CASE`, with
the binary as its label, so `ctest -L test_simulation` runs one part and a
failure names the case. A binary runs alone too: `build/test_netplay leave`
runs the cases whose names contain a word, `--exact NAME` one case. Each case
runs in its own try/catch, so an exception fails that case and not the rest,
and each test process gets a temporary folder of its own. The Python suite runs under pytest. The reference's
[Build & test](docs/reference.md#build--test) has the commands, the sanitizer builds
included.

The tests worth knowing about are in `tests/cpp/test_determinism.cpp`:

- The same seed and inputs produce an identical digest folded over 10,000 ticks,
  so a divergence anywhere shows up rather than only one that survives to the
  final frame.
- A `memcpy` snapshot continues identically to the original.
- A rollback loop that rewinds 7 frames and replays, repeatedly, throughout a
  1500-tick match, lands on exactly the state of a run that never rewound.
- Resetting after a busy match is byte-identical to resetting a fresh object, so
  no stale arrow slot or padding byte leaks between training episodes.
- One match inside a batch evolves exactly as it would alone, and a batch
  stepped on four threads matches one stepped on one, byte for byte, through
  constant resets.
- A run with pickups arriving constantly, interior walls, and short arrow lives
  produces explosions and ricochets many times over and still replays
  identically, including from a mid-run snapshot.
- A full eight-player lobby under gravity, with platforms, mixed loadouts and
  teams, and in PvM a stage of every monster kind, replays identically,
  continues identically from a snapshot, and resets clean, while world events
  keep turning gravity, opening and closing the floor, switching platforming
  off and on, and moving a wall and a ledge.

The rest are one binary per part, named for it: `test_fixed`, `test_shapes`,
`test_config`, `test_maps`, `test_movement`, `test_simulation` (combat in a
duel), `test_monsters`, `test_modes`, `test_world`, `test_netplay`,
`test_udp`, `test_replay`, `test_observation`, `test_mlp`, `test_policy`,
`test_file_io`, `test_sprites`, and the client's `test_campaign`,
`test_run_log`, `test_replay_store`, `test_setup`, `test_playlist`, and
`test_sounds`; and, where raylib is at hand as in the client build,
`test_options` (the command line), `test_settings` (a settings round trip, and
old files still loading), and `test_ladder`, which reads a `ladder.txt`
written by Python's `build_ladder` writer so the C++ and Python readers of
the ladder cannot drift apart. `golden_replays` plays every shipped best run
under `bots/` through `keyumi_replay`, so any change to how the game plays
shows up as a round that no longer ends where it was recorded. Each case's
name says what it holds. Two
kinds are worth knowing beyond the determinism above. **Every shipped file is
loaded by some test**: each mode, map, and mission parses cleanly, every map
holds the symmetry it claims, and `sprites.txt` matches the bestiary, so a
content edit that breaks something fails the suite. **Every optimization is
held to the slow version it replaced**: the batched forward pass to the single
one bit for bit, the float wall sensors to the fixed-point `ray_distance`, the
C++ policy to torch's greedy actions, and `RolloutNets` to torch's sampling
(guide §11 has the full table).

The Python suite covers the env and suites (`test_env.py`), reward math, the
opponent pool, the network and PPO, export, and every training tool
(`test_training.py`), the bindings and every shipped mode from Python
(`test_core.py`), and the Aseprite importer (`test_art_tools.py`, skipped
without pillow, which the `art` extra brings).

---

## 14. Building

The commands are the reference's [Build & test](docs/reference.md#build--test); this section
records the decisions behind them.

The Python package and the game share one version, the `VERSION` file's,
which CMake reads and the package's metadata takes. A build is stamped with
its commit at build time rather than at configure time (`cmake/version.cmake`
writes one small source, so a new commit recompiles that file and nothing
else): `0.2.0+` and the commit, with `-dirty` after it when the tree had
uncommitted changes. The menu shows it, replays carry it, a lobby that
refuses another build names it, and `package_game` names its zip with it.

`uv sync` builds `keyumi._core` through scikit-build-core, with
`KEYUMI_BUILD_PYTHON` on and the client and tests off, and `pyproject.toml`
lists `core/**` and `bindings/**` among uv's cache keys, so `uv run` and
`uv sync` compile the extension again whenever the C++ it is built from
changes. `KEYUMI_WERROR` is off by default, since a build on a compiler
newer than the code has met should still finish, and CI turns it on.
`KEYUMI_SANITIZE` (address and undefined behaviour) and
`KEYUMI_SANITIZE_THREAD` need separate build directories.

After adding a config field, regenerate the base ruleset:

```bash
build/keyumi_dump_config > config/ruleset.toml
```

raylib is found via `find_package` (5.0 or later) and falls back to
`FetchContent`, which builds raylib 6.2, pinned by its hash, the same raylib
a Homebrew install gives; `KEYUMI_SYSTEM_RAYLIB=OFF` always builds it, which
is what a package for other Macs needs. toml++ is always fetched, as one
pinned header checked against its hash. Downloads at
configure time are fine, as long as what they bring in stays small.

---

## 15. What is deliberately not here yet

- **Richer self-play.** Every other seat of a match shares one opponent
  drawn from a pool weighted by recency, with no league, no sampling by
  how often each snapshot wins, and no curriculum: a run's rulesets are
  fixed for the run. A trained tier's rival in the campaign is scripted
  except where a mission names a trained one.
- **Training as a team.** The learner is one seat (`--learner-seat`), and
  teammates come from the opponent pool like everyone else. Several
  learners sharing a team, or one network controlling several seats, would
  need changes to the vectorized env.
- **Online play beyond a LAN.** Matches run over UDP with rollback, from a
  lobby found on the local network or joined by address, but there is no
  matchmaking, NAT traversal, Steam, spectating, or reconnection.
- **More than eight players.** The capacity is a constant, but the observation
  has exactly seven other-player slots and a swing's hit mask is 64 bits over
  all combatants, so raising it means a new observation version.
- **Learned monster brains.** `IMonsterBrain` and `think_monsters` take a
  per-kind override, and the simulation only ever sees `MonsterInput`, but
  there is no monster observation, action space, training environment, or
  rated catalog yet. That is the next layer: a monster-side observation, an
  action of move, aim, and ability slot with unavailable slots masked, a
  multi-agent environment with an active mask over monster slots, both sides
  trained against each other, and the director picking brains by rating.
- **Richer monsters.** No status effects, boss phases, or multi-part bodies,
  and armor is only a windup that cannot be staggered. Walkers find their way
  up by the nearest reachable ledge, not by planning a route, so a level whose
  ledges are all above a walker's jump (The Pit's, for a grunt) leaves it
  walking the floor. A new ability type or locomotion style is a function in
  `monsters.cpp` and a choice in the config.
- **Hitboxes that turn or come from art.** Shapes are fixed in the world and
  drawn from three primitives. A box that rotates with its owner, or a hitbox
  taken from a sprite's outline, would add an oriented core to `shape.cpp`.
- **Richer levels.** Walls are axis-aligned boxes and platforms are ledges
  along x or y, so gravity at an angle that is not a quarter turn has walls to
  stand on but no ledges. World events move a wall or ledge in one step rather
  than sliding it, and nothing carries a body standing on one. There are no
  slopes, hazards, triggers other than the clock, or ways to add
  and remove walls mid-round. Custom levels are not checked for symmetry, and a
  two-player observation mirror is only fair on a level that is symmetric left
  to right; a level whose gravity turns a quarter is mirrored into one where it
  turns the other way.
- **Map tooling.** Maps are files with metadata, a checker, a browser that
  plays any of them live, and thumbnails on the menu, but there is no
  editor. The written-out ruleset form (`wall`, `world_event`, and the
  rest) names walls by number rather than id, since it only carries levels for
  replays and tests.
- **Bodies standing on bodies.** Under gravity, a body that lands on another's
  head is held up by separation but does not count as grounded.
- **Chests in lobbies.** Chests still arrive as one pair mirrored left to
  right, which is fair for a duel on a symmetric map but not designed for
  eight players or for PvM.
- **Gameplay is a first pass.** The rules exist to make the game playable enough
  to find out what it should actually be. Expect the numbers in
  `config/ruleset.toml` and the mode files, and some of the mechanics, to change
  once they have been played. The scripted bot is a poor judge of balance: it
  plays the sword-only side of `bow_vs_sword` far better than the archer side.
