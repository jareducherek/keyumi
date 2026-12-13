# Keyumi: A Beginner's Guide

Last checked against the code: 2026-11-19.

This guide is for someone who wants to learn two things from this repo:

1. **How a real C++ codebase is put together**: headers, libraries, CMake,
   memory layout, threads, and talking to Python.
2. **How a reinforcement learning (RL) system is made fast**: where the time
   goes when you train a neural network by having it play millions of games,
   and the specific tricks this repo uses to cut that time.

`architecture.md` is the reference: it records every rule and design decision.
This file is the tutorial. It explains the ideas from the ground up, draws the
pictures, and tells you which file to open next. When you want the full detail
on something, the section numbers of `architecture.md` are given as
"(arch §N)".

Every performance number below was either measured on this machine (an M3 Pro
with 6 performance cores) while writing this guide, or is quoted from
`architecture.md` and says so. Section 8 says which have moved since.

To build and run anything, follow the reference's
[Build & test](docs/reference.md#build--test); this guide explains what those steps
do, not which ones to type.

---

## Contents

1. [The whole thing in one picture](#1-the-whole-thing-in-one-picture)
2. [A tour of the folders](#2-a-tour-of-the-folders)
3. [The C++ you need for this repo](#3-the-c-you-need-for-this-repo)
4. [Determinism: the rule everything follows](#4-determinism-the-rule-everything-follows)
5. [The game state and the tick](#5-the-game-state-and-the-tick)
6. [Turning a game into an RL problem](#6-turning-a-game-into-an-rl-problem)
7. [The training system](#7-the-training-system), including co-op partners, imitation, and measuring bots
8. [Performance: where the speed comes from](#8-performance-where-the-speed-comes-from)
9. [From PyTorch back into the game](#9-from-pytorch-back-into-the-game)
10. [The game client](#10-the-game-client)
11. [How the tests protect the optimizations](#11-how-the-tests-protect-the-optimizations)
12. [Hands-on experiments](#12-hands-on-experiments)
13. [Glossary](#13-glossary)

---

## 1. The whole thing in one picture

Keyumi is a small 2D action game (swords, bows, dashes, monsters) whose rules
are written once, in C++, as a **simulation**: a function that takes "the
world right now" plus "what every player pressed" and returns "the world one
frame later". Three very different programs use that same simulation:

- **The game client** (`keyumi_client`) opens a window, reads your keyboard and
  mouse, and draws the world.
- **The Python training code** drives thousands of matches at once and teaches
  a neural network to play.
- **Command-line tools and tests** check replays and balance, and verify
  behavior.

The trained network is saved to a small file (`.kmlp`) that the game client
loads, so you can play against what training produced.

```mermaid
flowchart LR
    subgraph Data["Data files"]
        Cfg["config/*.toml<br/>rules, modes, monsters, maps"]
        Art["assets/<br/>sprites, sounds"]
    end

    subgraph Core["core/ (C++ static library: keyumi_core)"]
        Sim["simulate_tick<br/>the rules of the game"]
        Obs["encode_observation<br/>world to OBSERVATION_SIZE floats"]
        Batch["BatchSim + WorkerPool<br/>many matches at once"]
        Mlp["MlpPolicy<br/>runs a trained network"]
    end

    subgraph Py["python/keyumi/ (training)"]
        Bind["keyumi._core<br/>pybind11 module, RolloutNets"]
        Env["KeyumiVecEnv"]
        PPO["PPO on ActorCritic<br/>PyTorch"]
        Export["export.py"]
    end

    Client["client/<br/>keyumi_client (raylib)"]
    Tools["tools/ and tests/"]
    Kmlp[(".kmlp file<br/>trained weights")]

    Cfg --> Core
    Art --> Client
    Core --> Client
    Core --> Tools
    Core --> Bind --> Env --> PPO --> Export --> Kmlp
    Kmlp --> Mlp
    Kmlp --> Client
```

The single most important idea: **the game humans play and the game the
network trains on are the same code.** Nothing is reimplemented in Python. That
is why a policy trained in Python plays the same way when you face it in the
window.

---

## 2. A tour of the folders

| Folder | Language | What it is |
| :--- | :--- | :--- |
| `core/include/keyumi/` | C++ headers | The public interface of the simulation: types and function declarations |
| `core/src/` | C++ | The implementation of the rules, plus batching, threading, and inference |
| `bindings/` | C++ (pybind11) | Two files: `pybind_module.cpp` exposes the core to Python as `keyumi._core`, and `rollout_nets.cpp` is `RolloutNets`, the C++ forward pass and sampler training plays its rollouts through |
| `net/` | C++ | `keyumi_net`, the UDP sockets online play uses; the client links it, the core does not |
| `python/keyumi/` | Python | Rulesets and suites, the vectorized env, rewards, the network and PPO, opponent pool, export, where the repository is (`paths.py`) |
| `python/keyumi/training/` | Python | Scripts you run: train, imitate, evaluate, race the trials, build the ladder, run the recipes |
| `client/src/` | C++ (raylib) | The game window: menus, input, rendering, sound, replays |
| `tools/` | C++ / Python | Replay checker and verifier, balance runner, soak, map checker, config dumper, art importer, sprite, sound, and music generators, table generator |
| `tests/cpp/`, `tests/python/` | both | Test suites |
| `config/` | TOML | The rules: `ruleset.toml`, `monsters.toml`, `modes/*.toml`; the levels: `maps/*.toml` |
| `assets/` | images, sounds | Sprites, sounds, and music the client loads; every file is optional |
| `bots/` | binary + text | The shipped bots: the difficulty ladder of trained and scripted bots, the rival, the speedrunner |
### Suggested reading order

Read in this order. Each file builds on the previous one, and none of them is
long.

1. `core/include/keyumi/fixed.hpp`: how numbers work in the simulation.
2. `core/include/keyumi/game_state.hpp`: what a "world" is.
3. `core/include/keyumi/simulation.hpp`, then `core/src/simulation.cpp`: the
   tick, the function that advances the world one frame.
4. `core/include/keyumi/observation.hpp`: how the world is described to a
   neural network.
5. `core/include/keyumi/batch_sim.hpp`, then `core/src/batch_sim.cpp` and
   `core/src/worker_pool.cpp`: running many matches in parallel.
6. `bindings/pybind_module.cpp`: how Python reaches all of the above.
7. `python/keyumi/vec_env.py`, `rewards.py`, `opponents.py`, `ppo.py`, then
   `training/train_selfplay.py`: the training loop. `bindings/rollout_nets.cpp`
   is the C++ the rollout's networks run on (section 8.6c).
8. `python/keyumi/export.py`, then `core/src/mlp_policy.cpp`: getting the
   trained network back into C++.

After that, the gameplay files (`movement.cpp`, `combat.cpp`, `monsters.cpp`,
`brains.cpp`) are self-contained and can be read in any order.

### How the headers depend on each other

Arrows point from a header to the headers it includes. Lower layers know
nothing about higher ones: `fixed.hpp` has no idea a neural network exists.

```mermaid
flowchart BT
    fixed["fixed.hpp<br/>numbers and angles"]
    trig["trig_table.hpp<br/>sine lookup table"]
    rng["rng.hpp<br/>random numbers"]
    shape["shape.hpp<br/>hitboxes"]
    config["config.hpp<br/>the ruleset"]
    state["game_state.hpp<br/>the world"]
    sim["simulation.hpp<br/>the tick"]
    brains["brains.hpp<br/>monster AI"]
    obs["observation.hpp<br/>C++ to Python contract"]
    policy["policy.hpp<br/>anything that plays"]
    mlp["mlp_policy.hpp<br/>a trained network"]
    pool["worker_pool.hpp<br/>threads"]
    batch["batch_sim.hpp<br/>many matches"]

    trig --> fixed
    fixed --> rng
    fixed --> shape
    shape --> config
    config --> state
    rng --> state
    state --> sim
    sim --> brains
    state --> obs
    obs --> policy
    policy --> mlp
    obs --> batch
    pool --> batch
```

---

## 3. The C++ you need for this repo

You don't need to know all of C++ to read this code. These are the pieces it
leans on, with where to see each one.

### Headers and source files

A **header** (`.hpp`) declares what exists: "there is a function called
`simulate_tick` that takes these arguments". A **source file** (`.cpp`) defines
how it works. Other files `#include` the header and call the function without
ever seeing its body. `#pragma once` at the top of a header stops it being
pasted in twice.

This repo splits them deliberately:

- `core/include/keyumi/*.hpp` is the **public** surface. The client, the Python
  bindings, and the tests include these.
- `core/src/sim_internal.hpp` is **private**. Only the files that make up the
  tick include it. Its first comment lists which `.cpp` handles what, which
  makes it a good map of the gameplay code.
- `namespace keyumi::detail` and anonymous `namespace { ... }` blocks mark
  helpers as "not for outside use".

### CMake: how the code becomes programs

`CMakeLists.txt` describes **targets**. The core is built once as a static
library, and every program links against it:

```mermaid
flowchart TD
    core["keyumi_core<br/>(static library, core/src/*.cpp)"]
    core --> client["keyumi_client<br/>the game"]
    core --> pymod["_core<br/>Python extension (pybind11),<br/>with RolloutNets"]
    core --> tests["test_* binaries<br/>one per part"]
    core --> tools["keyumi_replay, keyumi_verify, keyumi_balance,<br/>keyumi_soak, keyumi_check_maps, keyumi_dump_config"]
    net["keyumi_net<br/>UDP sockets"] --> client
    raylib["raylib<br/>graphics, input, audio"] --> client
```

The reference's [Build & test](docs/reference.md#build--test) has the commands. There are
two ways in, and they build different things:

- The CMake build builds the client, the tools, and the C++ tests into
  `build/`.
- `uv sync` builds only the Python extension. `pyproject.toml` tells
  **scikit-build-core** to run CMake with `KEYUMI_BUILD_PYTHON=ON` and the
  client and tests off, and uv installs the result into its environment.

`pyproject.toml` also lists `core/**` and `bindings/**` among uv's cache
keys, so after you change anything there, the next `uv run` or `uv sync`
compiles the extension again by itself. There is no reinstall step to
forget.

### `constexpr`: computing at compile time

`constexpr` marks a function or value that the compiler can evaluate while
compiling. Most of `fixed.hpp` is `constexpr`, so fixed-point constants like
`fx_from_double(10.0)` in the config defaults become plain integers baked into
the program, with no runtime cost.

### Plain structs and "trivially copyable"

`GameState` (in `game_state.hpp`) contains only numbers and fixed-size arrays
of numbers: no pointers, no `std::vector`, no `std::string`. The header proves
it to the compiler:

```cpp
static_assert(std::is_trivially_copyable_v<GameState>, "snapshots are taken with memcpy");
```

A `static_assert` is checked when compiling. If someone adds a `std::vector`
to `GameState`, the build fails right there instead of producing a subtle bug.
Section 5 explains why this property matters so much.

### Fixed capacity instead of growing containers

Instead of `std::vector<Arrow> arrows`, the state has `Arrow
arrows[kMaxArrows]` (128 slots) and marks unused slots with `active = 0`. This
wastes a little memory but means the world is always the same size, never
allocates memory mid-game, and can be copied as one block.

### X-macros: declare a field once, use it everywhere

`config.hpp` has hundreds of tunable settings. Each one needs a struct member,
an entry in the text-file parser, a Python property, and a line in the hash.
Writing each of those by hand would be error-prone, so each setting is declared
**once** inside a macro list:

```cpp
#define KEYUMI_CONFIG_FIELDS(X)                                             \
    X(std::int32_t, player_count, 2, Count, "Players in the match, 1 to 8") \
    X(std::int32_t, round_time, 3600, Ticks, "Round length before timeout (60s); 0 never times out") \
    ...
#define KEYUMI_LEVEL_FIELDS(X)                                              \
    X(fx, arena_half_width, fx_from_double(10.0), Distance, "Half-width of the arena") \
    ...
```

(There is one list per layer: the match, the level, a player, an ability, a
monster.)

Then different places pass in a different `X`. The Python bindings do this:

```cpp
#define KEYUMI_BIND_CONFIG_FIELD(type, name, default_value, kind, doc) \
    config.def_property(#name, /* getter */, /* setter */, doc);
KEYUMI_CONFIG_FIELDS(KEYUMI_BIND_CONFIG_FIELD)
```

That expands into one `def_property` call per field. Adding a new tunable
means adding one line to the list; the struct, parser, Python property, and
hash all pick it up.

### Interfaces with `virtual`

`policy.hpp` defines `IPolicy`, an abstract class with a `virtual act(...)`
method. `IdlePolicy`, `ScriptedPolicy` (a hand-written bot), and `MlpPolicy`
(a trained network) all implement it. The client holds an `IPolicy*` per seat
and calls `act()` without knowing which kind it has. That is how "human vs
bot" and "human vs trained network" are the same code path.

### RAII: cleanup that can't be forgotten

**RAII** means tying cleanup to an object's lifetime. In `MlpPolicy::load` a
tiny struct closes the file in its destructor, so every early `return false`
still closes it:

```cpp
struct Closer {
    std::FILE* handle;
    ~Closer() { std::fclose(handle); }
} closer{file};
```

`std::lock_guard` in `worker_pool.cpp` is the same idea for mutexes: the lock
is released when the guard goes out of scope.

### Lambdas, `std::function`, and `thread_local`

- `[&](std::size_t begin, std::size_t end) { ... }` is a **lambda**, an
  inline function that can use the surrounding variables (`&` means by
  reference). The worker pool takes one of these as "the work to do on a range
  of matches".
- `std::function<void(size_t, size_t)>` is a type that can hold any such
  callable.
- `thread_local` (used in `fill_mlp_actions` in the bindings) gives each
  thread its own copy of a variable that persists between calls. Each worker
  thread keeps its own scratch buffers and reuses them every step.

---

## 4. Determinism: the rule everything follows

> **Rule:** given the same starting state and the same inputs, the simulation
> produces bit-for-bit the same result, on every machine, every time.

### Why it matters

- **Replays** can be stored as "the seed plus every button press" (a few
  kilobytes) instead of a video or a full dump of every frame.
- **Rollback netcode**, the technique fighting games use online, needs to
  rewind and re-simulate frames and land on exactly the same state as the
  other player's machine.
- **Training is reproducible**: the same seed gives the same run, which makes
  bugs findable.
- **Optimizations can be checked exactly.** "Did my faster version change
  anything?" has a yes-or-no answer: compare the bytes. Section 11 shows how
  much the repo relies on this.

### Why floating point breaks it

Floating point (`float`, `double`) addition is **not associative**: the order
you add things in changes the answer.

```text
float32:  (100000000 + 1) - 100000000  =  0     (the +1 is lost to rounding)
          (100000000 - 100000000) + 1  =  1
```

Compilers are allowed to reorder or fuse float operations in some situations,
CPUs differ in their math instructions, and math libraries compute `sin` and
`sqrt` slightly differently. Any of these can flip the last bit of a number,
and in a game that bit can grow into an arrow that hits instead of misses
thousands of frames later.

So **the simulation never uses floating point.** Everything is integers.

### Fixed-point numbers (Q16.16)

`fx` (in `fixed.hpp`) is a 32-bit integer that *represents* a fractional number
by agreeing that the value is "the integer divided by 65536":

```text
 bit 31                  bit 16 bit 15                   bit 0
 ┌────────────────────────────┬──────────────────────────────┐
 │  16 integer bits (signed)  │      16 fractional bits      │
 └────────────────────────────┴──────────────────────────────┘

 1.0   is stored as  65536    (1 << 16, called kFxOne)
 1.5   is stored as  98304
 2.25  is stored as 147456
 smallest step:      1 / 65536 ≈ 0.0000153
```

Adding two `fx` values is plain integer addition. Multiplying needs one extra
step, because multiplying two "times 65536" numbers gives a "times 65536²"
number:

```cpp
constexpr fx fx_mul(fx a, fx b) {
    return static_cast<fx>((static_cast<std::int64_t>(a) * static_cast<std::int64_t>(b)) >> kFxShift);
}
```

Worked example: 1.5 × 2.25:

```text
98304 × 147456 = 14,495,514,624     (too big for 32 bits, so the multiply is done in 64)
14,495,514,624 >> 16 = 221,184      (shift back down)
221,184 / 65536 = 3.375 ✓
```

Integer math gives the same bits on every CPU, so this is deterministic by
construction.

### Angles as binary radians

`angle_t` is a 16-bit unsigned integer where 65536 steps make a full circle
(16384 is 90°). The nice trick: unsigned integers wrap around for free, so
`65000 + 1000` is `464`, which is exactly the angle you'd expect after turning
past 360°. No `if (angle > 360) angle -= 360` anywhere.

### Sine from a checked-in table

`fx_sin` looks up a 1025-entry table of sine values for the first quarter
circle (`trig_table.hpp`) and interpolates between entries. The table was
generated once by `tools/gen_trig_table.py` and committed, rather than computed
when compiling, because even compile-time floating point isn't guaranteed to
match across compilers (arch §3).

### Randomness that lives inside the world

`Rng` (`rng.hpp`) is an 8-byte xorshift generator stored *inside*
`GameState`. Spawn positions and similar choices draw from it, so restoring a
snapshot also restores the random sequence.

### Where floats *are* allowed

Floats appear only at the edges: turning the world into numbers for the neural
network (`observation.cpp`), running the network (`mlp_policy.cpp`), and
drawing pixels. Even there, the repo keeps them reproducible with one compiler
flag in `CMakeLists.txt`:

```cmake
target_compile_options(keyumi_core PUBLIC
  $<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang,GNU>:-ffp-contract=off>)
```

**FP contraction** is the compiler fusing `a * b + c` into one **FMA** (fused
multiply-add) instruction. An FMA rounds once instead of twice, so it's
slightly more accurate, but it gives *different bits* from a separate multiply
and add, and the compiler decides when to do it. Turning it off means the same
source code always produces the same arithmetic. Section 8.7 shows why this
matters for the neural network code.

---

## 5. The game state and the tick

### The world is one flat block of memory

Everything about a match lives in one `GameState` struct. Measured with
`sizeof` on this machine at the last check (the sizes move as the game does):

```text
GameState: 10,840 bytes total
┌──────────────────────────────────────────────────────────────────────┐
│ tick, phase, winner                                       (8 bytes)  │
│ world             940 bytes   the level as it stands: gravity,       │
│                               edges, walls, ledges                   │
│ players[8]        8 × 128 bytes   position, velocity, hp, timers...  │
│ arrows[128]     128 ×  32 bytes   position, velocity, owner, kind... │
│ pickups[2], pickup_timer                                             │
│ scores, respawn timers, spawn slots, one each per seat               │
│ monsters[32]     32 × 100 bytes   position, hp, ability, memory...   │
│ stage             wave progress for monster modes                    │
│ rng               8 bytes                                            │
│ events          1,316 bytes   what happened this tick (output only)  │
└──────────────────────────────────────────────────────────────────────┘
```

Because it's one fixed-size block with no pointers:

- **A snapshot is a `memcpy`.** Save the world: copy about 11 KB. Restore it:
  copy it back. That is all rollback needs.
- **Many matches sit side by side.** `BatchSim` keeps
  `std::vector<GameState>`, so 512 matches are about 5.5 MB of contiguous
  memory.
- **The tick never allocates memory.** Allocation is slow and unpredictable;
  here it simply never happens during play.

The config (`GameConfig`, about 16 KB) is the same kind of struct. It holds the
rules and never changes during a match.

### The tick: one frame of the game

`simulate_tick(state, config, inputs)` advances the world by exactly 1/60th of
a second. It runs its phases in a fixed order, and **the order is part of
the rules**: if movement ran after combat instead of before, fights would play
out differently. Here is `core/src/simulation.cpp` drawn out:

```mermaid
flowchart TD
    In[/"inputs: one PlayerInput per seat<br/>plus one MonsterInput per monster"/]
    P1["1. Clear this tick's events,<br/>work out which buttons were just pressed,<br/>carry out world events due now"]
    P2["2. Advance player timers<br/>cooldowns, ammo regen, sword phase;<br/>bring back the fallen where the mode does"]
    P3["3. Move players<br/>steer, jump, gravity, walls, platforms"]
    P4["4. Monsters carry out their inputs<br/>abilities, then movement"]
    P5["5. Stomps, then push overlapping bodies apart"]
    P6["6. Arrows lying about and chests: collect, fall, open, spawn"]
    P7["7. Player actions<br/>start swings, fire bows, dash"]
    P8["8. Stage director<br/>spawn monster waves"]
    P9["9. Move arrows, swept collision<br/>walls, players, monsters, explosions"]
    P10["10. Resolve sword arcs<br/>parries first, then hits"]
    P11{"11. Round over?"}
    Next[/"state is now one frame later"/]

    In --> P1 --> P2 --> P3 --> P4 --> P5 --> P6 --> P7 --> P8 --> P9 --> P10 --> P11 --> Next
```

Each phase is a function in one of the gameplay files (`level.cpp`,
`movement.cpp`, `combat.cpp`, `monsters.cpp`, `stages.cpp`), declared in
`sim_internal.hpp`.

### Inputs are tiny

A player's whole input for a frame is 6 bytes:

```cpp
struct PlayerInput {
    std::int8_t move_x;    // -1, 0, or 1
    std::int8_t move_y;    // -1, 0, or 1
    std::uint8_t buttons;  // bit flags: swing, shoot, dash, jump
    std::uint8_t padding;
    angle_t aim;           // 16-bit direction
};
```

That's why a replay of a whole match is small: it's the seed, the rules, and
6 bytes per player per frame.

### Brains live outside the tick

Monsters don't decide anything inside `simulate_tick`. A separate function,
`think_monsters` (`brains.cpp`), looks at the world and produces one
`MonsterInput` per monster; the tick only carries those decisions out. This
mirrors how players work (something outside decides, the tick obeys), and it
leaves room for a trained network to drive monsters later without the
simulation changing (arch §7).

### One gotcha worth knowing: the wrapping arena

By default the left and right edges of the arena connect, like Pac-Man. So
"the distance between two players" has two answers, one each way around, and
the code always wants the shorter one. **Every** relative-position calculation
goes through `shortest_delta` in `simulation.hpp`; writing `b.position -
a.position` directly is a bug (arch §5, "Arena topology").

---

## 6. Turning a game into an RL problem

### Reinforcement learning in five sentences

An **agent** (the neural network) sees an **observation** (numbers describing
the world), picks an **action** (which buttons to press), and the environment
advances and returns a **reward** (a number saying how good that was). One
match from start to finish is an **episode**. Training adjusts the network so
that, over many episodes, it picks actions that lead to more total reward. The
network that picks actions is the **policy**. A second network, the **value
function**, learns to predict how much reward is still to come, which helps
training tell lucky outcomes from good decisions.

```mermaid
flowchart LR
    Policy["Policy network"] -- "action:<br/>[move, aim, swing, shoot, dash, jump]" --> Env["Environment<br/>(the C++ simulation)"]
    Env -- "observation: OBSERVATION_SIZE floats" --> Policy
    Env -- "reward: one float" --> Learner["PPO learner"]
    Learner -- "updated weights" --> Policy
```

### The observation vector

`encode_observation` in `core/src/observation.cpp` turns the world into a list
of numbers from one player's point of view (arch §8). How many is
`kObservationSize` in `observation.hpp`, `OBSERVATION_SIZE` from Python: the
blocks below added up, 493 when this was written.

| Block | Floats | Example contents |
| :--- | ---: | :--- |
| Self | 33 | my position, velocity, aim, health, ammo, whether a jump now would be a dash-jump |
| Other players | 7 × 31 | for each: ally or enemy, offset from me, their health, whether their bow is ready |
| Monsters | 6 × 14 | the 6 nearest: offset, health, whether they're winding up an attack |
| Arrows | 8 × 14 | the 8 nearest: offset, direction, whether it can hurt me |
| Chests | 2 × 7 | offset, falling, time left (contents hidden) |
| Wall rays | 16 | distance to the nearest wall in 16 directions |
| World | 9 | which way gravity pulls and how hard, which edges wrap, and the next change while it is being warned about |
| Global | 8 | round clock, stage progress, fraction of enemies alive |

A few design choices make this much easier for a network to learn from:

- **Everything is scaled to roughly -1 to 1.** Positions are divided by the
  arena size and speeds by the move speed. Neural networks train badly when
  inputs are huge or wildly different in scale.
- **Directions are (cos, sin) pairs, not angles.** An angle of 359° and 1° are
  almost the same direction but very different numbers; as (cos, sin) pairs
  they're close together.
- **Lists are sorted nearest first.** Slot 0 is always "the closest arrow", so
  the slot position means something.
- **Everything is relative to me.** "Enemy 3 units to my right" instead of
  "enemy at x = 7.2", so the network learns skills that work anywhere on the
  map.

### The mirror: one network, both sides

In a duel, the player on the right sees the world **flipped left to right**,
and its actions are flipped back. Both seats believe they spawned on the left,
so one network learns to play from either side. A flip is exact in integer
math (negate x), so it introduces no rounding.

```mermaid
flowchart LR
    subgraph World["What actually happens"]
        A1["P1 on the left"] --- B1["P2 on the right"]
    end
    subgraph Seat0["What P1 sees"]
        A2["me, on the left"] --- B2["enemy, on the right"]
    end
    subgraph Seat1["What P2 sees (mirrored)"]
        A3["me, on the left"] --- B3["enemy, on the right"]
    end
    World --> Seat0
    World --> Seat1
```

### The action: six choices at once

The action space is `MultiDiscrete([9, 64, 2, 2, 2, 2])`: six independent
choices made every frame.

| Component | Options | Meaning |
| :--- | ---: | :--- |
| Move | 9 | 8 compass directions or stand still |
| Aim | 64 | one of 64 directions, 5.6° apart |
| Swing | 2 | sword button up or down |
| Shoot | 2 | bow button held or not; pressing it fires |
| Dash | 2 | dash button |
| Jump | 2 | jump button |

The network's last layer outputs 9 + 64 + 2 + 2 + 2 + 2 = **81 numbers**
(called **logits**), and each component picks from its own slice.

### Rewards live in Python

The C++ side doesn't decide what's "good". Each tick it just counts what
happened per seat (damage dealt, damage taken, arrows fired, parries, kills,
and so on) into an `events` array. `python/keyumi/rewards.py` turns those
counts into a reward:

| Event | Weight | Note |
| :--- | ---: | :--- |
| Win / loss | +1 / -1 | the real goal |
| Damage dealt / taken | ±0.004 per point | a 50-damage hit is worth 0.2 |
| Parry | +0.02 | |
| Each frame | -0.0002 | mild pressure to finish the round |
| Each arrow fired | -0.001 | discourages spamming |
| Pickup | +0.01 | |

Small bonuses like these are called **reward shaping**: they give the network
a hint before it's good enough to win on purpose. Keeping them in Python means
tuning them is a text edit, not a C++ recompile.

### Episodes end, and immediately restart

When a match ends, `BatchSim` resets it on the spot, inside the same `step()`
call, so no match ever sits idle. But the learner still needs to see the
**final frame** of the finished match, because the value function is trained
on "what did the last state look like". So `step()` saves that frame into a
separate buffer, `terminal_observations`, before resetting.

---

## 7. The training system

### The layers, top to bottom

```mermaid
flowchart TD
    Script["train_selfplay.py<br/>parses flags, builds everything, calls learn()"]
    PPO["PPO (ppo.py) on ActorCritic (policy.py)<br/>the learning algorithm, on PyTorch"]
    Pool["OpponentPool (opponents.py)<br/>who plays the other seats this episode"]
    Vec["KeyumiVecEnv (vec_env.py)<br/>512 matches stepped as one environment"]
    Rew["compute_rewards (rewards.py)"]
    PyB["BatchSim (bindings/pybind_module.cpp)<br/>owns the numpy-visible buffers"]
    CB["BatchSim (core/src/batch_sim.cpp)"]
    WP["WorkerPool (core/src/worker_pool.cpp)"]
    Tick["simulate_tick + encode_observation<br/>per match, per thread"]

    Script --> PPO
    Script --> Pool
    PPO -- "step(actions)" --> Vec
    Vec --> Pool
    Vec --> Rew
    Vec -- "step()" --> PyB --> CB --> WP --> Tick

    classDef py fill:#2b4a6f,stroke:#7aa7d8,color:#fff
    classDef cpp fill:#6f3b2b,stroke:#d89a7a,color:#fff
    class Script,PPO,Pool,Vec,Rew py
    class PyB,CB,WP,Tick cpp
```

Blue is Python, brown is C++. The boundary is the pybind11 `BatchSim`.

### One environment step, end to end

This is what happens every time the learner takes one step in 512 matches at
once:

```mermaid
sequenceDiagram
    participant PPO as PPO (PyTorch)
    participant Vec as KeyumiVecEnv
    participant Opp as OpponentPool
    participant Sim as BatchSim (C++)
    participant W as Worker threads

    PPO->>PPO: RolloutNets plays the policy: 512 actions
    PPO->>Vec: step(actions)
    Vec->>Sim: write actions into sim.actions[:, 0, :]
    Vec->>Sim: fill_scripted_actions(seat index 1)
    Vec->>Opp: act(observations of matches facing a snapshot)
    Opp-->>Vec: RolloutNets plays every snapshot at once
    Vec->>Sim: write those into sim.actions[:, 1, :]
    Vec->>Sim: step() (releases the Python GIL)
    Sim->>W: split 512 matches in chunks of 8
    W->>W: decode actions, simulate_tick, copy events, encode observations
    W-->>Sim: all chunks done
    Sim->>Sim: reset finished matches, in order
    Sim-->>Vec: return
    Vec->>Vec: compute_rewards(events, dones, winners)
    Vec-->>PPO: observations, rewards, dones, infos
```

### PPO in plain words

**PPO** (Proximal Policy Optimization) is the learning algorithm. It's
written out in `python/keyumi/ppo.py`, whose docstring gives the whole loss;
section 8.6 covers how it's kept fast. One training iteration:

```mermaid
flowchart LR
    A["Collect a rollout<br/>128 steps × 512 matches<br/>= 65,536 samples"] --> B["Score each decision<br/>advantage = how much better<br/>than the value net expected<br/>(GAE, γ=0.995, λ=0.95)"]
    B --> C["Update the networks<br/>4 passes over the data<br/>in minibatches of 8,192<br/>= 32 gradient steps"]
    C --> D["Clip: don't move the policy<br/>too far from what<br/>collected the data (0.2)"]
    D --> A
```

The "proximal" part (the clip) is what makes PPO stable: it stops one batch of
lucky or unlucky games from yanking the policy somewhere bad.

The default networks (`train_selfplay.py`) are two separate MLPs (stacks of
fully connected layers), one for the policy and one for the value function,
each `OBSERVATION_SIZE` → 256 → 256 with `tanh` activations, plus a final
layer to 81 logits or to 1 value.

### Self-play and the opponent pool

The learner plays P1 unless `--learner-seat` says otherwise (a co-op
partner trains as P2 with `--learner-seat 2`, a rival in the last seat). Like
every tool's seat flag it counts seats as the game does, from 1; the Python
underneath, `sim.actions[:, 0, :]` above included, counts from 0. Who plays
the others? If it's always the learner's current self, training tends to go
in circles: it learns a counter, then a counter to the counter, and forgets
the first. So `OpponentPool` keeps:

- the **scripted bot** (hand-written C++ AI) as a permanent floor, and
- up to **12 frozen snapshots** of the learner, one taken every 250,000 steps.

Each match draws an opponent when it starts and keeps it for the episode. With
a full pool (scripted + 12 snapshots) the weights in `_weights()` work out to:

```mermaid
pie showData
    title Opponent chosen for a new match (full pool)
    "Scripted bot" : 15
    "Newest snapshot" : 30
    "Each of 11 older snapshots, 5% each" : 55
```

### What training writes

Every snapshot, `SelfPlay` saves `checkpoint-N.pt` (the network, PPO's
settings, and its optimizer, for resuming) and `policy-N.kmlp` plus
`policy-latest.kmlp` (for the C++ client), and the end of a run writes
`final.pt`. A run directory that already holds a run is refused unless you
pass `--force` (or are carrying that run on with `--resume`), so a reused
`--name` can't overwrite `policy-N.kmlp` files that meant something else. You can play the latest one while training is
still running:

```bash
build/keyumi_client --p1 human --p2 mlp:runs/<run>/policy-latest.kmlp
```

### Many rulesets in one run

A policy trained on one arena learns *that arena*: where to stand, which
ledge to drop from. Give `--config` several mode files, or a **suite** such as
`duel` or `coop` (`keyumi/rulesets.py` names them), and `KeyumiVecEnv` splits
the matches between the rulesets, a `BatchSim` each, and steps them as one
environment (a `SimGroup` lays every batch's matches end to end on one
worker pool, so a few dozen matches per ruleset don't each wake the pool for
a sliver of work). A suite lays one mode over many maps, so training across
levels needs no file per level. Snapshot opponents play every ruleset's
matches in one forward pass, so a snapshot taken from any of them plays in
all of them. Spreading a run over the seven duel arenas, or the fifteen
campaign missions, is what turned "good on Pillars" into "good at the game".

### Learning beside a teammate

Against monsters (PvM) the reward is the *team's*: a clear counts as a win for
everyone on the party, however few monsters you killed yourself. That makes
co-op an unusual RL problem, because a lazy partner beside a strong one still
gets paid. To train a partner:

- the learner plays P2 (`--learner-seat 2`),
- P1 is the scripted bot nearly every game (`--scripted-weight 100`), so
  the partner learns to help a fixed, decent player rather than its own
  snapshots, and
- small shaping terms say "kills are good" and "dying is bad"
  (`--reward kill=0.3 --reward damage_taken=-0.5`).

That is the obvious recipe, and on its own it didn't work. 40M steps of it
made a partner that cleared a third as often as the scripted bot did in the
same seat: it died twice as often and killed half as much. The next section is
what fixed it.

### When self-play is not enough: imitation, then PPO

PPO learns by trial and error, and in PvM the errors are expensive: one hit
kills you, and the reward for clearing comes minutes later. But this repo has
something most RL projects don't: **an expert that can be asked about any
state**, the scripted bot. So the network can first be taught to copy it
(`keyumi.training.imitate`), and PPO can start from there.

The naive way to copy is **behaviour cloning**: let the expert play, record
(observation, expert action) pairs, and train the network to predict the
action, an ordinary classification problem. It works badly here. The expert
never makes the network's mistakes, so the network never sees the states its
mistakes lead to, and once it drifts off the expert's path it has no idea what
to do. This is called **distribution shift**.

**DAgger** (Dataset Aggregation) fixes it by letting the *network* play while
the expert labels:

```mermaid
flowchart LR
    A["The network plays its seat<br/>(early on, the bot plays a share<br/>of the moves, falling to zero)"] --> B["The scripted bot labels every state<br/>the network reached:<br/>what would I have done here?"]
    B --> C["Add (state, label) pairs<br/>to a replay buffer<br/>(the last 1M states)"]
    C --> D["Gradient steps:<br/>make the network agree<br/>with the labels"]
    D --> A
```

Because the network is the one playing, the training data is made of the
states it really visits, its own mistakes included, each labelled with how to
recover. In numbers (clears out of 1,200 games, where the scripted bot gets
602):

| Recipe | Clears |
| :--- | ---: |
| PPO from nothing, 40M steps | 320 |
| Behaviour cloning (the bot plays every move) | 224 |
| DAgger, 30M states | 420 |
| DAgger, then PPO at a gentle learning rate | 670 to 690 |

Imitation gets 70% of the way in ten minutes; PPO then has a policy good enough
to see wins, and improves past its teacher. Two details matter in that second
stage:

- **A low learning rate (1e-5).** The copied policy is good but fragile, and
  its value network starts untrained, so the first updates are noisy. At 3e-4
  PPO knocks it back down (597); at 1e-5 it climbs (669).
- **A tighter clip (0.1) and less entropy bonus (0.002)**, for the same reason:
  move a good policy gently.

`train_selfplay --resume` takes these on the command line and overrides the
checkpoint's own settings for exactly this use. Given a new `--name`, as here,
it starts a new run from the checkpoint's weights, at step 0 with a fresh
opponent pool; with no `--name`, or the checkpoint's own run name, it carries
that run on instead, its step count, pool, and random state included, and
`--steps` is then the run's total. The whole two-stage recipe is
`uv run python -m keyumi.training.recipes partner` (arch §10, "Recipes").

### Measuring honestly

A trained bot is only as good as the measurement that picked it, and RL
measurements are noisy. `keyumi.training.evaluate` measures every bot the same
way: `wins` counts the games a bot's side wins among scripted bots, a partner
as P2 of each mission (`--seat 2`), 40 games a mission from **fixed seeds**,
so two partners face exactly the same games; `elo` rates duel policies against each
other. Three habits follow from how much the numbers move (arch §10, "Measuring
a bot", has the figures):

- **Compare totals over two or three seed sets, never one.**
- **Pick the best checkpoint on one set of seeds, then confirm on seeds it
  wasn't chosen on.** Neighbouring checkpoints differ by more than the noise,
  so the best of five on one set is partly luck.
- **Test beside a weaker teammate too** (`--others scripted:0.6`). A person
  is not a scripted bot at 0.9, and some partners that tie beside a strong
  lead pull ahead beside a weak one.

The same recipe made **speedrunners** for the trials, and taught one more
lesson: **how a policy is played matters as much as how it was trained.**
Played greedily (the likeliest action every tick), the imitated speedrunner
missed nearly every run, because a shot is a button held and then released,
and "keep holding" is always a little likelier than "let go" on any one tick.
Sampled from its probabilities, as it was during training, it cleared almost
all of them. Arch §10, "What the experiments found", has the rest: what
width, data, rewards, and learning rates did, and when a rules change needs
retraining.

### One log, everything else worked out

The hiscores, the personal bests, the campaign's unlocks, the splits, and the
Replays screen all come from one place: the **run log** (`runs.toml`), a line
for every run against the clock, written once when it ends and never
rewritten. Nothing else is stored about a run. That is a pattern worth
borrowing: keep the raw events append-only, and derive every view from them
when they load. A bug in a view (one that let a bot's run count as your best,
say) is then fixed by changing how the view is worked out, and the history it
was worked out from is still all there. It is also what makes replays cheap to
keep: a replay is only the inputs (the rules are kept once, by their hash, and
the inputs as runs), about 1.4 KB for a trial, and the log says which ones
matter.

---

## 8. Performance: where the speed comes from

This is the core of what you asked about. RL needs *a lot* of experience:
a 20-million-step run means 20 million game frames simulated, 20 million
observations encoded, and 20 million network forward passes, plus the
training updates. Every microsecond per step is about 20 seconds of total run
time.

A useful mental model:

> **time = useful work + overhead**
>
> Most of the wins here come from **removing overhead** (Python calls, thread
> startup, memory allocation, copies, waiting on a GPU) rather than from making
> the math itself faster.

### What it measures to on this machine

| What | Result |
| :--- | :--- |
| One match-step (tick + observations), 1 thread | ≈ 2.1 µs (about 486k match-steps/s; `test_determinism` prints the figure every run) |
| 512 matches stepped, 1 / 2 / 4 / 6 threads | 1.15 / 0.59 / 0.32 / 0.23 ms |
| C++ policy, 512 single calls from Python | ≈ 8.1 ms |
| C++ policy, batched over 512 matches, 1 thread | ≈ 4.6 ms (includes encoding observations) |
| C++ policy, batched over 512 matches, 6 threads | ≈ 0.96 ms |
| PyTorch actor forward, 512 rows, 1 thread | ≈ 0.85 ms |
| End to end training, seven duel arenas, 512 envs | ≈ 73k steps/s, or 135k to 147k with `--overlap` (from arch §10) |
| End to end training, co-op over 17 rulesets, 510 envs | ≈ 66k to 77k steps/s (from arch §10) |
| Scripted bot labelling 2 seats of 512 matches, 6 threads | ≈ 0.12 ms when measured, before the bot got 2 to 4 times cheaper |
| Imitation (`imitate`), 17 rulesets, 510 envs | ≈ 95k states/s, from ≈ 50k (section 8.9) |
| `evaluate wins` on `campaign`: 600 full missions | ≈ 20 s |
| `evaluate.Tournament`: 840 duels | ≈ 2 s |

Each row was measured when its part was written, and the code has moved on
since. The first row is current: `test_determinism` prints it on every run.
The training rows are architecture.md's, measured after the rollout's
networks moved to C++ (section 8.6c). Since then the scripted bot has become
2 to 4 times cheaper (it checks a cheap distance before walking an arrow's
path against the walls), so anything that leans on it, labelling,
evaluation against scripted bots, the PvM tick, is faster than its row says.

The rest of this section explains each optimization in turn.

### 8.1 Cross the Python/C++ boundary once per batch, not once per match

Calling a C++ function from Python has a fixed cost: converting arguments,
looking things up, managing reference counts. It's around a microsecond,
sometimes more. A match-step takes about 2 µs. If Python called the
simulation once per match, overhead would be a third or more of the total.

So `BatchSim::step()` steps **all** matches in one call. The overhead is paid
once and spread over 512 matches, which makes it negligible.

**Lesson:** when a fast language is called from a slow one, make each call do
a lot of work.

### 8.2 Zero-copy buffers

The C++ `PyBatchSim` owns six buffers as `std::vector`s (actions,
observations, terminal observations, events, dones, winners). Python gets
**numpy views** of that memory, not copies:

```cpp
return py::array_t<T>(std::move(shape), data.data(), base);
```

Passing `data.data()` (a raw pointer) plus a `base` object tells numpy "this
array lives in someone else's memory; keep `base` alive while you use it".
Writing `sim.actions[:, 0, :] = ...` in Python writes straight into the memory
C++ reads. No serialization, no copying.

The buffers are laid out **match-major, then seat, then feature**, so one
match's data is contiguous:

```text
sim.observations: shape [512 matches][2 seats][OBSERVATION_SIZE floats]   (about 2 MB)

  match 0              match 1              match 2
┌──────────┬──────────┬──────────┬──────────┬──────────┬───
│ seat 0   │ seat 1   │ seat 0   │ seat 1   │ seat 0   │ ...
│ obs      │ obs      │ obs      │ obs      │ obs      │
└──────────┴──────────┴──────────┴──────────┴──────────┴───
  ^ a worker thread handling match 0 writes only here
```

That layout is what makes threading easy: each thread writes only to its own
matches' slices, so no two threads ever touch the same bytes.

**Releasing the GIL.** Python's Global Interpreter Lock lets only one thread
run Python at a time. `step()` begins with `py::gil_scoped_release`, which
hands the lock back while the C++ runs, so other Python threads (logging, for
example) aren't frozen during the step.

One honest caveat: `KeyumiVecEnv._learner_observations()` *does* copy the
learner's slice out. It has to, because the rollout keeps every step's
observation, and the next `step()` will overwrite the shared memory.

### 8.3 No memory allocation in the hot loop

Allocating memory (`new`, `malloc`, growing a `std::vector`) is slow and its
cost is unpredictable. The hot path avoids it everywhere:

- `GameState` is fixed-size, so `simulate_tick` never allocates.
- `BatchSim` allocates its states once in the constructor.
- `MlpPolicy` reserves its scratch buffers at load time ("so stepping a match
  never grows them").
- `fill_mlp_actions` uses `thread_local` scratch vectors: the first call on
  each thread grows them, and every later call reuses them.

`test_determinism.cpp` has a `throughput_is_fast_enough_to_train_on` test that
fails below 100k match-steps per second on one thread, to catch someone
accidentally adding an allocation or a slow loop to the tick.

### 8.4 A persistent worker pool

Matches don't depend on each other, so they can run on different CPU cores at
the same time. The question is how to hand out the work cheaply.

**The problem with starting threads per step:** creating and joining a thread
costs on the order of tens of microseconds. A whole batched step with 6
threads takes about 230 µs. Starting 5 fresh threads every step would eat a
large share of that.

**The solution** (`worker_pool.hpp` and `.cpp`): start the threads **once**.
Between steps they sleep ("park") on a condition variable. Each step:

```mermaid
sequenceDiagram
    participant C as Calling thread
    participant M as Shared state (mutex)
    participant W1 as Worker 1
    participant W2 as Worker 2

    Note over W1,W2: parked, waiting on wake_
    C->>M: lock, set job, count=512, grain=8, next=0, busy=2, generation++
    C->>W1: wake_.notify_all()
    C->>W2: wake_.notify_all()
    par caller
        C->>C: drain() takes [0,8), then [24,32), ...
    and worker 1
        W1->>W1: drain() takes [8,16), ...
    and worker 2
        W2->>W2: drain() takes [16,24), ...
    end
    W1->>M: lock, busy-- (now 1)
    W2->>M: lock, busy-- (now 0), finished_.notify_one()
    C->>M: wait until busy == 0
    Note over C: step continues: ordered resets
```

Things to notice:

- **The caller works too.** A pool of 6 threads starts only 5 workers; the
  calling thread runs `drain()` alongside them instead of waiting idle.
- **Work is handed out dynamically.** Instead of splitting 512 matches into 6
  equal parts up front, there is one shared atomic counter `next_`. Each
  thread repeatedly grabs the next 8 matches with `fetch_add(8)`. If one core
  is slower, or a match is unusually busy (lots of arrows), the other threads
  simply take more chunks. This is a simple form of **load balancing**.
- **Grain size is a tradeoff.** `kMatchGrain = 8` in `batch_sim.cpp`. A chunk
  of 1 would mean 512 trips to the shared counter; a chunk of 128 would leave
  only 4 chunks for 6 threads, and two would sit idle. 8 gives 64 chunks of
  about 18 µs each.
- **The generation counter** tells a waking worker "there's a new job"
  (`generation_ != seen`), which protects against spurious wake-ups.
- **The mutex makes memory visible.** Setting the job under the lock and
  waking afterwards means workers are guaranteed to see the job details; the
  final lock around `--busy_` guarantees the caller sees everything the
  workers wrote. That's why the counter itself can use the cheapest
  ("relaxed") atomic ordering.
- **Only performance cores.** `default_threads()` asks macOS for the number of
  performance cores (`hw.perflevel0.physicalcpu`). The measurements found that
  adding the slower efficiency cores doesn't help (arch §9).

The scaling measured here is close to linear: 1.15 ms on 1 thread, 0.23 ms on
6, a 5× speedup on 6 cores.

### 8.5 Parallel, but still deterministic

Threads finish in an unpredictable order. How can the result be identical no
matter how many threads you use?

- Each match's tick, event copy, and observation encoding touch **only that
  match's** memory, so the order they run in doesn't matter.
- The one thing that *does* depend on order is resetting finished matches:
  each reset takes the next seed from a single sequence (`next_seed_`). So
  resets are done **after** the parallel part, on one thread, in match order.
  They're rare, so this costs nothing measurable.

```cpp
// in BatchSim::step, after pool_->parallel_for(...) has returned
for (std::size_t index = 0; index < states_.size(); ++index) {
    if (finished_[index] == 0) continue;
    ++episodes_;
    reset_one(index);   // draws the next seed, in match order
    ...
}
```

The test `the_thread_count_does_not_change_a_batch` runs a busy batch with
constant resets on 1 thread and on 4 and requires every buffer to match byte
for byte.

**Lesson:** to parallelize safely, find the work that's truly independent, and
pull anything order-dependent out into a small serial step.

### 8.6 The PyTorch side

`python/keyumi/policy.py` is the network and `python/keyumi/ppo.py` the
algorithm, written out rather than taken from a library, so a different
algorithm later is a new trainer over the same network. Both docstrings are
short and worth reading.

#### a. Rollouts on the CPU, updates on the GPU

Two very different workloads:

- **Collecting a rollout** is 128 small forward passes in a row (512 rows
  each), with a simulation step between each one. Each pass is tiny, so what
  dominates is **latency**: the fixed cost of launching work and copying data.
  A GPU's per-call latency is high, so the CPU wins here.
- **The update** is 32 large forward-and-backward passes over 8,192 rows.
  That's lots of arithmetic per call, which is **throughput** work, where the
  GPU wins (arch §10: over twice as fast as the CPU on Apple's GPU, `mps`).

So `PPO` keeps **two copies** of the policy:

```mermaid
flowchart LR
    subgraph CPU["CPU (--rollout-device cpu)"]
        RP["rollout copy"]
        Env["512 matches"]
        RP <--> Env
    end
    subgraph GPU["GPU (--device mps)"]
        TP["training policy + optimizer"]
    end
    RP -- "65,536 samples,<br/>moved once" --> TP
    TP -- "load_state_dict after<br/>each update" --> RP
```

The whole rollout crosses to the GPU in one go, and every minibatch is
gathered there by indexing, without leaving the device. On the CPU the
rollout copy's weights are handed to `RolloutNets` after each update, which
plays them (section c below). `train_selfplay --overlap` goes one step
further and plays the next rollout while the GPU trains on the last.

**Lesson:** "use the GPU" isn't always faster. Small, sequential work is
latency-bound; GPUs pay off for big batched work.

#### b. A hand-written action distribution

Six separate `Categorical` objects per call, sampled with `torch.multinomial`,
turned out to cost more than the network itself. So the network splits its 81
logits by component and computes log-probabilities and entropy directly, and
`CategoricalSampler` samples all six components in one go using
**inverse-CDF sampling**:

1. Pad every component to 64 options, filling missing slots with `-inf` (so
   they get zero probability).
2. Softmax gives probabilities; a cumulative sum gives the CDF (a running
   total of probability).
3. Draw one uniform random number per component. The chosen option is "how
   many CDF entries are below the draw".

```text
component "swing", 2 options padded to 64:
  logits      [ 0.3, -1.2, -inf, -inf, ... ]
  softmax     [ 0.82, 0.18, 0, 0, ... ]
  cumsum      [ 0.82, 1.00, 1.00, 1.00, ... ]
  draw = 0.91 → entries below 0.91: just one → option 1 (swing)
```

One random number per component, one batched tensor op, no Python loop over
components. The tests hold the log-probabilities and entropies to torch's own
`Categorical`.

#### c. Rollouts and opponents in C++

Every tick of a rollout, the learner plays its 512 rows, and every frozen
snapshot in the opponent pool plays the matches that face it. Through torch
that was a dozen small forward passes a tick, each paying torch's fixed cost
per call and a scalar `tanh` per element, and together they cost more than
the simulation.

`RolloutNets` (`bindings/rollout_nets.cpp`) does it in one call instead. It
holds networks in numbered slots: the learner's actor and critic, and one slot
per snapshot. `ActorCritic.actor_layers()` gives the raw `(weight, bias,
activation)` layers that go in. One `act()` call takes every row with the
slot it belongs to, and runs all of them on its own worker pool
(`--rollout-threads` threads, the performance cores by default), with
section 8.7's register-blocked layout, a rational `tanh` that vectorizes,
and the same inverse-CDF sampling as `CategoricalSampler`. Its uniform draws
come from torch's generator in the same order as before, so the choices
match the torch path it replaced. `PPO.collect` plays the learner through it
whenever the rollout runs on the CPU, and `OpponentPool.act` plays every
snapshot through it.

Unlike `MlpPolicy` (section 8.7), it doesn't have to reproduce anything bit
for bit: a rollout only has to sample from the right distribution. So that
one file is compiled with fused multiply-adds allowed
(`-ffp-contract=fast`), and the tests hold it to torch within a small
tolerance rather than exactly. The client and the ladder never use it; they
play exported `.kmlp` files through `MlpPolicy`.

#### d. A branch-free trick for the scripted bot

In `KeyumiVecEnv._write_opponent_actions`, the scripted bot fills an
opponent's seat for **every** match, across every ruleset, in one C++ call,
and then network-driven matches are overwritten. That does some wasted work,
but one bulk call is cheaper than deciding match by match from Python.

### 8.7 Running the neural network in C++ (deep dive)

The game client must run the trained policy at 60 frames per second, and
`evaluate.py` and `build_ladder.py` rate policies by running them over many
matches through `fill_mlp_actions`. Both use `MlpPolicy` in
`core/src/mlp_policy.cpp`, a hand-written forward pass of about 300 lines.
(Training's rollouts use its sibling `RolloutNets`, section 8.6c, which
borrows the layout below but gives up exactness for speed.)

#### Why hand-written instead of an inference library

The network is small: three dense layers, no convolutions, no memory. A
library like ONNX Runtime would add a large dependency and startup time for
little gain. Writing it by hand also gives full control over the order of
arithmetic, which matters for exactness (below). The header notes that if
policies ever grow convolutions or recurrence, this is the place a runtime
would slot in.

#### What a dense layer computes

For one input vector `x` (`OBSERVATION_SIZE` numbers, 493 when this was
written, the figure used below), a layer with weight matrix `W` (256 × 493)
and bias `b` (256) computes:

```text
y[o] = b[o] + Σ_i  W[o][i] · x[i]      for each of 256 outputs o
then y = tanh(y)
```

For the default 493 → 256 → 256 → 81 network:

| Layer | Weights + biases |
| :--- | ---: |
| 493 → 256 | 126,464 |
| 256 → 256 | 65,792 |
| 256 → 81 | 20,817 |
| **Total** | **213,073 parameters ≈ 852 KB of float32** |

So one forward pass is about 213k multiply-adds, and it has to read 852 KB of
weights. That second number is the important one: the weights don't fit in a
CPU core's fastest cache (L1, roughly 128 KB on Apple performance cores), so
**the forward pass is limited by how fast weights can be read from memory, not
by the arithmetic.**

#### Trick 1: transpose the weights so SIMD works without reordering sums

**SIMD** (single instruction, multiple data) means one CPU instruction works
on several floats at once, for example 4 floats per instruction with ARM NEON.
Compilers automatically use SIMD on simple loops ("auto-vectorization").

The obvious way to compute a layer is a dot product per output:

```text
Row-major (as stored in the file), "dot product" loop:

for o in outputs:                 W is [outputs][inputs]
    sum = b[o]
    for i in inputs:              walks along one row ──────►
        sum += W[o][i] * x[i]     ONE running sum
```

That inner loop *looks* easy to vectorize, but vectorizing it means keeping 4
partial sums and adding them together at the end, which **changes the order
of the additions**. Section 4 showed that changes the result. A compiler won't
do it without permission (`-ffast-math`), and this repo doesn't want it,
because the result has to be the same everywhere.

So at load time the weights are **transposed** to `[inputs][outputs]` and the
loops are swapped:

```text
Transposed, "axpy" loop (what forward() does):

sums[0..255] = b[0..255]
for i in inputs:
    v = x[i]
    for o in outputs:             walks along one row of Wᵀ ──────►
        sums[o] += Wᵀ[i][o] * v   256 INDEPENDENT sums, each updated once
```

Now the inner loop updates 256 **separate** sums, so the compiler can process
4 (or more) outputs per instruction **without changing the order of any
single sum**. Each output still starts at its bias and adds input 0, then
input 1, and so on. The result is bit-identical to the slow dot-product loop,
but vectorized. The comment above `Layer::weights` in `mlp_policy.hpp` says
exactly this.

And this is why `-ffp-contract=off` matters: without it, the compiler could
turn `sums[o] += w * v` into an FMA in one build and not in another, and the
"same" network would give slightly different logits.

**Lesson:** loop order and memory layout decide whether code can be
vectorized, and whether that vectorization changes your numbers.

#### Trick 2: register tiling for batches

When evaluating many matches, `forward()` called once per match reads all 852
KB of weights **for every match**. `forward_batch()` instead processes a
**block of 4 observations × 16 outputs** at a time and keeps the 64 running
sums in CPU registers (the fastest storage there is) for the whole input loop:

```text
accumulate_block: kRowBlock = 4 observations, kOutBlock = 16 outputs

                        16 outputs (o .. o+15)
                  ┌───────────────────────────────┐
  observation r   │ acc[0][0]  ...     acc[0][15] │
  observation r+1 │ acc[1][0]  ...     acc[1][15] │   64 floats held in
  observation r+2 │ acc[2][0]  ...     acc[2][15] │   registers the whole time
  observation r+3 │ acc[3][0]  ...     acc[3][15] │
                  └───────────────────────────────┘

  for each input i:
      load 16 weights   Wᵀ[i][o .. o+15]          ← loaded ONCE...
      for each of the 4 observations r:
          v = x[r][i]
          acc[r][0..15] += weights[0..15] * v     ← ...used 4 times
```

Each weight now gets loaded once per 4 observations instead of once per
observation, which cuts memory traffic for weights by 4×. The accumulation
order for every single output is still bias, then input 0, input 1, ..., so
`batched_logits_are_bit_identical_to_single_ones` in `test_mlp.cpp` can
require exact equality with `forward()`.

`accumulate_edge` handles the leftover rows and columns when a batch isn't a
multiple of 4 or a layer isn't a multiple of 16 (81 logits = 5 × 16 + 1).

The bindings then split matches across the worker pool in chunks of
`kBatchTile = 16`, each thread with its own `thread_local` scratch, so the
batched pass also runs on every core.

#### Measured result, and the honest tradeoff

| Way of running the policy over 512 matches | Time |
| :--- | ---: |
| 512 calls to `forward()` from Python | ≈ 8.1 ms |
| `fill_mlp_actions`, 1 thread (encodes observations too) | ≈ 4.6 ms |
| `fill_mlp_actions`, 6 threads | ≈ 0.96 ms |
| PyTorch `addmm`, 512 rows, 1 thread (for comparison) | ≈ 0.85 ms |

The first row includes Python call overhead, so it isn't a pure kernel
comparison, but it's what calling the policy match by match would cost.

PyTorch on one thread beats the C++ batched path on one thread by several
times. That's expected: PyTorch calls a tuned BLAS library (a matrix-math
library) that is free to reorder additions, use FMA, and on Apple Silicon use
dedicated matrix hardware. The C++ path gives that up on purpose in exchange
for **exact, portable results with no dependencies**. Section 12 suggests
experiments if you want to explore that tradeoff.

Training's rollouts take the other side of the trade. They don't need exact
results, only the right distribution, and they pay torch's fixed cost per
call many times a tick, so `RolloutNets` (section 8.6c) keeps this layout
but lets the compiler fuse multiply-adds and approximates `tanh`, and plays
a rollout faster than torch did.

### 8.8 Summary

| Technique | Problem it solves | Where |
| :--- | :--- | :--- |
| Batch many matches per call | Python call overhead | `BatchSim::step` |
| Numpy views over C++ memory | copying observations and actions | `PyBatchSim::view` |
| Release the GIL | freezing other Python threads | `py::gil_scoped_release` |
| Fixed-size state, reused scratch | allocation in the hot loop | `GameState`, `thread_local` |
| Persistent worker pool | thread start-up cost | `WorkerPool` |
| Dynamic chunks from an atomic counter | uneven work between cores | `WorkerPool::drain` |
| Ordered resets after the parallel part | nondeterminism from threads | `BatchSim::step` |
| Roll out on CPU, train on GPU | GPU latency on small work | `PPO` |
| Inverse-CDF sampler | slow general distribution code | `CategoricalSampler` |
| Every rollout network in one C++ call | torch's fixed cost on a dozen small passes a tick | `RolloutNets` |
| Every ruleset's matches on one pool | a pool woken for a sliver of work per ruleset | `SimGroup` |
| A rollout moved to the training device once | per-minibatch copies | `PPO.update` |
| Transposed weights | dot products don't vectorize exactly | `MlpPolicy::load`, `forward` |
| 4 × 16 register tiles | weights re-read for every observation | `accumulate_block` |
| `-ffp-contract=off` | compiler-dependent float results | `CMakeLists.txt` |
| One forward pass across rulesets | fixed torch cost per small call | `imitate.py` (section 8.9) |
| Replay buffer on the training device | copying every sampled row again | `imitate.Replay` |
| Read GPU numbers only when reporting | the CPU waiting on the GPU every step | `imitate.py` |
| A batch of games per evaluation call | evaluating one game at a time | `evaluate.play` |

### 8.9 Case study: making the imitation loop 1.9× faster

Every lesson above came back when `imitate.py` was written, which makes it a
good worked example of the measure, profile, fix, re-measure loop.

**Why imitation can be fast at all.** DAgger needs the expert's answer for
every state the network visits, every tick, for 510 matches. If the expert
were a neural network or a human, that would be the bottleneck. Here it is the
scripted bot, running inside C++ through `fill_scripted_actions`, in parallel
across matches on the worker pool, with each seat's bots kept alive between
calls (they carry timers and an RNG). Labelling cost about 0.12 ms per tick
for 512 matches when this was measured, a fifth of the simulation step
itself, and the bot has become 2 to 4 times cheaper since.

**The first version ran at about 50k states/s.** Its loop looked natural:

```python
for each ruleset's BatchSim:            # 17 of them, about 30 matches each
    observations = that sim's observations
    labels = scripted bot's choices
    actions = actor(observations)        # a torch call on 30 rows
    step that sim
```

That's section 8.1's mistake in a new place. A PyTorch call has a fixed cost
for checking arguments and dispatching kernels, and 17 calls on 30 rows pay it
17 times. The actor also ran the value network, whose output imitation never
uses.

**Fix 1: one call over every ruleset.** Concatenate all 17 sims' observations
(510 rows), run only the policy half of the network once, and slice the
actions back out. 50k to **86k states/s**.

**Profile again.** `uv run python -m cProfile -s tottime -m keyumi.training.imitate ...`
showed the top entry was now `.item()`, at 3.4 s per 1.5M states. Reading
`loss.item()` after each gradient step forces the CPU to wait until the GPU has
finished everything queued so far, so the CPU sits idle instead of preparing
the next batch. The next entries were the replay buffer's random gather from a
1M-row numpy array, and copying that minibatch to the GPU.

**Fix 2: keep things where they're used.** Sum the loss and agreement *on the
GPU* and read them back only when a progress line is printed. Keep the replay
buffer on the training device, as PPO's update does with a rollout (section
8.6), so each state crosses to the GPU once and minibatches are gathered there.
86k to **95k states/s**.

**Check that nothing changed.** Both fixes reorder work without changing
it: the same random numbers are drawn in the same order. The progress lines
from before and after showed the same clear rates to the decimal (21.2%,
20.2%, 28.0%), which is the cheap proof that the speedup didn't alter
training.

**What's left.** Profiling now shows mostly GPU work: about 5 ms per
gradient step, and one unavoidable wait per round when the CPU copy of the
network takes the new weights. The CPU collects, then the GPU trains, and each
waits for the other. Overlapping them, so the GPU trains on round *n* while the
CPU plays round *n + 1* with weights one round old, is experiment 11 in
section 12.

---

## 9. From PyTorch back into the game

```mermaid
flowchart TD
    Net["ActorCritic in PyTorch<br/>actor + action_head"]
    Walk["ActorCritic.actor_layers()<br/>Linear, Tanh, Linear, Tanh, Linear"]
    Check1{"input size == OBSERVATION_SIZE?<br/>logits == 81?"}
    File[(".kmlp file<br/>header + float32 weights")]
    Load["MlpPolicy::load()<br/>check magic, version, sizes"]
    Check2{"everything matches<br/>this build?"}
    Reject["refuse with a reason<br/>(client falls back to scripted bot)"]
    T["transpose each layer's weights"]
    Act["act(): encode_observation → forward → choose"]
    Dec["decode_action: undo mirror,<br/>bucket → angle"]
    Tick["PlayerInput → simulate_tick"]

    Net --> Walk --> Check1
    Check1 -- yes --> File
    Check1 -- no --> X["export raises an error"]
    File --> Load --> Check2
    Check2 -- no --> Reject
    Check2 -- yes --> T --> Act --> Dec --> Tick
```

Points worth knowing:

- **Only the policy is exported.** The value network is only needed for
  training, so the file contains just the actor layers and the 81-logit head.
- **The format is minimal on purpose** (arch §11): a 4-byte magic `KMLP`, a
  version, the input size, the layer shapes and activations, then raw
  little-endian float32 weights.
- **Validation is strict.** A network trained for a different observation
  layout would otherwise load fine and play confident nonsense. You can see
  this with the old runs in `runs/`:

  ```text
  policy-latest.kmlp: version 1, actions [9, 64, 2, 2, 2], layers 118 -> 256 -> 256 -> 79
  ValueError: unsupported .kmlp version 1 (this build reads version 2; retrain or re-export the policy)
  ```

  That file is from before the observation grew to its current size and the jump
  button was added, so it's correctly refused.
- **Greedy or sampled.** By default the client picks the highest logit in each
  component (`argmax`). With a temperature above zero, `choose()` samples from
  `softmax(logits / temperature)` using a seeded generator. The difficulty
  ladder uses that to make a policy smoothly and reproducibly weaker.
- **Ratings use the exact client code path.** `evaluate.py` rates `.kmlp`
  files through `fill_mlp_actions`, the same forward pass and action choice
  the client runs, so a ladder rating describes the bot a player will
  actually face.

---

## 10. The game client

The client (`client/src/app.hpp`, with a `frame_` method for each scene) is a
classic fixed-timestep game loop. The screen might refresh at 60, 120, or an
uneven rate, but the simulation must
always advance in exact 1/60-second ticks to stay deterministic. An
**accumulator** bridges the two:

```mermaid
flowchart TD
    Frame["New screen frame<br/>frame_seconds = GetFrameTime()"]
    Acc["accumulator += frame_seconds"]
    Loop{"accumulator ≥ 1/60<br/>and fewer than 5 ticks<br/>this frame?"}
    Tick["accumulator -= 1/60<br/>think_monsters()<br/>record inputs for the replay<br/>simulate_tick()<br/>collect FxEvents"]
    Drop["if still ≥ 1/60: drop the debt<br/>(after a long stall)"]
    Fx["feed FxEvents to particles and sound"]
    Draw["draw the current state"]

    Frame --> Acc --> Loop
    Loop -- yes --> Tick --> Loop
    Loop -- no --> Drop --> Fx --> Draw --> Frame
```

- **The 5-tick cap** stops a "spiral of death": if the computer stalls,
  catching up all at once could take long enough to cause another stall.
- **The client hosts the monsters.** It calls `think_monsters` itself and
  passes the result into the four-argument `simulate_tick`, exactly as a
  network host would.
- **Effects are events, not state.** The simulation writes `FxEvent`s ("arrow
  hit here, from this direction") into `state.events`; the client turns them
  into sparks and sounds. The simulation never reads them back, and they're
  left out of the state hash.
- **Replays record only player inputs.** The scripted monster brains are a
  pure function of the state, so playback recomputes the same decisions.
  `build/keyumi_replay replays/*.kreplay` re-simulates every saved replay and
  checks the final state hash, which tells you whether a code change altered
  how old matches play out.

---

## 11. How the tests protect the optimizations

Every optimization in section 8 replaced something simple with something
faster and more complicated. The repo pairs each one with a test that checks
the fast version against the simple one. This is the habit to copy: **"make it
fast" always comes with "prove it gives the same answer".**

| Fast path | Compared against | Test |
| :--- | :--- | :--- |
| A match inside a `BatchSim` | the same match run alone | `test_determinism.cpp`: `batched_and_single_runs_agree` |
| 4 threads | 1 thread, byte for byte | `test_determinism.cpp`: `the_thread_count_does_not_change_a_batch` |
| Worker pool chunking | every index runs exactly once | `test_determinism.cpp`: `the_worker_pool_runs_every_index_exactly_once` |
| `memcpy` snapshot + rollback | a run that never rewound | `test_determinism.cpp`: `rollback_and_resimulate_reaches_the_same_state` |
| `forward_batch` | `forward`, bit for bit | `test_mlp.cpp`: `batched_logits_are_bit_identical_to_single_ones` |
| C++ forward pass | PyTorch and a numpy reimplementation | `test_training.py`: `test_exported_logits_match_torch` |
| C++ greedy actions | PyTorch's greedy actions | `test_training.py`: `test_cpp_policy_plays_what_torch_would_play_greedily` |
| C++ policy on many threads | one thread | `test_training.py`: `test_cpp_policy_plays_the_same_on_any_thread_count` |
| `RolloutNets`' actions, log-probabilities, and values | torch's own, within a small tolerance | `test_training.py`: `test_rollout_nets_play_the_policy` |
| The pool playing its snapshots in C++ | the torch path it replaced | `test_training.py`: `test_the_pool_plays_its_snapshots_as_torch_did` |
| The policy's log-probabilities and entropy | torch's own `Categorical` | `test_training.py`: `test_the_policys_probabilities_are_torchs_categoricals` |
| GAE | a hand computation | `test_training.py`: `test_advantages_match_a_direct_computation` |
| The tick's speed | a 100k steps/s floor | `test_determinism.cpp`: `throughput_is_fast_enough_to_train_on` |

Note the difference between C++ vs C++ checks (exact equality) and C++ vs
PyTorch checks (equal within a small tolerance, plus identical greedy
actions). PyTorch's BLAS sums in its own order, so exact equality with it
isn't possible.

The reference's [Build & test](docs/reference.md#build--test) runs them all. Two ways to
run just the part you are working on:

```bash
build/test_mlp                                          # one C++ binary on its own
uv run pytest tests/python/test_training.py -k cpp_policy   # some of the Python tests
```

---

## 12. Hands-on experiments

Reading only gets you so far. These are small experiments, roughly in order of
difficulty. Run the Python snippets with `uv run python`, which rebuilds the
extension by itself after a change to `core/` or `bindings/`; run
`cmake --build build` before the C++ tests.

### 1. Measure thread scaling yourself

This is the script used for the numbers in section 8:

```python
import time, numpy as np
from keyumi._core import BatchSim, GameConfig, DEFAULT_THREADS

for threads in (1, 2, 4, DEFAULT_THREADS):
    sim = BatchSim(512, GameConfig(), 1, threads)
    rng = np.random.default_rng(0)
    sim.actions[:] = rng.integers(0, [9, 64, 2, 2, 2, 2], size=(512, sim.seats, 6)).astype(np.int32)
    for _ in range(50):
        sim.step()
    start = time.perf_counter()
    for _ in range(400):
        sim.step()
    elapsed = (time.perf_counter() - start) / 400
    print(f"threads={threads}: {elapsed * 1e3:.3f} ms per step, {512 / elapsed / 1e6:.2f}M match-steps/s")
```

Then try `BatchSim(4096, ...)` and `BatchSim(16, ...)`. With very few matches,
does adding threads still help? (Hint: `parallel_for` runs everything inline
when there are no more matches than one grain.)

### 2. Change the grain size

In `core/src/batch_sim.cpp`, change `kMatchGrain` from 8 to 1, then to 128.
Rebuild and rerun experiment 1. You should see the two failure modes from
section 8.4: contention on the shared counter at 1, idle threads at 128.

### 3. Prove the batched kernel is exact, then try to break it

Run `build/test_mlp`. Then in `mlp_policy.cpp`, rewrite `accumulate_block`'s
inner loop to sum the inputs in a different order (for example, process inputs
from last to first). Rebuild and rerun. Which test fails, and why? This is
section 4's "addition isn't associative" showing up for real.

### 4. Try different tile shapes

Change `kRowBlock` (4) and `kOutBlock` (16) at the top of `mlp_policy.cpp`, for
example 8 × 8 or 2 × 32, and time `fill_mlp_actions` with the snippet below.
Too large a tile no longer fits in registers, and the compiler starts moving
sums back and forth to memory ("register spilling"). The tests should pass
with any shape, since the per-output order never changes.

```python
import time, torch
from keyumi._core import BatchSim, GameConfig, MlpPolicy
from keyumi.export import export_policy
from keyumi.policy import ActorCritic

policy = MlpPolicy(str(export_policy(ActorCritic((256, 256)), "/tmp/bench.kmlp")))
for threads in (1, 6):
    sim = BatchSim(512, GameConfig(), 1, threads)
    start = time.perf_counter()
    for _ in range(200):
        sim.fill_mlp_actions(1, policy)
    print(f"threads={threads}: {(time.perf_counter() - start) / 200 * 1e3:.2f} ms")
```

### 5. Find out where a step's time goes

`architecture.md` says observation encoding, not the tick, is most of the cost
per match. Check it: time `sim.step()` against a loop that only calls
`sim.step()` with the observation pointers nulled out. The easiest way is a
small C++ benchmark modeled on `throughput_is_fast_enough_to_train_on` in
`test_determinism.cpp`, passing `nullptr` for `observations` and
`terminal_observations`. Or use Instruments' Time Profiler on a Python script
that runs experiment 1.

### 6. Train a tiny policy and play it

```bash
uv run python -m keyumi.training.train_selfplay --envs 256 --steps 2000000 --name tiny
build/keyumi_client --p1 human --p2 mlp:runs/tiny/policy-latest.kmlp
```

A second try under the same name is refused, since `runs/tiny` already holds
a run: pick another `--name`, or add `--force`.

Watch `selfplay/win_rate` and `selfplay/steps_per_second` in TensorBoard
(`uv run tensorboard --logdir runs/tiny/tb`). Then rerun with `--device cpu` and
compare steps per second, to see section 8.6a for yourself.

### 7. Add a config knob

Add one line to `KEYUMI_PLAYER_FIELDS` in `config.hpp`, use it somewhere in
`movement.cpp`, rebuild, and check that it appears as a Python property
(`GameConfig().your_field`) and can be set from a mode file. Then run
`build/keyumi_dump_config > config/ruleset.toml` as arch §14 describes. That's
the X-macro pattern from section 3 in action.

### 8. Train a partner in fifteen minutes

```bash
uv run python -m keyumi.training.recipes partner --list       # the two commands it runs
uv run python -m keyumi.training.recipes partner --runs runs/mine
uv run python -m keyumi.training.evaluate wins scripted:1.0 runs/mine/partner-bc/policy-latest.kmlp \
    runs/mine/partner/policy-*.kmlp --config campaign --seat 2
```

Watch "agrees on" climb in the imitation log, then see how far PPO carries it.
Rerun the imitation with `--teacher-share 1.0 --teacher-until 1e9` (pure
behaviour cloning) and compare: that's distribution shift, measured.

### 9. See the noise for yourself

Score one partner on five seed sets:

```bash
for s in 1000 2000 3000 4000 5000; do
  uv run python -m keyumi.training.evaluate wins ladder:Mythic:partner --config campaign --seat 2 --seed $s
done
```

How far apart are the totals? Now score every checkpoint of a run on one seed
set, pick the best, and score that one on a fresh set. How much of its lead
survives?

### 10. Change the rules and see who copes

Copy `config/` somewhere, change one thing (a jump twice as high, arrows half
as fast, monsters twice as tough), and compare the shipped partner against the
scripted bot on the copy's missions:

```bash
cp -r config /tmp/variant && $EDITOR /tmp/variant/ruleset.toml
uv run python -m keyumi.training.evaluate wins scripted:1.0 ladder:Mythic:partner \
    --config /tmp/variant/campaign/*.toml --seat 2
```

Does the trained partner's lead survive the change? At what size of change
does it stop surviving?

### 11. Overlap the CPU and the GPU (advanced)

Section 8.9 ended with the CPU and GPU taking turns. In `imitate.py`, start the
gradient steps for one round, and while the GPU runs them (its work is queued
asynchronously) let the CPU play the next round with the previous weights.
Update the CPU actor's weights only at the start of each round. (PPO already
does this when given `--overlap`: `PPO.learn` in `ppo.py` is a worked
answer.) Measure the states per second before and after. Does a policy one
round stale change what the network learns? (Check the "agrees on" numbers, and an `evaluate wins`
score, against a run without the overlap.)

### 12. Run a speedrun bracket

```bash
uv run python -m keyumi.training.trials scripted:0.6 scripted:0.9 scripted:1.0 \
    bots/speedrunner.kmlp bots/speedrunner.kmlp@t1.0 --runs 64 --bracket
```

Who wins, played greedily or sampled? Train your own runner with
`recipes speedrunner --runs runs/mine`, change one thing in its steps (the
time penalty, the width, the steps), and enter it.

---

## 13. Glossary

| Term | Meaning |
| :--- | :--- |
| **Action / action space** | What the agent chooses each step; here 6 discrete choices (`MultiDiscrete`) |
| **Advantage** | How much better an action turned out than the value function expected |
| **Allocation** | Asking the system for memory at runtime (`new`, `malloc`, a growing `vector`); slow in hot loops |
| **Atomic** | A variable that threads can update without a lock, like `next_.fetch_add(8)` |
| **Auto-reset** | A finished match restarting inside the same `step()` call |
| **Behaviour cloning** | Training a network to copy an expert's recorded actions, like a classification problem |
| **Binary radians** | Angles stored as `uint16`, 65536 to a full turn |
| **BLAS** | A standard, heavily tuned library for matrix math, used by PyTorch |
| **Checkpoint** | A saved copy of the network during training; neighbouring ones can differ more than you'd think |
| **Condition variable** | Lets a thread sleep until another thread signals it |
| **DAgger** | Dataset Aggregation: the network plays, the expert labels the states it reached, the network learns from those |
| **Determinism** | Same inputs always give bit-identical outputs |
| **Distribution shift** | A network meeting states unlike its training data, such as the ones its own mistakes lead to |
| **Episode** | One match from start to finish |
| **Expert / teacher** | The player being imitated; here the scripted bot |
| **Fine-tuning** | Continuing to train an already-trained network, usually with a lower learning rate |
| **Fixed point (Q16.16)** | A fraction stored as an integer, scaled by 65536 |
| **FMA / FP contraction** | Fusing `a*b+c` into one instruction; changes rounding, disabled here |
| **GAE** | Generalized Advantage Estimation, how PPO computes advantages |
| **GIL** | Python's Global Interpreter Lock; only one thread runs Python at a time |
| **GPU sync** | The CPU waiting for queued GPU work to finish, forced by reading a result back (`.item()`) |
| **Grain** | How many items one thread takes from the work queue at once |
| **Held-out** | Data, such as missions, kept out of training to test how well a policy generalizes |
| **Logits** | The network's raw scores before softmax; 81 of them here |
| **MLP** | Multi-layer perceptron: a stack of dense layers with activations |
| **Observation** | The numbers the agent sees; `OBSERVATION_SIZE` floats here |
| **POD / trivially copyable** | A struct that can be copied byte by byte with `memcpy` |
| **Policy** | The network that maps observations to actions |
| **PPO** | Proximal Policy Optimization, the RL algorithm used |
| **pybind11** | A C++ library for exposing C++ code to Python |
| **Register tiling** | Computing a small block of outputs kept in CPU registers so loaded data is reused |
| **Reward shaping** | Small extra rewards that guide early learning |
| **Rollback** | Rewinding to a snapshot and re-simulating with corrected inputs |
| **Rollout** | A batch of experience collected before an update; 65,536 steps here |
| **Self-play** | Training an agent against copies of itself |
| **SIMD** | One instruction operating on several values at once |
| **Snapshot (opponent)** | A frozen copy of the learner kept in the opponent pool |
| **Tick** | One 1/60-second step of the simulation |
| **Value function** | A network predicting future reward from a state |
| **Warm start** | Starting training from an existing network instead of random weights |
| **X-macro** | A macro list expanded several ways to generate repetitive code |
| **Zero-copy** | Sharing memory between C++ and Python instead of copying it |
