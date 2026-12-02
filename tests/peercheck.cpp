// Checks a session with a host of the other system: the viewer of this one connects to a host (a computer
// running FeliDesk, here the Linux version) and must get its screen, decoded here, and be able to chat.
// Only looks (view only) and never touches the mouse or keyboard of the other computer. Nothing is saved:
// the pictures are counted and thrown away.
//
//   felidesk_peercheck --server HOST:PORT --key KEY --id ID --code CODE [--seconds N] [--control]
//
// --control also asks for control and, once in, moves the pointer of the other computer to a quarter of
// its screen, clicks there and types "a": only for a test computer (a virtual screen), never a real one.
//
// With --host the roles are the other way round: this computer is the controlled one. It prints its ID and
// code, lets the first request in with the permission to look only, shows its screen for N seconds (the
// other side is whatever program connects: the check is whether that one gets the picture), and ends.
//   felidesk_peercheck --host --server HOST:PORT --key KEY [--info FILE] [--seconds N]
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "core/log.h"
#include "session/engine.h"
#include "session/protocol.h"
#include "video/receiver.h"
#ifdef _WIN32
#include "video/convert.h"
#include "video/encoder.h"
#endif

using namespace fd;
using namespace std::chrono;

namespace {
template <class F>
bool waitFor(F&& done, int ms) {
    const auto end = steady_clock::now() + milliseconds(ms);
    while (steady_clock::now() < end) {
        if (done()) return true;
        std::this_thread::sleep_for(milliseconds(50));
    }
    return done();
}
int gChecks = 0, gFailures = 0;
void check(bool ok, const char* what) {
    ++gChecks;
    std::printf("[%s] %s\n", ok ? " OK " : "FAIL", what);
    if (!ok) ++gFailures;
}
}  // namespace

int main(int argc, char** argv) {
    std::string server, key, id, code, info;
    int seconds = 8;
    bool host = false, control = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--host") {
            host = true;
            continue;
        }
        if (a == "--control") {
            control = true;
            continue;
        }
        if (i + 1 >= argc) break;
        ++i;
        if (a == "--info") info = argv[i];
        else if (a == "--server") server = argv[i];
        else if (a == "--key") key = argv[i];
        else if (a == "--id") id = argv[i];
        else if (a == "--code") code = argv[i];
        else if (a == "--seconds") seconds = std::atoi(argv[i]);
    }
    if (server.empty() || (!host && (id.empty() || code.empty()))) {
        std::puts("uso: peercheck --server HOST:PORT --key KEY --id ID --code CODE [--seconds N]");
        return 2;
    }
    const fs::path dir = fs::temp_directory_path() / ("felidesk-peercheck-" + std::to_string(steady_clock::now().time_since_epoch().count()));
    logInit(dir / "peercheck.log", false);
    int exitCode = 0;
    {
        Engine engine(dir);
        engine.config().update([&](Settings& s) {
            s.serverUrl = server;
            s.serverKey = key;
            s.stunServer = "";
            s.deviceName = "Prova " + std::string(
#ifdef _WIN32
                                          "Windows"
#else
                                          "Linux"
#endif
                                      );
            s.syncClipboard = false;
            s.playAudio = false;
            s.downloadDir = pathUtf8(dir / "downloads");
        });
        engine.start();
        check(waitFor([&] { return engine.network().status == net::ServerStatus::Online; }, 10000), "the server is reached");
        if (host) {
            std::printf("ID %s CODE %s\n", engine.myId().c_str(), engine.temporaryCode().c_str());
            std::fflush(stdout);
            if (!info.empty()) {
                const std::string line = engine.myId() + " " + engine.temporaryCode() + "\n";
                writeFileAtomic(info, line.data(), line.size());
            }
            check(waitFor([&] {
                auto h = engine.hostSession();
                return h && h->snapshot().state == HostState::AwaitingApproval;
            }, 90000), "a request arrives");
            if (auto h = engine.hostSession()) {
                Permissions p{};
                p.view = true;
                p.control = p.audio = p.files = p.clipboard = p.shared = false;
                h->approve(p, false);
            }
            check(waitFor([&] {
                auto h = engine.hostSession();
                return h && h->snapshot().state == HostState::Active;
            }, 20000), "the session is active");
            std::this_thread::sleep_for(std::chrono::seconds(seconds));
            if (auto h = engine.hostSession()) h->disconnect();
            std::printf("%d checks, %d failures\n", gChecks, gFailures);
            return gFailures ? 1 : 0;
        }
        std::atomic<int> frames{0};
        std::string error;
        auto session = engine.connect({id, AuthMethod::Code, code, !control}, error);
        check(session != nullptr, "the connection is started");
        if (session) {
#ifdef _WIN32
            const auto device = video::createDevice();
            session->receiver().setOutput(device, [&] { ++frames; });
#else
            session->receiver().setOutput([&] { ++frames; });
#endif
            check(waitFor([&] { return session->snapshot().state == ViewerState::Active; }, 25000), "the other computer let this one in");
            const auto snap = session->snapshot();
            std::printf("    peer: '%s', control code %s\n", snap.peerName.c_str(), snap.sas.c_str());
            check(waitFor([&] { return frames >= 30; }, 15000), "the screen of the other computer arrives and is decoded (30 pictures)");
            std::this_thread::sleep_for(std::chrono::seconds(seconds));
            const auto stats = session->receiver().stats();
            std::printf("    pictures decoded: %llu, lost: %llu, %.1f kbit/s, codec %s\n",
                        static_cast<unsigned long long>(stats.framesDecoded), static_cast<unsigned long long>(stats.framesLost),
                        stats.kbps, stats.codec == Codec::Hevc ? "HEVC" : "H.264");
            std::printf("    size of the picture: %dx%d\n", stats.width, stats.height);
            check(stats.width > 0 && stats.height > 0, "the size of the other screen is known");
            check(stats.framesLost * 10 <= stats.framesDecoded + 10, "few pictures were lost");
            if (control) {
                check(session->canControl(), "control of the other computer was granted");
                auto send = [&](InputType type, uint8_t flags, int16_t data, uint16_t scan) {
                    InputEvent e{};
                    e.type = static_cast<uint8_t>(type);
                    e.flags = flags;
                    e.data = data;
                    e.x = e.y = 16384;  // a quarter of the screen, across and down
                    e.scan = scan;
                    session->sendInput(e);
                    std::this_thread::sleep_for(milliseconds(300));
                };
                send(InputType::MouseMove, 0, 0, 0);
                send(InputType::MouseButton, kInputDown | kInputHasPosition, 0, 0);
                send(InputType::MouseButton, kInputHasPosition, 0, 0);
                send(InputType::Key, kInputDown, 0, 0x1E);  // the key of "A"
                send(InputType::Key, 0, 0, 0x1E);
            }
            session->sendChat("ciao dal programma di prova");
            std::this_thread::sleep_for(milliseconds(500));
            check(session->snapshot().state == ViewerState::Active, "the session is still active after a message");
            session->receiver().clearOutput();
            session->disconnect();
            check(waitFor([&] { return session->snapshot().state == ViewerState::Ended; }, 5000), "the session ends when asked to");
        }
        exitCode = gFailures ? 1 : 0;
    }
    std::printf("%d checks, %d failures\n", gChecks, gFailures);
    return exitCode;
}
