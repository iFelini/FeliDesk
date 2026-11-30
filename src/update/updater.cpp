#include "update/updater.h"

#include <chrono>
#include <cctype>

#include <json.hpp>

#include "core/json.h"
#include "core/log.h"
#include "crypto/crypto.h"

namespace fd::update {
namespace {

using Json = nlohmann::json;
constexpr auto kCheckEvery = std::chrono::hours(6);
constexpr size_t kMaxSetup = 200 << 20;

Json parse(const std::string& body) {
    Json j = parseJson(body);
    return j.is_object() ? j : Json::object();
}

std::string text(const Json& j, const char* key) {
    return j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string();
}

}  // namespace

std::string signedMessage(const std::string& version, const std::string& sha256Hex) {
    return "FeliDesk-update-v1\n" + version + "\n" + sha256Hex;
}

std::optional<int> compareVersions(const std::string& a, const std::string& b) {
    auto parts = [](const std::string& v) -> std::optional<std::vector<unsigned long>> {
        std::vector<unsigned long> out{0};
        bool digits = false;
        for (char c : v) {
            if (c >= '0' && c <= '9' && out.back() < 100000) {
                out.back() = out.back() * 10 + static_cast<unsigned long>(c - '0');
                digits = true;
            } else if (c == '.' && digits && out.size() < 4) {
                out.push_back(0);
                digits = false;
            } else {
                return std::nullopt;
            }
        }
        if (!digits) return std::nullopt;
        out.resize(4, 0);
        return out;
    };
    const auto x = parts(a), y = parts(b);
    if (!x || !y) return std::nullopt;
    return *x < *y ? -1 : *x > *y ? 1 : 0;
}

std::string hashFile(HANDLE file) {
    LARGE_INTEGER start{};
    if (!SetFilePointerEx(file, start, nullptr, FILE_BEGIN)) return {};
    crypto::Sha256 hash;
    std::vector<uint8_t> block(256 * 1024);
    while (true) {
        DWORD n = 0;
        if (!ReadFile(file, block.data(), static_cast<DWORD>(block.size()), &n, nullptr)) return {};
        if (!n) break;
        hash.update(block.data(), n);
    }
    const auto digest = hash.finish();
    return hexEncode(digest.data(), digest.size());
}

Updater::Updater(Options options, std::function<void()> changed)
    : options_(std::move(options)), changed_(std::move(changed)) {
    if (!options_.transport) options_.transport = httpsExchange;
    if (!options_.enabled || options_.publicKey.size() != 64 || options_.repository.empty())
        return;  // stays Unavailable
    // up to 1.12.0 a GitHub sign-in was kept here: it is no longer needed
    std::error_code ec;
    fs::remove(options_.dataDirectory / L"github.bin", ec);
    snapshot_.state = State::UpToDate;
    thread_ = std::thread([this] { run(); });
}

Updater::~Updater() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

Snapshot Updater::snapshot() const {
    std::lock_guard lock(mutex_);
    return snapshot_;
}

void Updater::set(const std::function<void(Snapshot&)>& change) {
    {
        std::lock_guard lock(mutex_);
        change(snapshot_);
    }
    if (changed_) changed_();
}

void Updater::post(Command command) {
    {
        std::lock_guard lock(mutex_);
        if (snapshot_.state == State::Unavailable) return;
        pending_ = command;
    }
    cv_.notify_all();
}

void Updater::check() { post(Command::Check); }
void Updater::install() { post(Command::Install); }

void Updater::run() {
    // the first look happens shortly after the start, then every few hours
    auto next = std::chrono::steady_clock::now() + std::chrono::milliseconds(8 * options_.pollUnitMs);
    while (!stop_) {
        Command command;
        {
            std::unique_lock lock(mutex_);
            cv_.wait_until(lock, next, [this] { return stop_ || pending_ != Command::None; });
            command = pending_;
            pending_ = Command::None;
        }
        if (stop_) break;
        if (command == Command::None) {
            if (std::chrono::steady_clock::now() < next) continue;
            command = Command::Check;
        }
        try {
            switch (command) {
                case Command::Check: doCheck(); break;
                case Command::Install: doInstall(); break;
                default: break;
            }
        } catch (const std::exception& e) {
            FD_WARN("update: {}", e.what());
            set([](Snapshot& s) { s.error = "network"; });
        }
        if (command == Command::Check)
            next = std::chrono::steady_clock::now() + kCheckEvery;
    }
}

HttpResponse Updater::send(HttpRequest request) const { return httpsFollow(std::move(request), options_.transport); }

void Updater::doCheck() {
    set([](Snapshot& s) {
        s.state = State::Checking;
        s.error.clear();
    });
    // a failed look leaves what was known before
    auto keep = [this](const char* error) {
        set([&](Snapshot& s) {
            s.state = release_ ? State::Available : State::UpToDate;
            s.error = error;
        });
    };
    HttpRequest ask;
    ask.url = "https://api.github.com/repos/" + options_.repository + "/releases/latest";
    ask.headers = {{"Accept", "application/vnd.github+json"}, {"X-GitHub-Api-Version", "2022-11-28"}};
    const HttpResponse response = send(std::move(ask));
    if (response.status == 404) return keep("access");
    // without an account GitHub answers only so many times an hour to each network
    if (response.status == 403 || response.status == 429) return keep("limit");
    if (response.status != 200) return keep("network");

    const Json j = parse(response.body);
    std::string version = text(j, "tag_name");
    if (!version.empty() && version.front() == 'v') version.erase(0, 1);
    const auto order = compareVersions(version, options_.currentVersion);
    Release release{version, "", ""};
    const std::string prefix = "https://api.github.com/repos/" + options_.repository + "/releases/assets/";
    const std::string name = "FeliDesk-Setup-" + version + ".exe";
    if (j.contains("assets") && j["assets"].is_array())
        for (const Json& a : j["assets"]) {
            if (!a.is_object()) continue;
            const std::string url = text(a, "url"), file = text(a, "name");
            if (url.rfind(prefix, 0) != 0) continue;  // only files of this repository
            if (file == name) release.setupUrl = url;
            if (file == name + ".sig") release.signatureUrl = url;
        }
    if (!order || *order <= 0 || release.setupUrl.empty() || release.signatureUrl.empty()) {
        release_.reset();
        return set([](Snapshot& s) {
            s.state = State::UpToDate;
            s.latest.clear();
        });
    }
    release_ = release;
    set([&](Snapshot& s) {
        s.state = State::Available;
        s.latest = version;
    });
}

void Updater::doInstall() {
    if (!release_) return;
    const Release release = *release_;
    auto fail = [this](const char* error) {
        set([error](Snapshot& s) {
            s.state = State::Available;
            s.error = error;
        });
    };
    set([](Snapshot& s) {
        s.state = State::Downloading;
        s.percent = 0;
        s.error.clear();
    });
    auto asset = [](const std::string& url) {
        HttpRequest r;
        r.url = url;
        r.headers = {{"Accept", "application/octet-stream"}, {"X-GitHub-Api-Version", "2022-11-28"}};
        return r;
    };
    HttpRequest signatureRequest = asset(release.signatureUrl);
    signatureRequest.limit = 4096;
    const HttpResponse signatureAnswer = send(std::move(signatureRequest));
    if (signatureAnswer.status != 200) return fail("network");
    std::string encoded = signatureAnswer.body;
    while (!encoded.empty() && std::isspace(static_cast<unsigned char>(encoded.back()))) encoded.pop_back();
    const auto signature = base64Decode(encoded);
    if (!signature) return fail("signature");

    const fs::path folder = options_.dataDirectory / L"updates";
    std::error_code ec;
    fs::remove_all(folder, ec);  // earlier downloads
    fs::create_directories(folder, ec);
    const fs::path target = folder / utf8Path("FeliDesk-Setup-" + release.version + ".exe");
    HANDLE out = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) return fail("write");
    HttpRequest download = asset(release.setupUrl);
    download.file = out;
    download.limit = kMaxSetup;
    download.progress = [this](uint64_t done, uint64_t total) {
        const int percent = total ? static_cast<int>(done * 100 / total) : 0;
        if (percent != snapshot().percent) set([percent](Snapshot& s) { s.percent = percent; });
        return !stop_;
    };
    const HttpResponse got = send(std::move(download));
    CloseHandle(out);
    if (got.status != 200) {
        fs::remove(target, ec);
        return fail("network");
    }
    // Held open without sharing writes or deletion: what is verified is what gets started.
    HANDLE held = CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (held == INVALID_HANDLE_VALUE) return fail("write");
    const std::string hash = hashFile(held);
    if (hash.empty() ||
        !crypto::verifySignature(options_.publicKey, signedMessage(release.version, hash), *signature)) {
        CloseHandle(held);
        fs::remove(target, ec);
        FD_WARN("update {} refused: the signature does not match", release.version);
        return fail("signature");
    }
    set([](Snapshot& s) { s.state = State::Installing; });
    FD_INFO("installing update {}", release.version);
    const bool started = options_.launch && options_.launch(target);
    CloseHandle(held);
    if (!started) fail("launch");
}

}  // namespace fd::update
