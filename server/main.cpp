// FeliDeskServer: standalone rendezvous and STUN/TURN relay server for FeliDesk.
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cwchar>
#include <memory>

#include "core/log.h"
#include "crypto/crypto.h"
#include "net/server.h"
#include "net/signaling.h"
#include "version.h"

namespace {

std::atomic<bool> gStop{false};
HANDLE gStopped = nullptr;

BOOL WINAPI onConsole(DWORD) {
    gStop = true;
    if (gStopped) WaitForSingleObject(gStopped, 3000);
    return TRUE;
}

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

}  // namespace

int wmain(int argc, wchar_t** argv) {
    using namespace fd;
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetConsoleOutputCP(CP_UTF8);
    logInit({}, true);
    net::ServerConfig config;
    fs::path keyFile = L"server.key";
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        auto value = [&]() -> std::wstring {
            if (i + 1 >= argc) {
                std::fwprintf(stderr, L"missing value for %ls\n", a.c_str());
                ExitProcess(2);
            }
            return argv[++i];
        };
        if (a == L"--port") {
            const int p = _wtoi(value().c_str());
            if (p < 1 || p > 65535) {
                std::fputs("invalid port\n", stderr);
                return 2;
            }
            config.port = static_cast<uint16_t>(p);
        } else if (a == L"--key") {
            config.key = narrow(value());
        } else if (a == L"--key-file") {
            keyFile = value();
        } else if (a == L"--public-ip") {
            config.publicAddress = narrow(value());
        } else if (a == L"--relay-ports") {
            const std::wstring r = value();
            unsigned lo = 0, hi = 0;
            if (swscanf_s(r.c_str(), L"%u-%u", &lo, &hi) != 2 || !lo || hi < lo || hi > 65535) {
                std::fputs("invalid port range\n", stderr);
                return 2;
            }
            config.relayPortBegin = static_cast<uint16_t>(lo);
            config.relayPortEnd = static_cast<uint16_t>(hi);
        } else if (a == L"--no-relay") {
            config.relay = false;
        } else if (a == L"--cert") {
            config.certificateFile = narrow(value());
        } else if (a == L"--cert-key") {
            config.keyFile = narrow(value());
        } else if (a == L"--bind") {
            config.bindAddress = narrow(value());
        } else {
            usage();
            return a == L"--help" ? 0 : 2;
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
        gStopped = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        auto server = std::make_unique<net::RendezvousServer>(config);
        SetConsoleCtrlHandler(onConsole, TRUE);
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
            Sleep(500);
            const int online = server->onlineDevices();
            if (online != last) {
                FD_INFO("{} device(s) online", online);
                last = online;
            }
        }
        server.reset();
        SetEvent(gStopped);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
