#include "netsim.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/util.h"
#include "net/peer.h"
#include "session/protocol.h"
#include "video/rate_control.h"
#include "video/receiver.h"

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

namespace netsim {
namespace {

using namespace fd;

// The relay between the two: "host side" is where the controlled computer sends to, "viewer
// side" where the viewer does.
class Line {
public:
    Line(const Scenario& s) {
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
        down_ = {s.mbps * 1e6, static_cast<uint64_t>(s.delayMs) * 1000, s.queueKb * 1024};
        up_ = {std::max(s.mbps, 20.0) * 1e6, static_cast<uint64_t>(s.delayMs) * 1000, s.queueKb * 1024};
        down_.lossShare = s.lossPercent / 100;
        hostSide_ = open(hostSidePort_);
        viewerSide_ = open(viewerSidePort_);
        thread_ = std::thread([this] { run(); });
    }
    ~Line() {
        stop_ = true;
        thread_.join();
        closesocket(hostSide_);
        closesocket(viewerSide_);
        WSACleanup();
    }
    uint16_t hostSidePort() const { return hostSidePort_; }
    uint16_t viewerSidePort() const { return viewerSidePort_; }
    std::atomic<uint16_t> hostPort{0}, viewerPort{0};

private:
    struct Packet {
        uint64_t arrives;
        std::vector<char> data;
    };
    struct Direction {
        double bitsPerSecond = 0;
        uint64_t delayUs = 0;
        size_t queue = 0;
        uint64_t busyUntil = 0;
        std::deque<Packet> travelling;
        double lossShare = 0;
        std::mt19937 chance{11};

        void take(const char* data, int size) {
            const uint64_t now = steadyUs();
            const double waiting = busyUntil > now ? (busyUntil - now) * bitsPerSecond / 8e6 : 0;
            if (waiting + size > queue) return;  // dropped at the full queue
            if (lossShare > 0 && std::uniform_real_distribution<double>(0, 1)(chance) < lossShare) return;
            busyUntil = std::max(busyUntil, now) + static_cast<uint64_t>(size * 8e6 / bitsPerSecond);
            travelling.push_back({busyUntil + delayUs, std::vector<char>(data, data + size)});
        }
        void deliver(SOCKET from, uint16_t port) {
            sockaddr_in to{};
            to.sin_family = AF_INET;
            to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            to.sin_port = htons(port);
            while (!travelling.empty() && travelling.front().arrives <= steadyUs()) {
                const auto& p = travelling.front().data;
                if (port)
                    sendto(from, p.data(), static_cast<int>(p.size()), 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
                travelling.pop_front();
            }
        }
    };

    static SOCKET open(uint16_t& port) {
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        const int room = 8 * 1024 * 1024;
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&room), sizeof room);
        setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&room), sizeof room);
        BOOL report = FALSE;
        DWORD ignored = 0;
        WSAIoctl(s, SIO_UDP_CONNRESET, &report, sizeof report, nullptr, 0, &ignored, nullptr, nullptr);
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(s, reinterpret_cast<sockaddr*>(&local), sizeof local);
        int length = sizeof local;
        getsockname(s, reinterpret_cast<sockaddr*>(&local), &length);
        port = ntohs(local.sin_port);
        u_long nonBlocking = 1;
        ioctlsocket(s, FIONBIO, &nonBlocking);
        return s;
    }
    void run() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        std::vector<char> buffer(65536);
        while (!stop_) {
            fd_set ready;
            FD_ZERO(&ready);
            FD_SET(hostSide_, &ready);
            FD_SET(viewerSide_, &ready);
            timeval wait{0, 1000};
            select(0, &ready, nullptr, nullptr, &wait);
            for (int n; (n = recv(hostSide_, buffer.data(), static_cast<int>(buffer.size()), 0)) > 0;)
                down_.take(buffer.data(), n);
            for (int n; (n = recv(viewerSide_, buffer.data(), static_cast<int>(buffer.size()), 0)) > 0;)
                up_.take(buffer.data(), n);
            down_.deliver(viewerSide_, viewerPort);
            up_.deliver(hostSide_, hostPort);
        }
    }

    SOCKET hostSide_{}, viewerSide_{};
    uint16_t hostSidePort_ = 0, viewerSidePort_ = 0;
    Direction down_, up_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

// Only the way through the relay is offered: the candidates are pointed at it.
bool throughLine(net::Json& body, uint16_t relayPort, std::atomic<uint16_t>& realPort) {
    const std::string kind = body.value("k", "");
    if (kind == "cand") {
        std::istringstream in(body.value("cand", ""));
        std::vector<std::string> t;
        for (std::string word; in >> word;) t.push_back(word);
        if (t.size() < 8 || (t[2] != "UDP" && t[2] != "udp") || t[7] != "host" || t[4].find(':') != std::string::npos)
            return false;
        if (realPort) return false;  // one is enough
        realPort = static_cast<uint16_t>(std::stoi(t[5]));
        t[4] = "127.0.0.1";
        t[5] = std::to_string(relayPort);
        std::string out;
        for (const auto& word : t) out += (out.empty() ? "" : " ") + word;
        body["cand"] = out;
        return true;
    }
    std::istringstream in(body.value("sdp", ""));
    std::string out;
    for (std::string line; std::getline(in, line);)
        if (line.rfind("a=candidate", 0) != 0 && line.rfind("a=end-of-candidates", 0) != 0) out += line + "\n";
    body["sdp"] = out;
    return true;
}

