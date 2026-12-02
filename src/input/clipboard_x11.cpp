// The shared clipboard on Linux (X11): text and PNG pictures, kept in step with the CLIPBOARD
// selection. A hidden window of our own watches who owns it (XFixes) and asks for the content
// when somebody else does; what the other computer sends is offered to the programs here by
// owning the selection ourselves. Large contents travel in pieces (the INCR protocol).
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/extensions/Xfixes.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <map>
#include <set>

#include "core/log.h"
#include "input/clipboard.h"
#include "x11/x11_display.h"

namespace fd::input {

struct ClipboardSync::X {
    ::Display* display = nullptr;
    Window window = 0;
    int fixesEvent = 0;
    Atom clipboard = 0, utf8 = 0, targets = 0, incr = 0, png = 0, property = 0, text = 0, string = 0, timestamp = 0,
         secret = 0, atomAtom = 0;
    int wake[2] = {-1, -1};  // a byte here makes the loop look at the queue of work
    std::atomic<bool> stop{false};
    std::mutex queueMutex;
    std::deque<ClipboardData> toWrite;
    size_t maxChunk = 0;

    // what this computer offers while it owns the selection
    ClipboardData offered;
    bool owner = false;
    // transfers in pieces to a program that asked for a large content
    struct Outgoing {
        Window requestor;
        Atom property, target;
        Bytes data;
        size_t sent = 0;
    };
    std::vector<Outgoing> outgoing;

