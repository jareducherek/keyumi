# Checks for a person

Last checked against the code: 2026-11-19. Build first with the reference's
[Build & test](docs/reference.md#build--test).

The game is side-on now, with one-hit kills, arrows that have to be picked
up, catches, stomps, chests, and TowerFall's modes (see [docs/reference.md](docs/reference.md)); the
checks below are for that game.

## Start here: ten minutes with the new game

1. `build/keyumi_client`, Local play, then Enter on the join screen. The
   page opens on Last one standing; under it, Arena, Players, First to,
   Variant, and Bots change with left and right.
2. Bots: Adept, then Start: a duel. Catch an arrow by dashing into it, stomp a head,
   shoot back at a shot to knock it down, open a chest.
3. Variant: Wings, then Players: 4 on Crossroads; with a gamepad, back to who's playing, A to join, and Start.
4. Mode: Headhunters, then Trials (Arena picks among ten trial maps),
   then Survival.
5. Mode: Campaign, Mission 5, once 4 is cleared, ends with a rival archer,
   masked, in a shadowy violet.
6. Bots: Mythic, then Start: the strongest trained policy (rated under
   earlier rules, so the game calls it rated under a different ruleset).

The detailed checks follow.

What the agent cannot judge or reach on its own: how the game feels, real
hardware, real networks, and anything published. Each check says what to run
and what to look for. Tick it when it passes; when it does not, write what
happened under it, and the next run picks it up from here.

## Feel

- [ ] **Tuning the feel in the sandbox.** `build/keyumi_client --mode sandbox
  --p1 human --p2 idle`, then Tab. Drag or step the sliders (Shift for five
  steps, Delete puts one back), Tab to play, Tab again. Try the game speed
  at 1.15x and 1.3x for whether it wants a quicker pace, then find the same
  snap with dash, jump, and gravity instead. Save, quit, and reopen the
  sandbox: the tuning should still be there. When it feels right, copy the
  `[players]` lines of `tuning.toml` (beside the settings file) into `config/ruleset.toml`, and
  any gravity it notes into the maps.

- [ ] **Side-on movement.** `build/keyumi_client --mode duel --p1 human --p2 bot`.
  Does it feel like TowerFall? Running should start and stop sharply; a held
  jump should hang a moment at the top; down while falling should drop you
  fast; pushing into a wall while falling should slide; jump against a wall
  to kick off it, which gives the air dash back; in the air, jump again, then
  dash up as a third. The numbers are in
  `config/ruleset.toml` under `[players]`: `move_accel`, `move_friction`,
  `jump_speed`, `apex_speed`, `apex_gravity_scale`, `fast_fall_scale`,
  `fast_fall_speed`, `air_jumps`, `wall_slide_speed`, `wall_jump_speed`,
  `wall_jump_push`, `wall_jump_lockout`, `wall_jump_dash`, `dash_speed`, and
  `terminal_speed` under the map's
  `[gravity]`.

- [ ] **Jumping.** `build/keyumi_client --mode duel --p1 human --p2 bot`.
  Jumps should forgive a late press off a ledge and an early press before
  landing; a tap should hop and a hold should jump fully. If it feels floaty
  or stiff: `jump_speed`, `jump_cut`, `fall_gravity_scale`, and
  `coyote_time` under `[players]` in `config/ruleset.toml`.
- [ ] **Dash-jump and quick shots.** The same duel. Dash along the floor and
  jump within a few frames: you should kick off in a puff of dust, higher and
  faster than a late jump out of the dash, and it should feel worth timing.
  Tap shoot: the arrow should leave at once, and mashing it should space the
  shots out a little. Tune `dash_jump_window`, `dash_jump_lift`,
  `dash_jump_carry`, and `bow_cooldown` in the sandbox.
- [ ] **Arrows and catches.** The same duel. Shoot all your arrows: they
  should stick in walls and floors and be easy to see and pick up by
  walking over them, and a fallen player's quiver should spill where they
  fell. Dash into an arrow just as it reaches you: it should be caught
  (CATCH called out) often enough to be worth trying and rarely by luck.
  The window is `dash_catch` frames, and the dash's untouchable start is
  `dash_invulnerable`.
- [ ] **Arrows meeting.** A duel against a bot: shoot back at a shot coming
  at you. The two should spark, clink, and drop where you can pick them
  up. Does it happen often enough to be a skill, or so often that the bow
  feels weak against the sword? `arrow_clash = false` under `[match]` turns
  it off.
- [ ] **Kills.** Any mode against a bot. One hit ends a player: the body is
  knocked along the blow with the arrow in it, with a short pause and a
  shake; a stomp should feel like one. Does it land hard without feeling
  sticky? The pause lengths are in `client/src/vfx.cpp` (`hold`).
- [ ] **The final blow.** Win a round against a bot. The kill should slow
  to a crawl and close in on the two of you for about a second. Too long,
  too slow, or too close? The numbers are `kFinalBlowSeconds` in
  `client/src/app.hpp`, the 0.2 time scale in `client/src/app_match.cpp`,
  and the 0.6 zoom in `client/src/renderer.cpp`, which rounds it to whole
  multiples of the art's scale.
- [ ] **Smooth motion.** On the MacBook's 120 Hz display, players and arrows
  should glide rather than step every other frame, in a match and in a
  replay (Watch, Replays), at 1x and at slower speeds.

- [ ] **Campaign difficulty (the quest).** Local play, Mode:
  Campaign, with Players 1 (alone) and 2 (a bot partner). One hit ends you, monsters come through portals, a
  fallen partner is back when the stage is cleared, and a wipe starts the
  mission again at once. The first five should be cleared in a try or two;
  from six on each should take a few; the Gauntlet and the Warlord (six hits,
  a charge, a roar that calls grunts) should be a real fight. Note any
  mission that is a wall or a walk-over, and whether the slow quiver refill
  (`bow_regen = 240` in each mission file) feels right or should go. The
  waves are in `config/campaign/NN_name.toml`, and
  `build/keyumi_balance --skill 0.6 config/campaign/NN_name.toml` shows how
  bots fare after a change.
- [ ] **Treasure chests.** `build/keyumi_client --mode duel --p1 human --p2 idle`.
  About seven seconds in a pair of chests drops in and lands. Walk into one:
  it should open in a spray of light with what it held popping out as its
  icon (arrows, a shield, wings, ricochet or bomb arrows), and a quiver's
  three arrows should fan up and fall where they can be picked up. Is the
  chest easy to spot, and is opening one satisfying? Shares are in `spawn_pickups` in
  `core/src/combat.cpp`; timing is `pickup_interval` and `pickup_lifetime`.
- [ ] **Modes and the match setup.** Menu: change the Mode, then
  the Arena, Players, and Variant rows under it with left and right, and
  play each of Last one standing (try 4 players on Crossroads), Headhunters,
  Team deathmatch, and Survival against bots. Does each start as the rows
  say? In headhunters, is coming back a second and a half after falling
  right, and can you tell where you came back? Survival should last a minute
  or two for a good player alone; bots fall to its archers in about 20
  seconds. Waves are in `config/modes/horde.toml`; headhunters is
  `kills_to_win` and `respawn_time` in `config/modes/headhunters.toml`.
- [ ] **Rivals (the quest's bosses).** Campaign missions 5, 10, and 14, alone
  and with a bot partner. The last stage of each ends with a rival archer,
  masked and in a shadowy violet of its own, announced as it comes in through
  an entrance: mission 5's throws bomb arrows, mission 10's ricochets, and
  mission 14's champion flies and is a policy trained as a rival
  (`bots/rivals/champion.kmlp`) rather than the scripted bot. Does each feel
  like a boss you have to outplay, fair but dangerous? Is the trained
  champion more fun, or less, than the scripted rivals? `rival_*` is in each
  mission file, and `rival = "mlp:..."` in `config/campaign.toml`.
- [ ] **Platforming missions with a bot ally.** Missions 9, 11, and 12 have
  ledges, and the ally now climbs, drops through ledges, and follows gravity
  when it turns. Does it keep up and help, or get in the way? An ally with
  a clear shot stays put and shoots, and it never climbs after bats or imps.

- [ ] **A trained ally.** Champion to Mythic, as the Partner in the
  Campaign and in Survival, are partners trained beside monsters
  rather than the scripted bot. They clear a little more often than the
  scripted ally did. Do they feel like a teammate: do they keep out of your line of
  fire, follow you between ledges, and not hog the kills? Missions 6 and 7,
  where they are strongest, then 11 and 13, where they are weakest.
- [ ] **The new menu.** Local play: the join screen first (you are in
  already; a gamepad joins with A), then the mode. Is it clear who plays and
  what? Change the arena, players, and bots on one mode, move the mode right
  and back: everything should be as you left it. Quit and start again: the
  menu should open on that mode, still set up the same. With three joined,
  a two-seat mode should say so rather than start. Online: host a lobby; the
  mode, mission, and bots are set up beside the players, and a guest sees
  them change. The campaign should play online too.
- [ ] **The end of a run, at a glance.** Clear a trial a few times: does the
  card say your time, how it compares with your best, and where it stands,
  before you have to look for it? Do the splits on the clock help, or
  distract? Then a mission and a Survival run.
- [ ] **A board in two presses.** Hiscores (title page): find your best on
  Spire, then mission 7 for two, then Survival alone. Is it quick? Enter on a
  time plays its replay.
- [ ] **The ghost.** Clear a trial, then run it again: your best plays
  alongside, faint. Does it help you find time? (Settings, "Ghost of your
  best", turns it off.)
- [ ] **Replays.** The Replays screen says what each run was and its time;
  narrow it to Trials, star one (S), open its board (Tab). Settings,
  "Replays kept", says how much the folder uses.
- [ ] **The speedrunner.** Local play, Mode: Trials, each Arena (ten),
  Hiscores: the board for that arena opens; on its Bots tab, watch the
  trained runner's best replay — a run that clears in a few seconds. Does it
  look like a run worth chasing? Then beat it. No board should show the
  same bot twice.
- [ ] **The trained tiers.** Play, Bots: Champion, Hero, Legend, and Mythic
  are policies trained by self-play; when rated, the top ones beat every
  scripted tier in nearly every game. The ladder was rated under earlier
  rules and has not been rebuilt, so the game marks every tier as rated
  under a different ruleset, and the ratings may no longer hold. Do they
  play like people, or like a machine exploiting something (camping a spot,
  a pattern that never changes)? Are they fun to lose to, and beatable with
  practice? Try them on a few
  arenas (they trained on all the duel arenas, and are weakest on Pinwheel
  and Drawbridge), then with Players at 4 and in Team deathmatch, where each
  plays a policy trained for lobbies or for teams.
- [ ] **Rebinding keys.** Settings, Controls: pick an action, press a key
  (or a mouse button). It should take effect at once in a match, swap with
  any action that had that key, and still be there after quitting and
  starting again. "Reset to defaults" puts the seat back.

- [ ] **Colour-blind seats.** Settings: turn on "Colour-blind seat colours"
  and "Seat shapes", then play `--mode ffa4` with bots. Ideally with
  someone colour-blind, or a colour-blindness filter: can every seat be told
  apart on the field and in the HUD? Then, on the join screen, step each
  player through the five outfits (up and down) and twelve colours (left and
  right): is every look easy to find again in a crowd, and does a rival
  still read as a rival?

## Hardware

- [ ] **A controller.** Plug one in. The menu, lobby, and pause menu should
  work from it (d-pad or stick, A, B, Start); Local play opened
  with A should seat the pad as player 1, and another pad should join with A.
  Unplug it mid-match: the match should hold with CONTROLLER N DISCONNECTED
  until A on a controller takes the seat again.
- [ ] **A big screen.** On a 4K monitor, menus and the HUD should be large
  enough to read, and the art crisp (it is scaled by whole multiples); note
  whether the arrow pips over players, the shield bubbles, and the chests are
  too small.
- [ ] **Audio.** `--mode brawl8` with bots, and `--mode horde`. Hits, parries,
  and deaths should cut through; shots and steps should not pile into noise.
  The placeholder music should cross from the menu's loop to a match's, and
  to the boss loop when a rival or the Warlord comes in, ducking under the
  stingers; Settings has the music's and the effects' shares. Does any cue
  grate after an hour?
  A track is replaced by a file over it, or by pointing `assets/sounds.toml`
  at another.

## Network

- [ ] **The lobby, match after match.** Two clients: `build/keyumi_client --host`
  and `build/keyumi_client --join 127.0.0.1` (or `--join lan` from another
  machine). The host picks the arena, players, and variant on the menu before
  hosting, changes the mode with left and right, starts, plays to
  the results, rematches with Enter, goes back to the lobby with Esc, picks
  another mode, and starts again. A third client joining mid-match should
  wait for the next one. In the lobby: a guest presses Enter to say it is
  ready or not (the host cannot start until every guest is ready), left and
  right on its seat row to ask for a seat (in `teams_2v2` that picks a
  team), and left and right on the outfit and colour rows to change its
  look; the host presses Delete twice on a guest to remove them, and C to
  copy the address friends join at; starting counts down three seconds on
  every screen, and the host's Enter calls it off. Quit a guest: the host
  should see it go at once, not after a silence. A client built from another
  commit that plays differently should be refused with both versions named.
- [ ] **Join by address.** Menu, Online, "Join by address": type the host's
  address (letters, digits, dots, colons; Cmd+V pastes; Backspace deletes)
  and press Enter. Next time it should be listed under the field.
- [ ] **Across a real network.** The same between two machines on Wi-Fi: does
  the input delay feel acceptable? The footer shows the round trip, and F1
  adds how many frames it is predicting and how many rollbacks it has
  made.

## Published

- [ ] **CI.** Push `main` and watch the first run of `.github/workflows/ci.yml`.
  Windows has never compiled this code, so failures there are expected; paste
  them here.
- [ ] **The packages.** From a CI run's artifacts, unzip the Windows zip
  (`Keyumi-<version>-<commit>-Windows.zip`) on a Windows machine and run
  `keyumi_client.exe`, and unzip the macOS one on a Mac (right-click, Open,
  the first time, since it is not signed), ideally one on an older macOS
  than the build machine's, since the macOS zip is built for macOS 11 on.
  Both should open on the title screen with the art, show the version and
  commit on the menu, and play the campaign with no checkout anywhere.
- [ ] **The release workflow.** `.github/workflows/release.yml` makes a
  draft release from a pushed tag named for the `VERSION` file (`v0.2.0`),
  and has never been run. Push one (on a fork first, say) and check the
  draft holds the macOS and Linux zips, named for the version, and that the
  macOS one opens as above. Windows joins it once its build is brought up.
