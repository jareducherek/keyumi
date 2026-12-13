#include "input_script.hpp"

#include <cctype>
#include <cstdlib>
#include <sstream>

#include "raylib.h"

namespace keyumi::client {
namespace {

// raylib's own kinds of input event, as PlayAutomationEvent reads them.
enum : unsigned int { kKeyUp = 1, kKeyDown = 2, kButtonUp = 5, kButtonDown = 6, kPointer = 7, kWheel = 8 };

void play_event(unsigned int type, int first, int second = 0) {
    AutomationEvent event{};
    event.type = type;
    event.params[0] = first;
    event.params[1] = second;
    PlayAutomationEvent(event);
}

int key_named(const std::string& name) {
    struct Named {
        const char* name;
        int key;
    };
    static const Named kKeys[] = {
        {"ESCAPE", KEY_ESCAPE}, {"ENTER", KEY_ENTER},       {"UP", KEY_UP},       {"DOWN", KEY_DOWN},
        {"LEFT", KEY_LEFT},     {"RIGHT", KEY_RIGHT},       {"TAB", KEY_TAB},     {"SPACE", KEY_SPACE},
        {"DELETE", KEY_DELETE}, {"BACKSPACE", KEY_BACKSPACE}, {"F1", KEY_F1},     {"F2", KEY_F2},
        {"F3", KEY_F3},         {"F5", KEY_F5},             {"MINUS", KEY_MINUS}, {"EQUAL", KEY_EQUAL},
    };
    for (const Named& named : kKeys) {
        if (name == named.name) return named.key;
    }
    if (name.size() == 1 && std::isalnum(static_cast<unsigned char>(name[0])) != 0) {
        return std::toupper(static_cast<unsigned char>(name[0]));
    }
    return 0;
}

}  // namespace

bool InputScript::parse(const std::string& script, std::string& error) {
    std::istringstream words(script);
    std::string word;
    while (words >> word) {
        const auto colon = word.find(':');
        if (colon == std::string::npos) {
            error = word;
            return false;
        }
        Step step;
        step.frame = std::atoi(word.substr(0, colon).c_str());
        const std::string what = word.substr(colon + 1);
        const auto at = what.find('@');
        const std::string name = what.substr(0, at);
        const std::string where = at == std::string::npos ? std::string() : what.substr(at + 1);
        if (name == "CLICK" || name == "MOVE") {
            const auto comma = where.find(',');
            if (comma == std::string::npos) {
                error = word;
                return false;
            }
            step.move = true;
            step.x = std::atoi(where.substr(0, comma).c_str());
            step.y = std::atoi(where.substr(comma + 1).c_str());
            if (name == "CLICK") step.button = MOUSE_BUTTON_LEFT;
        } else if (name == "WHEEL") {
            step.wheel = std::atoi(where.c_str());
        } else {
            step.key = key_named(name);
            if (step.key == 0) {
                error = word;
                return false;
            }
        }
        steps_.push_back(step);
    }
    return true;
}

void InputScript::play(int frame) {
    for (const int key : held_keys_) play_event(kKeyUp, key);
    for (const int button : held_buttons_) play_event(kButtonUp, button);
    held_keys_.clear();
    held_buttons_.clear();
    play_event(kWheel, 0, 0);
    for (const Step& step : steps_) {
        if (step.frame != frame) continue;
        if (step.move) play_event(kPointer, step.x, step.y);
        if (step.wheel != 0) play_event(kWheel, 0, step.wheel);
        if (step.key != 0) {
            play_event(kKeyDown, step.key);
            held_keys_.push_back(step.key);
        }
        if (step.button >= 0) {
            play_event(kButtonDown, step.button);
            held_buttons_.push_back(step.button);
        }
    }
}

}  // namespace keyumi::client
