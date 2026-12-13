// Keeping the game awake while it plays online.
//
// macOS naps an app it thinks nobody is watching, hidden, minimized, or
// covered by other windows: its timers stretch and its frames slow to a few a
// second. Alone that only saves power, but online it holds back this player's
// inputs and keepalives for everyone else in the match, so while online the
// game tells the system its work is timely. Elsewhere this does nothing.

#pragma once

namespace keyumi::client {

class KeepAwake {
public:
    KeepAwake() = default;
    ~KeepAwake() { hold(false); }
    KeepAwake(const KeepAwake&) = delete;
    KeepAwake& operator=(const KeepAwake&) = delete;

    // Holds the system off napping while `awake`, and lets it again after.
    void hold(bool awake);

private:
    void* activity_ = nullptr;  // the system's token for the activity, while held
    bool held_ = false;
};

}  // namespace keyumi::client
