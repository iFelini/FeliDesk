// Tells apart what the person at this computer does from what programs (the remote viewer
// included) inject: the X server reports every input event with the device it came from, and
// the devices of XTest are named after it.
#pragma once
#include <functional>
#include <memory>

namespace fd::x11 {

class InputWatcher {
public:
    struct Callbacks {
        // The pointer moved (`motion`) or a button was pressed or released, at x,y on the X screen.
        std::function<void(bool injected, bool motion, int x, int y)> pointer;
        // A key was pressed or released.
        std::function<void(bool injected)> key;
    };
    // Null if there is no X server or it has no XInput 2.
    static std::unique_ptr<InputWatcher> start(Callbacks callbacks);
    ~InputWatcher();
    InputWatcher(const InputWatcher&) = delete;
    InputWatcher& operator=(const InputWatcher&) = delete;

private:
    InputWatcher() = default;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Where the pointer is, on the X screen; false if there is no X server.
bool pointerPosition(int& x, int& y);

}  // namespace fd::x11
