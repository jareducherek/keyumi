// The scenes for looking around: hiscores, replays and their playback, maps, and sprites.

#include "app.hpp"
#include "hiscore_screen.hpp"
#include "map_browser.hpp"
#include "paths.hpp"
#include "playback.hpp"
#include "renderer.hpp"
#include "replay_browser.hpp"
#include "scenes.hpp"
#include "ui.hpp"
#include "keyumi/config_io.hpp"
#include "viewer.hpp"

namespace keyumi::client {

namespace {

// Opens `path` to play, over the scene that asked; false, saying why on the
// status line, when it will not play.
bool watch_replay(App& app, SceneStack& stack, const std::string& path) {
    std::string error;
    if (!app.playback->open(path, error)) {
        app.services.status.say("can't play it: " + error, 4.0);
        return false;
    }
    app.services.vfx.clear();
    stack.push(make_replay_scene(app, false));
    return true;
}

// ---- Hiscores --------------------------------------------------------------------

class HiscoresScene final : public Scene {
public:
    HiscoresScene(App& app, const std::string& board, bool page) : app_(app), services_(app.services) {
        screen_.open(app.all_boards(), board, page);
    }

    [[nodiscard]] SceneKind kind() const override { return SceneKind::Hiscores; }
    void update() override {
        const HiscoreScreen::Result result = screen_.update(services_.nav, services_.run_log);
        if (result == HiscoreScreen::Result::Back) {
            scenes().pop();
            return;
        }
        if (result == HiscoreScreen::Result::Play && watch_replay(app_, scenes(), screen_.chosen())) return;
        services_.vfx.update(services_.frame_seconds);
    }
    void draw() override {
        app_.draw_menu_screen(false);
        begin_ui();
        screen_.draw(services_.run_log, services_.status.shown());
        end_ui();
    }

private:
    App& app_;
    Services& services_;
    HiscoreScreen screen_;
};

// ---- The replays folder ------------------------------------------------------------

class ReplaysScene final : public Scene {
public:
    explicit ReplaysScene(App& app) : app_(app), services_(app.services) { open(); }

    [[nodiscard]] SceneKind kind() const override { return SceneKind::Replays; }
    void update() override;
    void draw() override {
        const RenderContext context{&services_.sprites, &services_.vfx, {}, app_.theme_now()};
        draw_scene(app_.match.backdrop, app_.config, app_.view, context, false);
        begin_ui();
        browser_.draw(services_.status.shown());
        end_ui();
    }
    // Back from a replay or a board: the folder as it is now, the choice kept.
    void resumed() override { open(); }

private:
    void open() { browser_.open(replays_directory(), &services_.run_log, app_.replay_budget_bytes()); }

    App& app_;
    Services& services_;
    ReplayBrowser browser_;
};

void ReplaysScene::update() {
    const ReplayBrowser::Result result = browser_.update(services_.nav);
    // Replays deleted here come off the session's count of the folder.
    if (!app_.replays_trim.valid()) app_.replays_used = browser_.usage();
    switch (result) {
        case ReplayBrowser::Result::Back: scenes().pop(); break;
        case ReplayBrowser::Result::Board: scenes().push(make_hiscores_scene(app_, browser_.board(), true)); break;
        case ReplayBrowser::Result::Play: watch_replay(app_, scenes(), browser_.chosen()); break;
        case ReplayBrowser::Result::Stay: break;
    }
}

// ---- A replay ------------------------------------------------------------------

class ReplayScene final : public Scene {
public:
    ReplayScene(App& app, bool whole_session) : app_(app), services_(app.services), whole_session_(whole_session) {}

    [[nodiscard]] SceneKind kind() const override { return SceneKind::Replay; }
    [[nodiscard]] bool menu_sounds() const override { return false; }
    void update() override;
    void draw() override;

private:
    // A replay keeps no looks, so its seats wear their own, and its rivals
    // are its rules' rivals, whatever the menu's mode has.
    [[nodiscard]] Presentation presented() const {
        return Presentation::of(app_.playback->config(), default_looks(), session_presentation());
    }

