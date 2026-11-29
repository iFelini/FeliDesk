#include "update/updater.h"

#include <chrono>
#include <cstdio>

#include <json.hpp>

#include "core/json.h"
#include "core/log.h"
#include "crypto/crypto.h"

namespace fd::update {
namespace {

using Json = nlohmann::json;
constexpr auto kCheckEvery = std::chrono::hours(6);
constexpr size_t kMaxSetup = 200 << 20;

std::string encode(const std::string& value) {
    std::string out;
    for (unsigned char c : value) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.') {
            out += static_cast<char>(c);
        } else {
            char hex[4];
            std::snprintf(hex, sizeof hex, "%%%02X", c);
            out += hex;
        }
    }
    return out;
}

Json parse(const std::string& body) {
    Json j = parseJson(body);
    return j.is_object() ? j : Json::object();
}

std::string text(const Json& j, const char* key) {
    return j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string();
}

HttpRequest form(const std::string& url, const std::string& body) {
    HttpRequest r;
    r.method = "POST";
    r.url = url;
    r.body = body;
    r.headers = {{"Accept", "application/json"}, {"Content-Type", "application/x-www-form-urlencoded"}};
    return r;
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
    if (!options_.enabled || options_.clientId.empty() || options_.publicKey.size() != 64 ||
        options_.repository.empty())
        return;  // stays Unavailable
    loadToken();
    snapshot_.state = token_.access.empty() ? State::SignedOut : State::UpToDate;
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

void Updater::signIn() {
    cancel_ = false;
    post(Command::SignIn);
}
void Updater::cancelSignIn() {
    cancel_ = true;
    cv_.notify_all();
}
void Updater::signOut() {
    cancel_ = true;
    post(Command::SignOut);
}
void Updater::check() { post(Command::Check); }
void Updater::install() {
    cancel_ = false;
    post(Command::Install);
}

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
                case Command::SignIn: doSignIn(); break;
                case Command::Check: doCheck(); break;
                case Command::Install: doInstall(); break;
                case Command::SignOut:
                    forgetToken();
                    release_.reset();
                    set([](Snapshot& s) { s = {}, s.state = State::SignedOut; });
                    break;
                default: break;
            }
        } catch (const std::exception& e) {
            FD_WARN("update: {}", e.what());
            set([](Snapshot& s) { s.error = "network"; });
        }
        if (command == Command::Check || command == Command::SignIn)
            next = std::chrono::steady_clock::now() + kCheckEvery;
    }
}

bool Updater::waitFor(unsigned units) {
    std::unique_lock lock(mutex_);
    cv_.wait_for(lock, std::chrono::milliseconds(units * options_.pollUnitMs),
                 [this] { return stop_.load() || cancel_.load(); });
    return !stop_ && !cancel_;
}

HttpResponse Updater::send(HttpRequest request) const { return httpsFollow(std::move(request), options_.transport); }

void Updater::doSignIn() {
    auto signedOut = [this](const char* error) {
        set([error](Snapshot& s) {
            s = {};
            s.state = State::SignedOut;
            s.error = error;
        });
    };
    const std::string id = encode(options_.clientId);
    const HttpResponse start = send(form("https://github.com/login/device/code", "client_id=" + id));
    const Json code = parse(start.body);
    const std::string device = text(code, "device_code"), user = text(code, "user_code"),
                      uri = text(code, "verification_uri");
    if (start.status != 200 || device.empty() || user.empty() || httpsHost(uri) != "github.com")
        return signedOut(start.status ? "login" : "network");
    set([&](Snapshot& s) {
        s = {};
        s.state = State::SigningIn;
        s.userCode = user;
        s.verificationUri = uri;
    });
    unsigned interval = static_cast<unsigned>(std::max(1, code.value("interval", 5)));
    int left = code.value("expires_in", 900);
    while (left > 0) {
        if (!waitFor(interval)) return signedOut("");
        left -= static_cast<int>(interval);
        const HttpResponse poll = send(form("https://github.com/login/oauth/access_token",
                                            "client_id=" + id + "&device_code=" + encode(device) +
                                                "&grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code"));
        if (!poll.status) continue;  // try again at the next turn
        const Json answer = parse(poll.body);
        if (const std::string access = text(answer, "access_token"); !access.empty()) {
            const int lifetime = answer.value("expires_in", 0);
            token_ = {access, text(answer, "refresh_token"), lifetime ? unixSeconds() + lifetime : 0};
            saveToken();
            return doCheck();
        }
        const std::string why = text(answer, "error");
        if (why == "slow_down")
            interval += 5;
        else if (why != "authorization_pending")
            return signedOut(why == "expired_token" ? "expired" : "login");
    }
    signedOut("expired");
}