    // what is being fetched from the other owner: first the list of formats, then each content
    enum class Step { Idle, Targets, Text, Image };
    Step step = Step::Idle;
    ClipboardData fetched;
    bool wantText = false, wantImage = false, isSecret = false;
    uint64_t startedMs = 0;
    // reading a content that comes in pieces
    bool incrReading = false;
    Bytes incrData;
};

namespace {
constexpr size_t kFetchTimeoutMs = 3000;

Bytes toBytes(const std::string& s) { return Bytes(s.begin(), s.end()); }
}  // namespace

ClipboardSync::ClipboardSync(std::function<void(const ClipboardData&)> changed) : changed_(std::move(changed)) {
    thread_ = std::thread([this] { run(); });
    std::unique_lock lock(mutex_);
    ready_.wait(lock, [this] { return started_; });
}

ClipboardSync::~ClipboardSync() {
    if (x_) {
        x_->stop = true;
        if (x_->wake[1] >= 0) {
            const char b = 1;
            (void)!::write(x_->wake[1], &b, 1);
        }
    }
    if (thread_.joinable()) thread_.join();
}

void ClipboardSync::apply(ClipboardData data) {
    if (!x_ || x_->wake[1] < 0) return;
    {
        std::lock_guard lock(x_->queueMutex);
        x_->toWrite.push_back(std::move(data));
    }
    const char b = 1;
    (void)!::write(x_->wake[1], &b, 1);
}

namespace {

// Reads a property written by the owner of the selection; false if it is not there.
bool readProperty(::Display* d, Window w, Atom property, Atom& type, Bytes& out, bool remove = true) {
    int format = 0;
    unsigned long items = 0, left = 0;
    unsigned char* data = nullptr;
    out.clear();
    if (XGetWindowProperty(d, w, property, 0, 1 << 24, remove ? True : False, AnyPropertyType, &type, &format, &items, &left,
                           &data) != Success)
        return false;
    if (type == None) return false;
    const size_t unit = format == 32 ? sizeof(long) : format == 16 ? 2 : 1;
    out.assign(data, data + items * unit);
    if (data) XFree(data);
    return true;
}

}  // namespace

void ClipboardSync::run() {
    auto x = std::make_unique<X>();
    x11::initThreads();
    x->display = XOpenDisplay(nullptr);
    if (x->display && ::pipe(x->wake) == 0) {
        ::Display* d = x->display;
        x->window = XCreateSimpleWindow(d, DefaultRootWindow(d), -10, -10, 1, 1, 0, 0, 0);
        XSelectInput(d, x->window, PropertyChangeMask);
        x->clipboard = XInternAtom(d, "CLIPBOARD", False);
        x->utf8 = XInternAtom(d, "UTF8_STRING", False);
        x->targets = XInternAtom(d, "TARGETS", False);
        x->incr = XInternAtom(d, "INCR", False);
        x->png = XInternAtom(d, "image/png", False);
        x->property = XInternAtom(d, "FELIDESK_CLIPBOARD", False);
        x->text = XInternAtom(d, "TEXT", False);
        x->string = XA_STRING;
        x->timestamp = XInternAtom(d, "TIMESTAMP", False);
        x->secret = XInternAtom(d, "x-kde-passwordManagerHint", False);
        x->atomAtom = XA_ATOM;
        // a piece must fit one request (counted in units of 4 bytes); half of it, and never more than 256 kB
        long units = XExtendedMaxRequestSize(d);
        if (units <= 0) units = XMaxRequestSize(d);
        x->maxChunk = std::clamp<size_t>(static_cast<size_t>(units) * 4 / 2, 1024, 256 * 1024);
        int error = 0;
        if (XFixesQueryExtension(d, &x->fixesEvent, &error)) {
            XFixesSelectSelectionInput(d, x->window, x->clipboard, XFixesSetSelectionOwnerNotifyMask);
        } else {
            FD_WARN("the X server has no XFixes: a change of the clipboard is not noticed");
        }
        XSync(d, False);
    }
    {
        std::lock_guard lock(mutex_);
        x_ = std::move(x);
        started_ = true;
    }
    ready_.notify_all();
    X& s = *x_;
    if (!s.display) return;
    ::Display* d = s.display;

    auto finishFetch = [&] {
        s.step = X::Step::Idle;
        ClipboardData data = std::move(s.fetched);
        s.fetched = {};
        if (s.isSecret) return;
        if (data.text.size() > kMaxClipboardText) data.text.clear();
        if (data.png.size() > kMaxClipboardImage) data.png.clear();
        if (!data.text.empty()) data.png.clear();  // text first, as on Windows
        if (data.empty() || (data.text == last_.text && data.png == last_.png)) return;
        last_ = data;
        if (changed_) changed_(data);
    };
    auto ask = [&](Atom target) {
        s.incrReading = false;
        s.incrData.clear();
        s.startedMs = steadyMs();
        XConvertSelection(d, s.clipboard, target, s.property, s.window, CurrentTime);
    };
    auto next = [&] {
        // after the formats, the text, then the picture
        if (s.step == X::Step::Targets && s.wantText) {
            s.step = X::Step::Text;
            ask(s.utf8);
        } else if ((s.step == X::Step::Targets || s.step == X::Step::Text) && s.wantImage && s.fetched.text.empty()) {
            s.step = X::Step::Image;
            ask(s.png);
        } else {
            finishFetch();
        }
    };
    auto refuse = [&](const XSelectionRequestEvent& r) {
        XEvent e{};
        e.xselection.type = SelectionNotify;
        e.xselection.requestor = r.requestor;
        e.xselection.selection = r.selection;
        e.xselection.target = r.target;
        e.xselection.property = None;
        e.xselection.time = r.time;
        XSendEvent(d, r.requestor, False, 0, &e);
    };
    auto serve = [&](const XSelectionRequestEvent& r) {
        Atom property = r.property ? r.property : r.target;
        XEvent e{};
        e.xselection.type = SelectionNotify;
        e.xselection.requestor = r.requestor;
        e.xselection.selection = r.selection;
        e.xselection.target = r.target;
        e.xselection.time = r.time;
        e.xselection.property = property;
        if (!s.owner || r.selection != s.clipboard) return refuse(r);
        if (r.target == s.targets) {
            std::vector<Atom> list = {s.targets, s.timestamp};
            if (!s.offered.text.empty()) list.insert(list.end(), {s.utf8, s.string, s.text});
            if (!s.offered.png.empty()) list.push_back(s.png);
            XChangeProperty(d, r.requestor, property, XA_ATOM, 32, PropModeReplace, reinterpret_cast<unsigned char*>(list.data()),
                            static_cast<int>(list.size()));
        } else if (r.target == s.timestamp) {
            long now = static_cast<long>(r.time);
            XChangeProperty(d, r.requestor, property, XA_INTEGER, 32, PropModeReplace, reinterpret_cast<unsigned char*>(&now), 1);
        } else if ((r.target == s.utf8 || r.target == s.string || r.target == s.text) && !s.offered.text.empty()) {
            const Bytes data = toBytes(s.offered.text);
            const Atom type = r.target == s.string ? XA_STRING : s.utf8;
            if (data.size() > s.maxChunk) {
                // too big for one request: announce the size, then send it in pieces as the program takes them
                long size = static_cast<long>(data.size());
                XSelectInput(d, r.requestor, PropertyChangeMask);
                XChangeProperty(d, r.requestor, property, s.incr, 32, PropModeReplace, reinterpret_cast<unsigned char*>(&size), 1);
                X::Outgoing job;
                job.requestor = r.requestor;
                job.property = property;
                job.target = type;
                job.data = data;
                s.outgoing.push_back(std::move(job));
            } else {
                XChangeProperty(d, r.requestor, property, type, 8, PropModeReplace, data.data(), static_cast<int>(data.size()));
            }
        } else if (r.target == s.png && !s.offered.png.empty()) {
            const Bytes& data = s.offered.png;
            if (data.size() > s.maxChunk) {
                long size = static_cast<long>(data.size());
                XSelectInput(d, r.requestor, PropertyChangeMask);
                XChangeProperty(d, r.requestor, property, s.incr, 32, PropModeReplace, reinterpret_cast<unsigned char*>(&size), 1);
                X::Outgoing job;
                job.requestor = r.requestor;
                job.property = property;
                job.target = s.png;
                job.data = data;
                s.outgoing.push_back(std::move(job));
            } else {
                XChangeProperty(d, r.requestor, property, s.png, 8, PropModeReplace, data.data(), static_cast<int>(data.size()));
            }
        } else {
            return refuse(r);
        }
        XSendEvent(d, r.requestor, False, 0, &e);
    };
    auto writeOwn = [&](ClipboardData data) {
        if (data.empty()) return;
        if (data.text == last_.text && data.png == last_.png) return;
        last_ = data;  // what a re-read will return: our own change is not sent back
        s.offered = std::move(data);
        s.owner = true;
        XSetSelectionOwner(d, s.clipboard, s.window, CurrentTime);
        XFlush(d);
    };

    const int fd = ConnectionNumber(d);
    while (!s.stop) {
        // work queued by apply()
        for (;;) {
            ClipboardData data;
            {
                std::lock_guard lock(s.queueMutex);
                if (s.toWrite.empty()) break;
                data = std::move(s.toWrite.front());
                s.toWrite.pop_front();
            }
            writeOwn(std::move(data));
        }
        // a fetch that never ends (the owner went away)
        if (s.step != X::Step::Idle && steadyMs() - s.startedMs > kFetchTimeoutMs) {
            s.step = X::Step::Idle;
            s.fetched = {};
        }
        while (XPending(d)) {
            XEvent ev;
            XNextEvent(d, &ev);
            if (ev.type == s.fixesEvent + XFixesSelectionNotify) {
                const auto& n = *reinterpret_cast<XFixesSelectionNotifyEvent*>(&ev);
                if (n.selection != s.clipboard) continue;
                if (n.owner == s.window) continue;  // our own
                s.owner = false;
                if (n.owner == None) continue;
                s.fetched = {};
                s.isSecret = s.wantText = s.wantImage = false;
                s.step = X::Step::Targets;
                ask(s.targets);
            } else if (ev.type == SelectionNotify) {
                if (s.step == X::Step::Idle) continue;
                const auto& n = ev.xselection;
                Atom type = None;
                Bytes data;
                if (n.property == None || !readProperty(d, s.window, s.property, type, data, false)) {
                    XDeleteProperty(d, s.window, s.property);
                    if (s.step == X::Step::Targets) finishFetch();
                    else next();
                    continue;
                }
                if (type == s.incr) {
                    XDeleteProperty(d, s.window, s.property);  // asks for the first piece
                    s.incrReading = true;
                    s.incrData.clear();
                    XFlush(d);
                    continue;
                }
                XDeleteProperty(d, s.window, s.property);
                if (s.step == X::Step::Targets) {
                    const size_t count = data.size() / sizeof(long);
                    for (size_t i = 0; i < count; ++i) {
                        const Atom a = static_cast<Atom>(reinterpret_cast<const long*>(data.data())[i]);
                        if (a == s.utf8) s.wantText = true;
                        else if (a == s.png) s.wantImage = true;
                        else if (a == s.secret) s.isSecret = true;
                    }
                    if (s.isSecret || (!s.wantText && !s.wantImage)) {
                        finishFetch();
                    } else {
                        next();
                    }
                } else if (s.step == X::Step::Text) {
                    s.fetched.text.assign(data.begin(), data.end());
                    next();
                } else if (s.step == X::Step::Image) {
                    s.fetched.png = std::move(data);
                    next();
                }
            } else if (ev.type == PropertyNotify) {
                const auto& p = ev.xproperty;
                if (p.window == s.window && p.atom == s.property && p.state == PropertyNewValue && s.incrReading) {
                    Atom type = None;
                    Bytes piece;
                    if (!readProperty(d, s.window, s.property, type, piece, true)) continue;  // deleting asks for the next
                    if (piece.empty()) {
                        s.incrReading = false;
                        if (s.step == X::Step::Text) s.fetched.text.assign(s.incrData.begin(), s.incrData.end());
                        else if (s.step == X::Step::Image) s.fetched.png = std::move(s.incrData);
                        s.incrData.clear();
                        next();
                    } else {
                        s.incrData.insert(s.incrData.end(), piece.begin(), piece.end());
                        if (s.incrData.size() > kMaxClipboardImage + kMaxClipboardText) {  // more than will ever be taken
                            s.incrReading = false;
                            s.incrData.clear();
                            s.step = X::Step::Idle;
                        }
                    }
                } else if (p.state == PropertyDelete) {
                    // the program has taken a piece: the next one
                    for (auto it = s.outgoing.begin(); it != s.outgoing.end(); ++it) {
                        if (it->requestor != p.window || it->property != p.atom) continue;
                        const size_t n = std::min(s.maxChunk, it->data.size() - it->sent);
                        XChangeProperty(d, it->requestor, it->property, it->target, 8, PropModeReplace, it->data.data() + it->sent,
                                        static_cast<int>(n));
                        it->sent += n;
                        if (n == 0) s.outgoing.erase(it);  // the empty piece ends it
                        break;
                    }
                }
            } else if (ev.type == SelectionRequest) {
                serve(ev.xselectionrequest);
            } else if (ev.type == SelectionClear) {
                s.owner = false;
            }
        }
        XFlush(d);
        pollfd fds[2] = {{fd, POLLIN, 0}, {s.wake[0], POLLIN, 0}};
        ::poll(fds, 2, 100);
        if (fds[1].revents & POLLIN) {
            char drain[16];
            (void)!::read(s.wake[0], drain, sizeof drain);
        }
    }
    if (s.owner) XSetSelectionOwner(d, s.clipboard, None, CurrentTime);
    XDestroyWindow(d, s.window);
    XCloseDisplay(d);
    ::close(s.wake[0]);
    ::close(s.wake[1]);
    s.display = nullptr;
}

}  // namespace fd::input
