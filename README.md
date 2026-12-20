# Keyumi

A side-on arena archery game in the manner of TowerFall: Ascension, with a
deterministic C++ simulation, rollback netcode, and bots trained by
reinforcement learning.

![Two archers in a Headhunters match](docs/images/screenshot.png)

Small rooms wrap every way: fall through a gap in the floor and you drop in
through the roof. One hit kills. You carry a few arrows, and they don't come
back by themselves: they stick where they land and have to be picked up, or
caught out of the air with a well-timed dash. Double-jump, dash any of eight
ways, wall-jump, stomp on heads, and open the chests that drop in for shields,
wings, and ricochet or bomb arrows.

## Quick start

On a Mac with [Homebrew](https://brew.sh):

```bash
brew install cmake ninja raylib
cmake -S . -B build -G Ninja && cmake --build build
build/keyumi_client
```

Linux builds from source too (it fetches and builds raylib when none is
installed). Windows has not been tried yet. The full build, test, and
packaging steps are in [Build & test](docs/reference.md#build--test).

## Playing

Everyone at the machine joins on the join screen with a keyboard or a gamepad,
and bots take the seats nobody does.

| | Mouse and keyboard | Gamepad |
| :--- | :--- | :--- |
| Move | WASD | left stick |
| Aim | mouse | right stick |
| Jump | Space | A |
| Dash | Left Shift | B |
| Shoot | right click | LB |
| Menu | Esc | Start |

A second keyboard seat plays on the arrow keys, and every key can be rebound
in Settings. The [reference](docs/reference.md#controls) has the rest.

## Modes

- **Versus:** Last one standing, Headhunters, and Team deathmatch on any
  versus arena, with variants such as shields on, bomb arrows, and wings.
- **Campaign:** fifteen missions where monsters come through portals, three
  of them ending with a rival archer who plays as you do, before the Warlord.
- **Survival:** overlapping waves for as long as you last.
- **Trials:** eight targets against the clock, on any of ten arenas.
- **Online:** a LAN lobby (`build/keyumi_client --host`, then `--join`),
  played over rollback netcode.

Every match is saved as a replay you can scrub through, with a timeline of its
moments: kills, stomps, catches, near misses.

## The bots

Bots fill any empty seat, from scripted Novice to Master, and four trained
tiers above them: Champion, Hero, Legend, and Mythic. The trained bots start
by copying the scripted bot and then improve by self-play with PPO, all in
this repository: the simulation is batched C++ behind a Python environment, so
training runs on one machine. The bot that plays missions alone is improved by
an experiment loop that judges every change against the current champion on
fixed seeds ([docs/metrics.md](docs/metrics.md)). The trials have a further
tier, the Champion speedrunner: a specialist policy a stage, each carried on
from the Speedrunner's weights on that stage alone, whose best runs head the
trial hiscores boards (`python -m keyumi.training.specialists` remakes them).

```bash
uv sync --extra dev --extra train   # Python 3.11+ and uv
uv run pytest                       # the Python suite
uv run python -m keyumi.training.recipes --list   # how every shipped bot is made
```

## Documentation

| Document | What it covers |
| :--- | :--- |
| [docs/reference.md](docs/reference.md) | The full manual: every client flag, mode file, level and monster format, and the replay, balance, training, art, and sound tools |
| [architecture.md](architecture.md) | Every rule, file format, and design decision, with the reasons behind them |
| [guide.md](guide.md) | A tutorial through the code for someone learning C++ and fast reinforcement learning from it |
| [docs/metrics.md](docs/metrics.md) | How the solo bot is measured |
| [checks.md](checks.md) | What still has to be judged by hand |

## License

[MIT](LICENSE)