    App& app_;
    Services& services_;
    // Opened with --replay, it is the whole session, and --quit-at-end ends it.
    bool whole_session_ = false;
    // Real time since the replay played to its end, for --quit-at-end.
    double ended_for_ = 0.0;
};

void ReplayScene::update() {
    if (services_.nav.back) {
        services_.vfx.clear();
        scenes().pop();
        return;
    }
    Playback& playback = *app_.playback;
    const GameConfig& recorded = playback.config();
    app_.frame_fx.clear();
    playback.update(services_.frame_seconds, app_.frame_fx);
    if (playback.jumped()) services_.vfx.clear();
    if (app_.options.quit_at_end >= 0.0 && whole_session_) {
        if (playback.finished()) {
            if (ended_for_ >= app_.options.quit_at_end) app_.quit = true;
            ended_for_ += services_.frame_seconds;
        } else {
            ended_for_ = 0.0;
        }
    }
    // The effects take their colours as they start.
    const Presentation shown = presented();
    const PresentationScope scope(&shown);
    for (const FxEvent& event : app_.frame_fx) {
        services_.vfx.on_event(event, recorded, &playback.state());
        services_.audio.on_event(event, recorded, &playback.state());
    }
    services_.vfx.update(services_.frame_seconds);
}

void ReplayScene::draw() {
    const Playback& playback = *app_.playback;
    const GameConfig& recorded = playback.config();
    const Presentation shown_as = presented();
    HudInfo hud;
    hud.presentation = &shown_as;
    hud.debug = app_.debug;
    hud.status = services_.status.shown();
    hud.footer = playback.footer();
    hud.hints = Playback::hints();
    // A replay keeps no names: each seat is its number alone, which the HUD
    // writes itself, and a rival says so.
    for (int seat = 0; seat < playback.players(); ++seat) {
        hud.seat_labels[seat] = recorded.is_rival(seat) ? std::string("rival") : std::string();
    }
    const View replay_view =
        View::fit(recorded, GetScreenWidth(), GetScreenHeight(), hud_bands(recorded, false, !hud.footer.empty(), true));
    Framing framing;
    framing.shake = services_.vfx.shake();
    RenderContext context{&services_.sprites, &services_.vfx, {}, app_.theme_now()};
    context.presentation = &shown_as;
    for (int seat = 0; seat < kMaxPlayers; ++seat) context.flash[seat] = services_.vfx.flash(seat);
    // Between ticks, as a match is drawn; the HUD reads the tick itself.
    const GameState drawn = between_ticks(playback.previous(), playback.state(), playback.alpha());
    const View shown = draw_scene(drawn, recorded, replay_view, context, app_.debug, framing);
    const PresentationScope scope(&shown_as);
    if (app_.brains) draw_brain_overlay(drawn, recorded, shown);
    begin_ui();
    draw_hud(playback.state(), recorded, replay_view, hud);
    playback.draw_timeline();
    end_ui();
}

// ---- The map browser ------------------------------------------------------------

class MapsScene final : public Scene {
public:
    MapsScene(App& app, const std::string& pick) : app_(app) {
        browser_.open(data_path("config/maps"), data_path("config/modes"), data_path("config/ruleset.toml"), pick);
    }

    [[nodiscard]] SceneKind kind() const override { return SceneKind::Maps; }
    [[nodiscard]] bool menu_sounds() const override { return false; }
    void update() override {
        if (!browser_.update(app_.services.frame_seconds, app_.services.nav)) scenes().pop();
    }
    void draw() override {
        ClearBackground(style::kBackdrop);
        Services& services = app_.services;
        browser_.draw(RenderContext{&services.sprites, &services.vfx, {}, services.themes.find(browser_.theme())});
    }

private:
    App& app_;
    MapBrowser browser_;
};

// ---- The sprite viewer ------------------------------------------------------------

class ViewerScene final : public Scene {
public:
    // The current mode's monsters, or the whole bestiary when the mode has none.
    ViewerScene(App& app, const std::string& pick) : app_(app) {
        GameConfig shown = app.config;
        if (shown.monster_kind_count == 0) {
            shown = GameConfig{};
            const ConfigParseResult result = config_apply_text("include = \"monsters.toml\"\n", shown, data_path("config"));
            if (!result.ok) std::fprintf(stderr, "viewer bestiary: %s\n", result.errors.front().c_str());
        }
        viewer_.open(shown);
        if (!pick.empty()) {
            const auto colon = pick.find(':');
            viewer_.select(pick.substr(0, colon), colon == std::string::npos ? "" : pick.substr(colon + 1));
        }
    }

    [[nodiscard]] SceneKind kind() const override { return SceneKind::Viewer; }
    [[nodiscard]] bool menu_sounds() const override { return false; }
    void update() override {
        if (!viewer_.update(app_.services.frame_seconds, app_.services.sprites)) scenes().pop();
    }
    void draw() override {
        viewer_.draw(app_.services.sprites);
        begin_ui();
        style::status(app_.services.status.shown());
        end_ui();
    }

private:
    App& app_;
    SpriteViewer viewer_;
};

}  // namespace

std::unique_ptr<Scene> make_hiscores_scene(App& app, const std::string& board, bool page) {
    return std::make_unique<HiscoresScene>(app, board, page);
}
std::unique_ptr<Scene> make_replays_scene(App& app) { return std::make_unique<ReplaysScene>(app); }
std::unique_ptr<Scene> make_replay_scene(App& app, bool whole_session) {
    return std::make_unique<ReplayScene>(app, whole_session);
}
std::unique_ptr<Scene> make_maps_scene(App& app, const std::string& pick) { return std::make_unique<MapsScene>(app, pick); }
std::unique_ptr<Scene> make_viewer_scene(App& app, const std::string& pick) {
    return std::make_unique<ViewerScene>(app, pick);
}

}  // namespace keyumi::client
