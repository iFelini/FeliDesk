// Checks a FeliDeskServer from outside, with the real client code: two devices register, one sends
// a signed message to the other, and a device with a wrong key must be refused.
//
//   felidesk_linkcheck <server> <key>        server: host:port, ws://host:port ...
//
// It is what tells that two different builds of the server and the client (for example a server on
// Linux and a client on Windows) understand each other: keys, signatures and device IDs.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "core/executor.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "net/signaling.h"

using namespace fd;

namespace {
int gFailures = 0;
void check(bool ok, const char* what) {
    std::printf("[%s] %s\n", ok ? " OK " : "FAIL", what);
    std::fflush(stdout);
    if (!ok) ++gFailures;
}

template <class F>
bool waitFor(F&& done, int seconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < end) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return done();
}

struct Device {
    explicit Device(Executor& ex) : identity(crypto::Identity::generate()) {
        net::SignalingClient::Callbacks cb;
        cb.status = [this](net::ServerStatus s, const std::string& error) {
            status = s;
            if (!error.empty()) lastError = error;
        };
        cb.relay = [this](const std::string& from, const net::Json& envelope) {
            relayedFrom = from;
            relayed = envelope.dump();
            gotRelay = true;
        };
        cb.undeliverable = [this](const std::string&) { undeliverable = true; };
        client = std::make_unique<net::SignalingClient>(ex, identity, cb);
    }
    std::shared_ptr<crypto::Identity> identity;
    std::unique_ptr<net::SignalingClient> client;
    std::atomic<net::ServerStatus> status{net::ServerStatus::NotConfigured};
    std::atomic<bool> gotRelay{false}, undeliverable{false};
    std::string relayedFrom, relayed, lastError;
};
}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: felidesk_linkcheck <server> <key>\n");
        return 2;
    }
    logInit({}, false);
    const std::string url = net::normalizeServerUrl(argv[1]);
    const std::string key = argv[2];
    std::printf("server: %s\n", url.c_str());
    {
        Executor ex;
        Device a(ex), b(ex), wrong(ex);
        std::printf("device A: %s   device B: %s\n", a.identity->id().c_str(), b.identity->id().c_str());
        ex.invoke([&] {
            a.client->configure(url, key);
            b.client->configure(url, key);
        });
        check(waitFor([&] { return a.status == net::ServerStatus::Online; }, 20), "device A registers (signature accepted)");
        check(waitFor([&] { return b.status == net::ServerStatus::Online; }, 20), "device B registers (signature accepted)");
        if (a.status == net::ServerStatus::Online && b.status == net::ServerStatus::Online) {
            ex.invoke([&] { a.client->send(b.identity->id(), net::Json{{"type", "linkcheck"}, {"n", 42}}); });
            check(waitFor([&] { return b.gotRelay.load(); }, 10), "B receives what A sends");
            check(b.relayedFrom == a.identity->id(), "the message comes with the ID of A");
            check(b.relayed.find("\"n\":42") != std::string::npos, "the content arrives unchanged");
            ex.invoke([&] { b.client->send("100000001", net::Json{{"type", "nobody"}}); });
            check(waitFor([&] { return b.undeliverable.load(); }, 10), "a message to an unknown ID is reported as undeliverable");
        }
        ex.invoke([&] { wrong.client->configure(url, key + "x"); });
        std::this_thread::sleep_for(std::chrono::seconds(6));
        check(wrong.status != net::ServerStatus::Online, "a device with a wrong key is not let in");
        ex.invoke([&] {
            a.client->stop();
            b.client->stop();
            wrong.client->stop();
        });
    }
    std::printf("%s (%d failure%s)\n", gFailures ? "FAILED" : "all good", gFailures, gFailures == 1 ? "" : "s");
    return gFailures ? 1 : 0;
}
