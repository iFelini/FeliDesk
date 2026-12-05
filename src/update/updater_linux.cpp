// Updates of the AppImage from the "linux-x.y.z" releases of the repository, read without any account.
// The new file is put in place of the running one only if it carries a signature made with the
// publisher's own key, for exactly that version, and only when the user asks. The other packages of
// Linux are not updated by the program.
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>

#include <json.hpp>

#include "core/json.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "update/updater.h"

extern char** environ;

namespace fd::update {
namespace {

using Json = nlohmann::json;
constexpr auto kCheckEvery = std::chrono::hours(6);
constexpr size_t kMaxImage = 300 << 20;
constexpr size_t kMaxList = 4 << 20;

std::string text(const Json& j, const char* key) {
    return j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string();
}

std::string hashOf(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return {};
    crypto::Sha256 hash;
    std::vector<char> block(256 * 1024);
    while (in) {
        in.read(block.data(), static_cast<std::streamsize>(block.size()));
        if (in.gcount() > 0) hash.update(block.data(), static_cast<size_t>(in.gcount()));
    }
    if (!in.eof()) return {};
    const auto digest = hash.finish();
    return hexEncode(digest.data(), digest.size());
}

}  // namespace

// curl, without a shell: HTTPS only, also after a redirect, with a limit on size and time.
int curlExchange(const Request& request, const std::function<void(uint64_t)>& progress, const std::atomic<bool>& stop) {
    std::vector<std::string> args = {
        "curl", "--silent", "--location", "--max-redirs", "5", "--proto", "=https", "--proto-redir", "=https",
        "--connect-timeout", "15", "--max-time", request.asset ? "1800" : "30",
        "--max-filesize", std::to_string(request.limit), "--user-agent", "FeliDesk",
        "--header", request.asset ? "Accept: application/octet-stream" : "Accept: application/vnd.github+json",
        "--header", "X-GitHub-Api-Version: 2022-11-28",
        "--output", pathUtf8(request.file), "--write-out", "%{http_code}", "--", request.url};
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    int answer[2];
    if (::pipe2(answer, O_CLOEXEC) != 0) return 0;
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, answer[1], STDOUT_FILENO);
    pid_t pid = 0;
    const int failed = posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    ::close(answer[1]);
    if (failed) {
        ::close(answer[0]);
        FD_WARN("update: curl cannot be started");
        return 0;
    }
    int status = 0;
    bool cancelled = false;
    while (::waitpid(pid, &status, WNOHANG) == 0) {
        std::error_code ec;
        const auto size = fs::file_size(request.file, ec);
        if (!ec) {
            if (progress) progress(size);
            cancelled = size > request.limit;  // the server did not say how long the answer is
        }
        cancelled = cancelled || stop;
        if (cancelled) {
            ::kill(pid, SIGKILL);
            ::waitpid(pid, &status, 0);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    char code[8] = {};
    const ssize_t n = ::read(answer[0], code, sizeof(code) - 1);
    ::close(answer[0]);
    if (cancelled || !WIFEXITED(status) || WEXITSTATUS(status) != 0 || n <= 0) return 0;
    return std::atoi(code);
}

std::string signedMessage(const std::string& version, const std::string& sha256Hex) {
    return "FeliDesk-update-v1\n" + version + "\n" + sha256Hex;
}

Updater::Updater(Options options, std::function<void()> changed)
    : options_(std::move(options)), changed_(std::move(changed)) {
    if (!options_.transport) options_.transport = curlExchange;
    if (!options_.enabled || options_.publicKey.size() != 64 || options_.repository.empty() ||
        options_.appImage.empty() || ::access(options_.appImage.parent_path().c_str(), W_OK) != 0)
        return;  // stays Unavailable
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
            if (command == Command::Check) doCheck();
            if (command == Command::Install) doInstall();
        } catch (const std::exception& e) {
            FD_WARN("update: {}", e.what());
            set([](Snapshot& s) { s.error = "network"; });
        }
        if (command == Command::Check) next = std::chrono::steady_clock::now() + kCheckEvery;
    }
}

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
    std::error_code ec;
    fs::create_directories(options_.dataDirectory / "updates", ec);
    Request ask;
    // the releases of Linux are not the "latest" one of the repository, which is Windows': all are read
    ask.url = "https://api.github.com/repos/" + options_.repository + "/releases?per_page=30";
    ask.file = options_.dataDirectory / "updates" / "releases.json";
    ask.limit = kMaxList;
    fs::remove(ask.file, ec);
    const int status = options_.transport(ask, {}, stop_);
    if (status == 404) return keep("access");
    // without an account GitHub answers only so many times an hour to each network
    if (status == 403 || status == 429) return keep("limit");
    if (status != 200) return keep("network");
    const auto body = readFile(ask.file, kMaxList);
    if (!body) return keep("network");
    const Json list = parseJson(std::string(body->begin(), body->end()));
    if (!list.is_array()) return keep("network");

    const std::string prefix = "https://api.github.com/repos/" + options_.repository + "/releases/assets/";
    std::optional<Release> best;
    for (const Json& j : list) {
        if (!j.is_object() || (j.contains("draft") && j["draft"] == true)) continue;
        std::string version = text(j, "tag_name");
        if (version.rfind("linux-", 0) != 0) continue;
        version.erase(0, 6);
        const auto order = compareVersions(version, best ? best->version : options_.currentVersion);
        if (!order || *order <= 0 || !j.contains("assets") || !j["assets"].is_array()) continue;
        Release found{version, "", "", 0};
        const std::string name = "FeliDesk-" + version + "-x86_64.AppImage";
        for (const Json& a : j["assets"]) {
            if (!a.is_object()) continue;
            const std::string url = text(a, "url"), file = text(a, "name");
            if (url.rfind(prefix, 0) != 0) continue;  // only files of this repository
            if (file == name) {
                found.setupUrl = url;
                if (a.contains("size") && a["size"].is_number_unsigned()) found.size = a["size"].get<uint64_t>();
            }
            if (file == name + ".sig") found.signatureUrl = url;
        }
        if (!found.setupUrl.empty() && !found.signatureUrl.empty()) best = found;
    }
    release_ = best;
    set([&](Snapshot& s) {
        s.state = best ? State::Available : State::UpToDate;
        s.latest = best ? best->version : std::string();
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
    std::error_code ec;
    fs::create_directories(options_.dataDirectory / "updates", ec);

    Request ask{release.signatureUrl, true, options_.dataDirectory / "updates" / "signature", 4096};
    fs::remove(ask.file, ec);
    if (options_.transport(ask, {}, stop_) != 200) return fail("network");
    const auto raw = readFile(ask.file, 4096);
    if (!raw) return fail("network");
    std::string encoded(raw->begin(), raw->end());
    while (!encoded.empty() && std::isspace(static_cast<unsigned char>(encoded.back()))) encoded.pop_back();
    const auto signature = base64Decode(encoded);
    if (!signature) return fail("signature");

    // beside the running one, so that putting it in its place is a single rename
    const fs::path target = options_.appImage.parent_path() / ".FeliDesk-update.AppImage";
    fs::remove(target, ec);
    Request download{release.setupUrl, true, target, kMaxImage};
    auto progress = [this, &release](uint64_t done) {
        const int percent = release.size ? static_cast<int>(std::min<uint64_t>(done * 100 / release.size, 100)) : 0;
        if (percent != snapshot().percent) set([percent](Snapshot& s) { s.percent = percent; });
    };
    if (options_.transport(download, progress, stop_) != 200) {
        fs::remove(target, ec);
        return fail("network");
    }
    const std::string hash = hashOf(target);
    if (hash.empty() ||
        !crypto::verifySignature(options_.publicKey, signedAppImageMessage(release.version, hash), *signature)) {
        fs::remove(target, ec);
        FD_WARN("update {} refused: the signature does not match", release.version);
        return fail("signature");
    }
    if (::chmod(target.c_str(), 0755) != 0 || std::rename(target.c_str(), options_.appImage.c_str()) != 0) {
        fs::remove(target, ec);
        return fail("write");
    }
    set([](Snapshot& s) { s.state = State::Installing; });
    FD_INFO("installing update {}", release.version);
    if (!(options_.launch && options_.launch(options_.appImage))) fail("launch");
}

}  // namespace fd::update
