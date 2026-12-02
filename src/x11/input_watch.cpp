#include "x11/input_watch.h"

#include <X11/Xlib.h>
#include <X11/extensions/XInput2.h>
#include <poll.h>

#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include "core/log.h"
#include "x11/x11_display.h"

namespace fd::x11 {

struct InputWatcher::Impl {
    ::Display* display = nullptr;
    Window root = 0;
    int opcode = 0;
    Callbacks callbacks;
    std::atomic<bool> stop{false};
    std::thread thread;
    std::map<int, bool> injected;  // by device: made by XTest

    void learnDevices() {
        int count = 0;
        XIDeviceInfo* devices = XIQueryDevice(display, XIAllDevices, &count);
        injected.clear();
        for (int i = 0; i < count; ++i)
            injected[devices[i].deviceid] = devices[i].name && std::strstr(devices[i].name, "XTEST") != nullptr;
        if (devices) XIFreeDeviceInfo(devices);
    }

    // A device that is not known is not taken for the owner's: it is not what the owner moves.
    bool isInjected(int device) {
        auto it = injected.find(device);
        if (it == injected.end()) {
            learnDevices();
            it = injected.find(device);
        }
        return it == injected.end() ? true : it->second;
    }

    void run() {
        const int fd = ConnectionNumber(display);
        while (!stop) {
            while (XPending(display)) {
                XEvent ev;
                XNextEvent(display, &ev);
                if (ev.type != GenericEvent || ev.xcookie.extension != opcode || !XGetEventData(display, &ev.xcookie)) continue;
                const int type = ev.xcookie.evtype;
                if (type == XI_HierarchyChanged) {
                    learnDevices();
                } else if (type == XI_RawMotion || type == XI_RawButtonPress || type == XI_RawButtonRelease ||
                           type == XI_RawKeyPress || type == XI_RawKeyRelease) {
                    const auto* raw = static_cast<XIRawEvent*>(ev.xcookie.data);
                    const bool fromXtest = isInjected(raw->sourceid);
                    if (type == XI_RawKeyPress || type == XI_RawKeyRelease) {
                        if (callbacks.key) callbacks.key(fromXtest);
                    } else if (callbacks.pointer) {
                        Window r, c;
                        int rx = 0, ry = 0, wx = 0, wy = 0;
                        unsigned mask = 0;
                        XQueryPointer(display, root, &r, &c, &rx, &ry, &wx, &wy, &mask);
                        callbacks.pointer(fromXtest, type == XI_RawMotion, rx, ry);
                    }
                }
                XFreeEventData(display, &ev.xcookie);
            }
            pollfd p{fd, POLLIN, 0};
            ::poll(&p, 1, 100);  // wakes up to look at `stop` as well
        }
    }
};

std::unique_ptr<InputWatcher> InputWatcher::start(Callbacks callbacks) {
    initThreads();
    ::Display* x = XOpenDisplay(nullptr);
    if (!x) return nullptr;
    int opcode = 0, event = 0, error = 0;
    if (!XQueryExtension(x, "XInputExtension", &opcode, &event, &error)) {
        XCloseDisplay(x);
        return nullptr;
    }
    int major = 2, minor = 0;
    if (XIQueryVersion(x, &major, &minor) != Success) {
        XCloseDisplay(x);
        return nullptr;
    }
    std::unique_ptr<InputWatcher> w(new InputWatcher());
    w->impl_ = std::make_unique<Impl>();
    Impl& i = *w->impl_;
    i.display = x;
    i.root = DefaultRootWindow(x);
    i.opcode = opcode;
    i.callbacks = std::move(callbacks);
    i.learnDevices();
    unsigned char bits[XIMaskLen(XI_LASTEVENT)] = {};
    for (int t : {XI_RawMotion, XI_RawButtonPress, XI_RawButtonRelease, XI_RawKeyPress, XI_RawKeyRelease, XI_HierarchyChanged})
        XISetMask(bits, t);
    XIEventMask mask{XIAllDevices, static_cast<int>(sizeof bits), bits};
    XISelectEvents(x, i.root, &mask, 1);
    XSync(x, False);
    i.thread = std::thread([&i] { i.run(); });
    return w;
}

InputWatcher::~InputWatcher() {
    if (!impl_) return;
    impl_->stop = true;
    if (impl_->thread.joinable()) impl_->thread.join();
    if (impl_->display) XCloseDisplay(impl_->display);
}

bool pointerPosition(int& x, int& y) {
    initThreads();
    // one connection, kept: the names beside the pointers ask many times a second
    static std::mutex mutex;
    static ::Display* d = nullptr;
    std::lock_guard lock(mutex);
    if (!d) d = XOpenDisplay(nullptr);
    if (!d) return false;
    Window r, c;
    int wx = 0, wy = 0;
    unsigned mask = 0;
    return XQueryPointer(d, DefaultRootWindow(d), &r, &c, &x, &y, &wx, &wy, &mask) != 0;
}

}  // namespace fd::x11
