# The solo lab's numbers

Every number the solo lab shows comes from one kind of row, and everything
else is drawn from those rows, so a person reading `dashboard.html` and an
agent reading `summary.json` never see different numbers. The code is
`python/keyumi/training/metrics.py`; the score and the pars are in
`report.py`; the judge is in `lab.py`. All three are the measuring stick, and
no experiment edits them.

## What is measured

The bot plays **alone**: a party of one, as P1, with a mission's rival in the
second seat, played as the client plays it. A game has no retries, so a clear
is a first-try clear, and no game runs past 10 minutes. There are 17 pieces
of content: the 15 campaign missions and Co-op stages, which are the 16
**courses**, and Survival.

| Number | What it is |
| :--- | :--- |
| clear | The share of a course's games cleared, with its Wilson 95% interval (`low`, `high`) |
| speed | `min(1, par / median clear time)` for one course; 0 if it never clears, 1 if the course has no par yet |
| score | `100 * mean over the 16 courses of clear * (0.8 + 0.2 * speed)`: clearing dominates, and speed separates bots that clear equally |
| survival | The median time lasted in Survival (at most 10 minutes) and its clear share, beside the score rather than in it |

A course's **par** is in `bots/mission_pars.toml`: the fastest median clear
any bot alone has posted from at least 8 clears, written by
`report missions --party 1 BOTS --calibrate-pars`, which only ever makes a
par faster. The lab never writes it. A course without a par counts at full
speed until one is set. Pars are read when a score is computed, so a page
drawn after a recalibration rescores its whole history the same way.

## The seeds

| Name | Seed | Games | Used for |
| :--- | ---: | ---: | :--- |
| eval | 2000 | 32 a course | `train_selfplay --eval-every`, and at every probe milestone; picks a run's best checkpoint |
| probe | 4100 | 4 a course, recorded | `train_selfplay --probe-at`, the replays and behaviour |
| A | 3000 | 64 a course | the judge, and `report missions`' default seed |
| B | 5000 | 64 a course | the judge |
| C | 7000 | 64 a course | the holdout, played only when a candidate passes A and B |

A checkpoint is picked on the eval games and judged on others. When the lab
started, the scripted bot at 1.0 scored 29.2, 27.5, and 24.7 on A, B, and C,
and the first champion (the `solo` recipe from scratch) 39.7, 38.9, and 38.4,
so two seed sets differ by one to three points. A candidate and the champion
play the same games, which takes most of that noise out of the difference
between them.

## `RUN/metrics.jsonl`

One JSON object a line, one line for each course at each measurement. A step
measured twice keeps its last rows.

| Field | Type | Meaning |
| :--- | :--- | :--- |
| `schema` | int | 1 |
| `kind` | str | `eval` or `probe` |
| `steps` | int | the training step the policy was taken at |
| `when`, `commit` | str | when it was played, and the checkout's commit (`-dirty` with changes) |
| `bot`, `policy`, `seed` | str, str, int | the bot's label, its file, the seed its games started from |
| `course`, `title`, `survival` | str, str, bool | `01_first_blood` ... `15_the_warlord`, `survival`, `coop_stages` |
| `games`, `cleared`, `clear_rate`, `low`, `high` | | how many were played and cleared, the share, its 95% interval |
| `median_clear_s`, `p90_clear_s` | float or null | the median and 90th percentile seconds to clear, over the games cleared |
| `median_s`, `p25_s`, `p75_s` | float | seconds every game lasted, cleared or not |
| `failed_stages` | float or null | the mean stages a failed game cleared |
| `stage_count`, `stage_split_s`, `stage_reached` | int, list, list | the median seconds each stage took, over the games that cleared it, and the share that cleared each |
| `deaths`, `deaths_by_cause`, `deaths_by_stage` | int, dict, dict | every death; by what dealt it (a monster kind, `rival`, `own arrow`, `hazard`) and by stage, from 1 |
| `kills`, `timeouts` | float, int | the party's kills a game, and games that outlasted 10 minutes |

A probe row adds:

| Field | Meaning |
| :--- | :--- |
| `behaviour.idle`, `behaviour.moving` | the share of frames with nothing held, and with a direction held |
| `behaviour.held`, `behaviour.presses_per_min` | for swing, shoot, dash, and jump: the share of frames held, and presses a minute |
| `behaviour.airborne`, `behaviour.speed` | the share of samples off the ground, and the mean speed in units a second |
| `behaviour.skills` | stomps, catches, parries, dash-jumps, and near misses a game |
| `heatmap` | `grid` [columns, rows] over the arena, `every` (ticks between samples), and `stages`: for each stage, sparse `[row, column, samples]` cells, row 0 at the top |
| `games_played` | for each game: its `replay` under `RUN/probes/STEPS/`, whether it `won`, and `seconds` |

`RUN/probes/COURSE.playlist.toml` lists one course's probe games at every
milestone in step order, for `keyumi_client --playlist`.

## `RUN/summary.json`

What an agent reads first about one run. Drawn from the eval rows, or the
probe rows when a run has no evals.

| Field | Meaning |
| :--- | :--- |
| `run`, `path`, `measured_by` | the run, its folder, and whether `eval` or `probe` rows made the numbers |
| `latest_step`, `score`, `clear`, `speed`, `survival_s`, `survival_clear` | the headline at the latest complete measurement |
| `history` | each complete measurement: `steps` and the same five numbers |
| `milestones` | the steps with probes |
| `courses` | each course at the latest step: `clear`, `low`, `high`, `games`, `median_clear_s`, `p90_clear_s`, `median_s`, `speed`, `stage_reached`, `deaths_by_cause` |
| `champion` | the champion's `label`, `source`, `promoted`, `commit`, and `scores` by seed set |
| `vs_champion` | `score` and `clear` differences, and each course's clear difference, against the champion on the same seeds (`seeds`) |
| `comparison` | after `report run` or a lab experiment: `scores` by seed set for the candidate and the bot it was judged against, `verdict`, `reason`, `course_changes` |
| `flags` | factual alerts, listed below |

The flags, each a sentence:

- a course whose clear share fell 15 points or more below its best earlier measurement
- a cause taking half or more of a course's deaths, given at least five deaths and two causes
- a stage that a quarter or more of games clear, followed by one that none clear
- the courses never cleared
- a score that has not passed its best in the last three measurements
- where the score stands against the champion's

## `runs/lab/`

| File | What it holds |
| :--- | :--- |
| `summary.json` | `champion` (its scores and each course's clear on A and B together), `baseline_score`, `experiments`, `verdicts` counted, the `recent` six, `budget` (`minutes`, `used_minutes`, `left_minutes`), `stop` (whether the stop condition is met), and `flags` |
| `experiments.jsonl` | one row an experiment: `name`, `hypothesis`, `recipe`, `flags`, `branch`, `commit`, `started`, `minutes`, `run`, `candidate`, `scores` by seed set, `score` and `champion_score` (the means over A and B), `delta`, `verdict` (`promoted`, `confirmed`, `noise`, `rejected`, or `failed`), and `reason` |
| `baseline.json` | what `lab baseline` measured of the field |
| `night.json` | when the night's budget started, and how long it is |
| `logs/` | each experiment's training and test output |
| `NAME/` | each experiment's run, with its own dashboard |

The champion is in `bots/solo/`: `champion.kmlp`, `champion.pt` to carry it
on from (40 MB, so git ignores it), and `champion.toml`, which holds where it came from and its results
by seed set (`eval`, `A`, `B`, `C`), so a judge can compare a candidate with
it even when its file no longer loads.
