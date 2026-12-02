// FeliDeskServer: standalone rendezvous and STUN/TURN relay server for FeliDesk.
#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "core/log.h"
#include "crypto/crypto.h"
#include "net/server.h"
#include "net/signaling.h"
#include "version.h"

namespace {

std::atomic<bool> gStop{false};

#ifdef _WIN32
HANDLE gStopped = nullptr;

BOOL WINAPI onConsole(DWORD) {
    gStop = true;
    if (gStopped) WaitForSingleObject(gStopped, 3000);
    return TRUE;
}
#else
void onSignal(int) { gStop = true; }
#endif

void usage() {
    std::puts(
        "FeliDeskServer " FD_VERSION_STRING " - rendezvous and relay server\n\n"
        "Usage: FeliDeskServer [options]\n"
        "  --port N            TCP signalling port, also the UDP STUN/TURN port (default 21116)\n"
        "  --key TEXT          access key clients must know (default: read or create server.key)\n"
        "  --key-file PATH     where the access key is stored (default: server.key)\n"
        "  --public-ip ADDR    public address of this machine, needed for relaying behind NAT\n"
        "  --relay-ports A-B   UDP port range for relayed traffic (default 49160-49200)\n"
        "  --no-relay          signalling only, without STUN/TURN\n"
        "  --cert FILE --cert-key FILE   serve wss:// with this PEM certificate\n"
        "  --bind ADDR         listen on one address only\n"
        "  --help              this text\n");
}

int run(const std::vector<std::string>& args) {
    using namespace fd;
    logInit({}, true);
    net::ServerConfig config;
    fs::path keyFile = "server.key";
    const int argc = static_cast<int>(args.size());
    for (int i = 0; i < argc; ++i) {
        const std::string& a = args[static_cast<size_t>(i)];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", a.c_str());
                std::exit(2);
            }
            return args[static_cast<size_t>(++i)];
        };
        if (a == "--port") {
            const int p = std::atoi(value().c_str());
            if (p < 1 || p > 65535) {
                std::fputs("invalid port\n", stderr);
                return 2;
            }
            config.port = static_cast<uint16_t>(p);
        } else if (a == "--key") {
            config.key = value();
        } else if (a == "--key-file") {
            keyFile = utf8Path(value());
        } else if (a == "--public-ip") {
            config.publicAddress = value();
        } else if (a == "--relay-ports") {
            const std::string r = value();
            unsigned lo = 0, hi = 0;
            if (std::sscanf(r.c_str(), "%u-%u", &lo, &hi) != 2 || !lo || hi < lo || hi > 65535) {
                std::fputs("invalid port range\n", stderr);
                return 2;
            }
            config.relayPortBegin = static_cast<uint16_t>(lo);
            config.relayPortEnd = static_cast<uint16_t>(hi);
        } else if (a == "--no-relay") {
            config.relay = false;
        } else if (a == "--cert") {
            config.certificateFile = value();
        } else if (a == "--cert-key") {
            config.keyFile = value();
        } else if (a == "--bind") {
            config.bindAddress = value();
        } else {
            usage();
            return a == "--help" ? 0 : 2;
        }
    }
    if (config.key.empty()) {
        if (auto stored = readFile(keyFile, 1024)) {
            config.key.assign(stored->begin(), stored->end());
            while (!config.key.empty() && static_cast<unsigned char>(config.key.back()) <= ' ') config.key.pop_back();
        }
        if (config.key.empty()) {
            const Bytes random = crypto::randomBytes(16);
            config.key = hexEncode(random.data(), random.size());
            if (!writeFileAtomic(keyFile, config.key.data(), config.key.size())) {
                std::fputs("cannot write the key file\n", stderr);
                return 1;
            }
        }
    }
    try {
#ifdef _WIN32
        gStopped = CreateEventW(nullptr, TRUE, FALSE, nullptr);
#endif
        auto server = std::make_unique<net::RendezvousServer>(config);
#ifdef _WIN32
        SetConsoleCtrlHandler(onConsole, TRUE);
#else
        struct sigaction action{};
        action.sa_handler = onSignal;
        sigemptyset(&action.sa_mask);
        sigaction(SIGINT, &action, nullptr);
        sigaction(SIGTERM, &action, nullptr);
#endif
        const std::string host = config.publicAddress.empty() ? "YOUR-ADDRESS" : config.publicAddress;
        const std::string invite = net::makeInvite(host + ":" + std::to_string(config.port), config.key,
                                                   !config.certificateFile.empty());
        std::printf("\nServer running. Invite link for FeliDesk (Settings > Network):\n  %s\n\n", invite.c_str());
        std::printf("Open on firewall/router: TCP %u", config.port);
        if (config.relay)
            std::printf(", UDP %u and UDP %u-%u", config.port, config.relayPortBegin, config.relayPortEnd);
        std::printf("\nPress Ctrl+C to stop.\n");
        std::fflush(stdout);
        int last = -1;
        while (!gStop) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const int online = server->onlineDevices();
            if (online != last) {
                FD_INFO("{} device(s) online", online);
                last = online;
            }
        }
        server.reset();
#ifdef _WIN32
        SetEvent(gStopped);
#endif
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}

}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(fd::narrow(argv[i]));
    return run(args);
}
#else
int main(int argc, char** argv) {
    return run(std::vector<std::string>(argv + 1, argv + argc));
}
#endif