double percentile(std::vector<double> v, double share) {
    if (v.empty()) return -1;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, static_cast<size_t>(share * v.size()))];
}

}  // namespace

Result run(const Scenario& s) {
    Result result;
    net::initNetworking();
    rtc::SctpSettings settings = net::sctpSettings();
    if (s.sendBufferKb) settings.sendBufferSize = s.sendBufferKb * 1024;
    if (s.congestionModule >= 0) settings.congestionControlModule = s.congestionModule;
    rtc::SetSctpSettings(settings);
    timeBeginPeriod(1);
    Line line(s);

    std::mutex mutex;
    std::vector<double> latencies, pings;
    std::unordered_map<uint32_t, size_t> sizes;
    std::unordered_set<uint32_t> keys;  // the frames that are key frames
    uint64_t arrivedBytes = 0, openedUs = 0;
    std::atomic<uint64_t> busyFrom{UINT64_MAX}, busyTo{UINT64_MAX};
    std::atomic<bool> keyWanted{true}, hostOpen{false}, viewerOpen{false};
    std::atomic<uint64_t> unanswered{0};  // when the oldest ping still waiting was sent
    std::atomic<int> lastTripMs{0}, bestTripMs{1 << 30};
    video::RateController rate;
    rate.setRange(600'000, s.maxMbps * 1'000'000);

    std::shared_ptr<net::Peer> host, viewer;
    std::unique_ptr<video::VideoReceiver> receiver;

    net::Peer::Callbacks h;
    h.signal = [&](const net::Json& body) {
        net::Json b = body;
        // what the host says is for the viewer, which will send to the viewer's side
        if (throughLine(b, line.viewerSidePort(), line.hostPort)) viewer->handleSignal(b);
    };
    h.open = [&] { hostOpen = true; };
    h.lost = [](const std::string&) {};
    h.message = [&](net::Chan channel, rtc::message_variant&& data) {
        if (channel != net::Chan::Control || !std::holds_alternative<std::string>(data)) return;
        const std::string& m = std::get<std::string>(data);
        if (m == "k") {
            keyWanted = true;
            std::lock_guard lock(mutex);
            if (steadyUs() >= busyFrom && steadyUs() < busyTo) ++result.keyRequests;
        } else if (m == "l") {
            rate.lost();
        } else if (!m.empty() && m[0] == 'a') {
            rate.received(static_cast<uint32_t>(std::stoul(m.substr(1))), steadyUs());
        } else if (!m.empty() && m[0] == 'o') {
            const uint64_t t0 = std::stoull(m.substr(1)), now = steadyUs();
            lastTripMs = static_cast<int>((now - t0) / 1000);
            bestTripMs = std::min(bestTripMs.load(), lastTripMs.load());
            if (t0 >= unanswered) unanswered = 0;
            std::lock_guard lock(mutex);
            if (t0 >= busyFrom && t0 < busyTo) pings.push_back((now - t0) / 1000.0);
        }
    };
    net::Peer::Callbacks v;
    v.signal = [&](const net::Json& body) {
        net::Json b = body;
        if (throughLine(b, line.hostSidePort(), line.viewerPort)) host->handleSignal(b);
    };
    v.open = [&] { viewerOpen = true; };
    v.lost = [](const std::string&) {};
    v.message = [&](net::Chan channel, rtc::message_variant&& data) {
        if (channel == net::Chan::Video && std::holds_alternative<rtc::binary>(data)) {
            const auto& b = std::get<rtc::binary>(data);
            receiver->push(reinterpret_cast<const uint8_t*>(b.data()), b.size());
        } else if (channel == net::Chan::Control && std::holds_alternative<std::string>(data)) {
            const std::string& m = std::get<std::string>(data);
            if (!m.empty() && m[0] == 'p') viewer->sendText(net::Chan::Control, "o" + m.substr(1));
        }
    };
    receiver = std::make_unique<video::VideoReceiver>(
        [&] { viewer->sendText(net::Chan::Control, "k"); }, [&] { viewer->sendText(net::Chan::Control, "l"); },
        [&](uint32_t frame, uint64_t captureUs) {
            if (s.feedback) viewer->sendText(net::Chan::Control, "a" + std::to_string(frame));
            const uint64_t now = steadyUs();
            std::lock_guard lock(mutex);
            if (result.firstPictureMs < 0 && openedUs && keys.count(frame)) result.firstPictureMs = (now - openedUs) / 1000.0;
            if (captureUs < busyFrom || captureUs >= busyTo) return;
            latencies.push_back((now - captureUs) / 1000.0);
            arrivedBytes += sizes[frame];
        });

    net::PeerOptions options;
    options.sessionId = "netsim";
    options.offerer = true;
    host = net::Peer::create(options, h);
    options.offerer = false;
    viewer = net::Peer::create(options, v);
    host->startOffer();
    const uint64_t giveUp = steadyMs() + 10000;
    while ((!hostOpen || !viewerOpen) && steadyMs() < giveUp) Sleep(10);
    result.connected = hostOpen && viewerOpen;

    if (result.connected) {
        std::mt19937 random(7);
        std::uniform_real_distribution<double> spread(0.8, 1.25);
        const uint64_t interval = 1'000'000 / s.fps, start = steadyUs();
        receiver->reset();  // as a session does when the other side has accepted
        {
            std::lock_guard lock(mutex);
            openedUs = start;
        }
        const uint64_t from = start + s.quietSeconds * 1'000'000ull, to = from + s.busySeconds * 1'000'000ull, end = to + 5'000'000;
        busyFrom = from;
        busyTo = to;
        Bytes frame(std::max(kVideoChunkPayload * 40, s.keyKb * 1024), 0x5A);
        uint32_t id = 0;
        uint64_t nextImage = start, nextSlot = start, imageUs = start, lastSent = 0, lastPing = 0, lastBeat = start;
        bool pending = false;
        while (steadyUs() < end) {
            const uint64_t now = steadyUs();
            const bool busy = now >= from && now < to;
            if (now >= nextImage) {
                nextImage = std::max(nextImage + interval, now);
                if (busy || now - lastSent > 1'000'000) pending = true, imageUs = now;
            }
            if ((pending || keyWanted) && now >= nextSlot) {
                if (rate.maySend(now, host->buffered(net::Chan::Video))) {
                    const bool key = keyWanted.exchange(false);
                    size_t size = busy ? static_cast<size_t>(rate.bitrate() / 8.0 / s.fps * spread(random)) : 1500;
                    if (key) size = s.keyKb ? s.keyKb * 1024 : std::max<size_t>(size * 6, 60'000);
                    size = std::clamp<size_t>(size, 200, frame.size());
                    VideoChunkHeader header{};
                    header.magic = 'V';
                    header.flags = key ? kVideoKeyFrame : 0;
                    header.frameId = ++id;
                    header.frameBytes = static_cast<uint32_t>(size);
                    header.chunks = static_cast<uint16_t>((size + kVideoChunkPayload - 1) / kVideoChunkPayload);
                    header.captureUs = pending ? imageUs : now;
                    header.width = 1920;
                    header.height = 1080;
                    {
                        std::lock_guard lock(mutex);
                        sizes[id] = size;
                        if (key) keys.insert(id), ++result.keyFrames;
                    }
                    for (uint16_t i = 0; i < header.chunks; ++i) {
                        header.chunk = i;
                        const size_t offset = static_cast<size_t>(i) * kVideoChunkPayload;
                        host->sendBinary(net::Chan::Video, &header, sizeof header, frame.data() + offset,
                                         std::min(kVideoChunkPayload, size - offset));
                    }
                    rate.sent(id, size, now);
                    pending = false;
                    lastSent = now;
                    nextSlot = now + interval * 9 / 10;
                } else {
                    nextSlot = now + (rate.feedback() ? 2000 : interval);
                }
            }
            rate.update(now);
            if (now - lastPing >= 100'000) {
                lastPing = now;
                if (!unanswered) unanswered = now;
                host->sendText(net::Chan::Control, "p" + std::to_string(now));
            }
            if (s.pingHints && now - lastBeat >= 1'000'000) {
                lastBeat = now;
                const uint64_t waiting = unanswered ? (now - unanswered) / 1000 : 0;
                if (bestTripMs < (1 << 30))
                    rate.slowPing(std::max<int>(lastTripMs, static_cast<int>(waiting)) - bestTripMs);
            }
            Sleep(1);
        }
        std::lock_guard lock(mutex);
        result.medianMs = percentile(latencies, 0.5);
        result.p95Ms = percentile(latencies, 0.95);
        result.worstMs = percentile(latencies, 1.0);
        result.pingP95Ms = percentile(pings, 0.95);
        result.fps = latencies.size() / static_cast<double>(s.busySeconds);
        result.mbps = arrivedBytes * 8.0 / s.busySeconds / 1e6;
        result.lateShare =
            latencies.empty()
                ? 1
                : std::count_if(latencies.begin(), latencies.end(), [](double l) { return l > 250; }) /
                      static_cast<double>(latencies.size());
    }
    host->close();
    viewer->close();
    receiver.reset();
    timeEndPeriod(1);
    rtc::SetSctpSettings(net::sctpSettings());
    return result;
}

}  // namespace netsim
