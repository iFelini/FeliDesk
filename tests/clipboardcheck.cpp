// Checks the shared clipboard of the Linux version against a second, plain X client that plays the part of
// "any other program": what the other computer sends can be pasted there (also a content too large for
// one transfer), and what is copied there reaches the program. Needs a display (DISPLAY, Xvfb will do).
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "input/clipboard.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <poll.h>

using namespace fd;
using namespace std::chrono;

namespace {
int gChecks = 0, gFailures = 0;
void check(bool ok, const char* what) {
    ++gChecks;
    if (!ok) {
        ++gFailures;
        std::printf("  FAILED: %s\n", what);
    }
}

uint64_t nowMs() { return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count(); }

// Waits for an event of this client (false after the time is up)
bool nextEvent(::Display* d, XEvent& e, int ms) {
    if (XPending(d) > 0) {
        XNextEvent(d, &e);
        return true;
    }
    pollfd p{ConnectionNumber(d), POLLIN, 0};
    if (poll(&p, 1, ms) <= 0) return false;
    XNextEvent(d, &e);
    return true;
}

// What another program gets when it pastes: asks for `target`, follows the transfer in pieces if there is one
bool paste(::Display* d, ::Window w, const char* targetName, std::string& out, int timeoutMs = 5000) {
    const Atom clipboard = XInternAtom(d, "CLIPBOARD", False), target = XInternAtom(d, targetName, False),
               property = XInternAtom(d, "PASTE_PROPERTY", False), incr = XInternAtom(d, "INCR", False);
    XDeleteProperty(d, w, property);
    XConvertSelection(d, clipboard, target, property, w, CurrentTime);
    XFlush(d);
    out.clear();
    bool pieces = false;
    const uint64_t end = nowMs() + static_cast<uint64_t>(timeoutMs);
    while (nowMs() < end) {
        XEvent e;
        if (!nextEvent(d, e, 100)) continue;
        if (e.type == SelectionNotify && e.xselection.requestor == w) {
            if (e.xselection.property == None) return false;
        } else if (e.type != PropertyNotify || e.xproperty.state != PropertyNewValue || e.xproperty.atom != property) {
            continue;
        } else if (!pieces) {
            continue;
        }
        Atom type;
        int format;
        unsigned long count, left;
        unsigned char* data = nullptr;
        if (XGetWindowProperty(d, w, property, 0, 1 << 26, True, AnyPropertyType, &type, &format, &count, &left, &data) != Success)
            return false;
        const size_t bytes = count * static_cast<size_t>(format / 8);
        if (type == incr) {
            pieces = true;
            if (data) XFree(data);
            continue;  // deleting the property (done by the read) asks for the first piece
        }
        if (data) {
            out.append(reinterpret_cast<char*>(data), bytes);
            XFree(data);
        }
        if (!pieces) return true;
        if (bytes == 0) return true;  // the empty piece ends it
    }
    return false;
}

// Another program that owns the selection with a text and serves whoever asks for it
struct Owner {
    ::Display* d;
    ::Window w;
    std::string text;
    bool serving = true;
    std::thread thread;
    void start(const std::string& value) {
        text = value;
        const Atom clipboard = XInternAtom(d, "CLIPBOARD", False);
        XSetSelectionOwner(d, clipboard, w, CurrentTime);
        XFlush(d);
        thread = std::thread([this] {
            const Atom targets = XInternAtom(d, "TARGETS", False), utf8 = XInternAtom(d, "UTF8_STRING", False);
            while (serving) {
                XEvent e;
                if (!nextEvent(d, e, 100)) continue;
                if (e.type != SelectionRequest) continue;
                XSelectionRequestEvent& r = e.xselectionrequest;
                XSelectionEvent n{};
                n.type = SelectionNotify;
                n.display = r.display;
                n.requestor = r.requestor;
                n.selection = r.selection;
                n.target = r.target;
                n.time = r.time;
                n.property = None;
                if (r.target == targets) {
                    const Atom list[] = {targets, utf8, XA_STRING};
                    XChangeProperty(d, r.requestor, r.property, XA_ATOM, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(list), 3);
                    n.property = r.property;
                } else if (r.target == utf8 || r.target == XA_STRING) {
                    XChangeProperty(d, r.requestor, r.property, r.target, 8, PropModeReplace,
                                    reinterpret_cast<const unsigned char*>(text.data()), static_cast<int>(text.size()));
                    n.property = r.property;
                }
                XSendEvent(d, r.requestor, False, 0, reinterpret_cast<XEvent*>(&n));
                XFlush(d);
            }
        });
    }
    ~Owner() {
        serving = false;
        if (thread.joinable()) thread.join();
    }
};
}  // namespace

int main() {
    ::Display* d = XOpenDisplay(nullptr);
    if (!d) {
        std::puts("no display");
        return 2;
    }
    const ::Window w = XCreateSimpleWindow(d, DefaultRootWindow(d), 0, 0, 10, 10, 0, 0, 0);
    XSelectInput(d, w, PropertyChangeMask);
    ::Display* d2 = XOpenDisplay(nullptr);  // the owner of the selection has a connection of its own
    const ::Window w2 = XCreateSimpleWindow(d2, DefaultRootWindow(d2), 0, 0, 10, 10, 0, 0, 0);

    std::mutex m;
    std::string heard;
    input::ClipboardSync sync([&](const input::ClipboardData& data) {
        std::lock_guard lock(m);
        if (!data.text.empty()) heard = data.text;
    });
    std::this_thread::sleep_for(milliseconds(300));

    // the other computer sends text: another program can paste it
    {
        input::ClipboardData data;
        data.text = "Ciao dal computer remoto \xE2\x82\xAC";
        sync.apply(data);
        std::this_thread::sleep_for(milliseconds(300));
        std::string got;
        check(paste(d, w, "UTF8_STRING", got) && got == data.text, "text sent by the other computer can be pasted (UTF8_STRING)");
        check(paste(d, w, "TARGETS", got) && got.size() >= 2 * 4, "the formats on offer are listed");
    }
    // a content too large for one transfer
    {
        input::ClipboardData data;
        for (int i = 0; i < 300000; ++i) data.text += static_cast<char>('a' + i % 26);
        data.text += " fine";
        sync.apply(data);
        std::this_thread::sleep_for(milliseconds(300));
        std::string got;
        check(paste(d, w, "UTF8_STRING", got, 10000) && got == data.text, "a large text arrives whole (transfer in pieces)");
    }
    // a picture
    {
        input::ClipboardData data;
        data.png = Bytes{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
        sync.apply(data);
        std::this_thread::sleep_for(milliseconds(300));
        std::string got;
        const bool ok = paste(d, w, "image/png", got);
        check(ok && got.size() == data.png.size() && std::memcmp(got.data(), data.png.data(), got.size()) == 0, "a picture can be pasted (image/png)");
    }
    // something copied in another program reaches this one
    {
        Owner owner{d2, w2, ""};
        owner.start("copiato altrove \xC3\xA8");
        const uint64_t end = nowMs() + 5000;
        bool seen = false;
        while (nowMs() < end && !seen) {
            std::this_thread::sleep_for(milliseconds(50));
            std::lock_guard lock(m);
            seen = heard == "copiato altrove \xC3\xA8";
        }
        check(seen, "text copied in another program is reported");
    }
    std::printf("%d checks, %d failures\n", gChecks, gFailures);
    return gFailures ? 1 : 0;
}