bool Updater::refresh() {
    if (token_.refresh.empty()) return false;
    const HttpResponse r = send(form("https://github.com/login/oauth/access_token",
                                     "client_id=" + encode(options_.clientId) +
                                         "&grant_type=refresh_token&refresh_token=" + encode(token_.refresh)));
    const Json answer = parse(r.body);
    const std::string access = text(answer, "access_token");
    if (access.empty()) return false;
    const int lifetime = answer.value("expires_in", 0);
    token_ = {access, text(answer, "refresh_token"), lifetime ? unixSeconds() + lifetime : 0};
    saveToken();
    return true;
}

void Updater::doCheck() {
    if (token_.access.empty()) return set([](Snapshot& s) { s.state = State::SignedOut; });
    set([](Snapshot& s) {
        s.state = State::Checking;
        s.error.clear();
        s.userCode.clear();
    });
    // a failed look leaves what was known before
    auto keep = [this](const char* error) {
        set([&](Snapshot& s) {
            s.state = release_ ? State::Available : State::UpToDate;
            s.error = error;
        });
    };
    if (token_.expiresAt && token_.expiresAt - 120 < unixSeconds()) refresh();
    auto ask = [this] {
        HttpRequest r;
        r.url = "https://api.github.com/repos/" + options_.repository + "/releases/latest";
        r.headers = {{"Accept", "application/vnd.github+json"},
                     {"Authorization", "Bearer " + token_.access},
                     {"X-GitHub-Api-Version", "2022-11-28"}};
        return send(std::move(r));
    };
    HttpResponse response = ask();
    if (response.status == 401 && refresh()) response = ask();
    if (response.status == 401) {
        forgetToken();
        release_.reset();
        return set([](Snapshot& s) {
            s = {};
            s.state = State::SignedOut;
            s.error = "expired";
        });
    }
    if (response.status == 404 || response.status == 403) return keep("access");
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
    if (token_.expiresAt && token_.expiresAt - 300 < unixSeconds()) refresh();
    auto asset = [this](const std::string& url) {
        HttpRequest r;
        r.url = url;
        r.headers = {{"Accept", "application/octet-stream"},
                     {"Authorization", "Bearer " + token_.access},
                     {"X-GitHub-Api-Version", "2022-11-28"}};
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
        return !stop_ && !cancel_;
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

void Updater::saveToken() {
    const std::string plain =
        Json{{"access", token_.access}, {"refresh", token_.refresh}, {"expires", token_.expiresAt}}.dump();
    if (auto sealed = crypto::dpapiProtect(Bytes(plain.begin(), plain.end())))
        writeFileAtomic(options_.dataDirectory / L"github.bin", sealed->data(), sealed->size());
}

void Updater::loadToken() {
    const auto raw = readFile(options_.dataDirectory / L"github.bin");
    if (!raw) return;
    const auto plain = crypto::dpapiUnprotect(*raw);
    if (!plain) return;
    const Json j = parse(std::string(plain->begin(), plain->end()));
    token_ = {text(j, "access"), text(j, "refresh"), j.value("expires", int64_t{0})};
}

void Updater::forgetToken() {
    token_ = {};
    std::error_code ec;
    fs::remove(options_.dataDirectory / L"github.bin", ec);
}

}  // namespace fd::update
