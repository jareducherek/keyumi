// The scenes the session opens, each made here and kept private to the file
// that has its code, so a change to one screen's header rebuilds that file
// alone rather than everything that knows the session.

#pragma once

#include <memory>
#include <string>

#include "scene.hpp"

namespace keyumi::client {

struct App;

// app_menu.cpp: the menu, whose page says which, and the local join screen.
std::unique_ptr<Scene> make_menu_scene(App& app);
// With `keep`, everyone who had joined is still in.
std::unique_ptr<Scene> make_join_scene(App& app, bool keep);

// app_online.cpp: the lobby, from searching for hosts through to its matches.
std::unique_ptr<Scene> make_lobby_scene(App& app);

// app_match.cpp: a match in play, local or online; `with_menu` opens it
// with its pause menu up.
std::unique_ptr<Scene> make_match_scene(App& app, bool with_menu = false);

// app_browse.cpp: the scenes for looking around. A replay that is the whole
// session ends it when it ends, with --quit-at-end.
std::unique_ptr<Scene> make_replay_scene(App& app, bool whole_session);
std::unique_ptr<Scene> make_replays_scene(App& app);
std::unique_ptr<Scene> make_hiscores_scene(App& app, const std::string& board, bool page);
std::unique_ptr<Scene> make_maps_scene(App& app, const std::string& pick);
std::unique_ptr<Scene> make_viewer_scene(App& app, const std::string& pick);

// app_panels.cpp: the panels over a scene.
std::unique_ptr<Scene> make_pause_panel(App& app);
// The settings, from the menu or the pause menu, and their controls page,
// which is a panel of its own over them.
std::unique_ptr<Scene> make_settings_panel(App& app);
std::unique_ptr<Scene> make_controls_panel(App& app);
// How to play: over the menu it hides the menu's rows; over a match, the
// match shows under it.
std::unique_ptr<Scene> make_help_panel(App& app);
std::unique_ptr<Scene> make_address_panel(App& app);
std::unique_ptr<Scene> make_tuning_panel(App& app);
// What went wrong online, with Try again and Back.
std::unique_ptr<Scene> make_failure_panel(App& app, const std::string& title, const std::string& problem);

}  // namespace keyumi::client
