#include "core/config.h"
#include "core/json.h"

#include <algorithm>

#include "core/fileio.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "session/protocol.h"

namespace fd {

Json Permissions::toJson() const {
    return {{"view", view},   {"control", control},     {"audio", audio},
            {"files", files}, {"clipboard", clipboard}, {"shared", shared}};
}

Permissions Permissions::fromJson(const Json& j) {
    Permissions p{false, false, false, false, false};
    if (!j.is_object()) return p;
    auto flag = [&](const char* k) { return j.contains(k) && j[k].is_boolean() && j[k].get<bool>(); };
    p.view = flag("view");
    p.control = flag("control");
    p.audio = flag("audio");
    p.files = flag("files");
    p.clipboard = flag("clipboard");
    p.shared = flag("shared");
    return p;
}

namespace {

template <class T>
void read(const Json& j, const char* key, T& out) {
    auto it = j.find(key);
    if (it == j.end()) return;
    try {
        out = it->get<T>();
    } catch (const std::exception&) {
    }
}

std::string sealString(const std::string& plain) {
    if (plain.empty()) return {};
    auto sealed = crypto::sealSecret(Bytes(plain.begin(), plain.end()));
    return sealed ? base64Encode(*sealed) : std::string();
}

std::string openString(const std::string& sealed) {
    if (sealed.empty()) return {};
    auto raw = base64Decode(sealed);
    auto plain = raw ? crypto::unsealSecret(*raw) : std::nullopt;
    return plain ? std::string(plain->begin(), plain->end()) : std::string();
}

}  // namespace

Config::Config(fs::path directory) : dir_(std::move(directory)) {
    std::error_code ec;
    fs::create_directories(dir_, ec);
    load();
}

Settings Config::settings() const {
    std::lock_guard lock(mutex_);
    return settings_;
}
std::vector<DeviceEntry> Config::devices() const {
    std::lock_guard lock(mutex_);
    return devices_;
}
std::vector<TrustedEntry> Config::trusted() const {
    std::lock_guard lock(mutex_);
    return trusted_;
}

void Config::load() {
    settings_.deviceName = computerName();
    auto raw = readFile(dir_ / L"settings.json");
    if (!raw) {
        std::error_code ec;
        firstRun_ = !fs::exists(dir_ / L"settings.json", ec) && !fs::exists(dir_ / L"identity.bin", ec);
        return;
    }
    Json root = parseJson({reinterpret_cast<const char*>(raw->data()), raw->size()});
    if (!root.is_object()) {
        FD_WARN("settings.json is not valid; defaults are used and the old file is kept as .bad");
        std::error_code copyError;
        fs::copy_file(dir_ / "settings.json", dir_ / "settings.json.bad", fs::copy_options::overwrite_existing,
                      copyError);
        return;
    }
    const Json s = root.value("settings", Json::object());
    Settings& c = settings_;
    read(s, "language", c.language);
    read(s, "deviceName", c.deviceName);
    read(s, "serverUrl", c.serverUrl);
    // up to 1.12.1 the key was written as it is: still read, sealed at the next save
    std::string keySealed;
    read(s, "serverKey", c.serverKey);
    read(s, "serverKeySealed", keySealed);
    if (!keySealed.empty()) c.serverKey = openString(keySealed);
    read(s, "hostServer", c.hostServer);
    read(s, "serverPort", c.serverPort);
    read(s, "serverRelay", c.serverRelay);
    read(s, "serverPublicAddress", c.serverPublicAddress);
    read(s, "stunServer", c.stunServer);
    read(s, "turnUrl", c.turnUrl);
    read(s, "turnUser", c.turnUser);
    std::string turnSealed;
    read(s, "turnPasswordSealed", turnSealed);
    c.turnPassword = openString(turnSealed);
    read(s, "allowIncoming", c.allowIncoming);
    read(s, "codeSkipsApproval", c.codeSkipsApproval);
    read(s, "renewCodeAfterSession", c.renewCodeAfterSession);
    read(s, "lockAfterSession", c.lockAfterSession);
    if (s.contains("defaultPermissions")) c.defaultPermissions = Permissions::fromJson(s["defaultPermissions"]);
    read(s, "unattendedEnabled", c.unattendedEnabled);
    read(s, "unattendedSecret", c.unattendedSecret);
    if (s.contains("unattendedPermissions"))
        c.unattendedPermissions = Permissions::fromJson(s["unattendedPermissions"]);
    // Up to 1.12.2 the access to the whole file system was saved as proposed. It is turned off once in the
    // settings those versions wrote; an unattended access already in use is left as the owner set it up, and
    // so are the devices that were authorised. What the owner chooses from now on stays.
    if (!s.contains("fileAccessOffByDefault")) {
        c.defaultPermissions.files = false;
        if (!c.unattendedEnabled) c.unattendedPermissions.files = false;
    }
    int q = static_cast<int>(c.quality);
    read(s, "quality", q);
    c.quality = static_cast<Quality>(std::clamp(q, 0, 3));
    read(s, "maxHeight", c.maxHeight);
    read(s, "fps", c.fps);
    read(s, "preferHevc", c.preferHevc);
    read(s, "playAudio", c.playAudio);
    read(s, "syncClipboard", c.syncClipboard);
    read(s, "physicalKeys", c.physicalKeys);
    read(s, "pictureAtOnce", c.pictureAtOnce);
    read(s, "downloadDir", c.downloadDir);
    read(s, "sharedFolder", c.sharedFolder);
    read(s, "startWithWindows", c.startWithWindows);
    read(s, "minimizeToTray", c.minimizeToTray);
    read(s, "seenVersion", c.seenVersion);
    read(s, "updatePopup", c.updatePopup);
    c.serverPort = std::clamp(c.serverPort, 1, 65535);
    c.fps = normalizedFps(c.fps);

    for (const Json& d : root.value("devices", Json::array())) {
        DeviceEntry e;
        read(d, "id", e.id);
        read(d, "name", e.name);
        read(d, "alias", e.alias);
        read(d, "publicKey", e.publicKey);
        read(d, "favorite", e.favorite);
        read(d, "lastConnected", e.lastConnected);
        if (!e.id.empty()) devices_.push_back(std::move(e));
    }
    const Json audio = root.value("audio", Json::object());
    for (const auto& [id, a] : audio.items()) {
        if (!a.is_object() || audio_.size() >= 100) continue;
        AudioChoices choices;
        read(a, "volume", choices.volume);
        read(a, "muted", choices.muted);
        choices.volume = std::clamp(choices.volume, 0.0f, 1.0f);
        const Json apps = a.value("apps", Json::object());
        for (const auto& [app, v] : apps.items()) {
            if (!v.is_object() || choices.apps.size() >= 64) continue;
            AppVolume volume;
            read(v, "volume", volume.volume);
            read(v, "muted", volume.muted);
            volume.volume = std::clamp(volume.volume, 0.0f, 1.0f);
            choices.apps[app] = volume;
        }
        audio_[id] = std::move(choices);
    }
    // The authorisation list is sealed with DPAPI so it cannot be edited as plain text.
    std::string sealed;
    read(root, "trustedSealed", sealed);
    Json trusted = parseJson(openString(sealed));
    if (trusted.is_array()) {
        for (const Json& t : trusted) {
            TrustedEntry e;
            read(t, "publicKey", e.publicKey);
            read(t, "id", e.id);
            read(t, "name", e.name);
            if (t.contains("permissions")) e.permissions = Permissions::fromJson(t["permissions"]);
            read(t, "added", e.added);
            read(t, "lastSeen", e.lastSeen);
            if (!e.publicKey.empty()) trusted_.push_back(std::move(e));
        }
    }
}

void Config::save() {
    std::lock_guard saveLock(saveMutex_);
    Json root;
    {
        std::lock_guard lock(mutex_);
        const Settings& c = settings_;
        root["settings"] = {{"language", c.language},
                            {"deviceName", c.deviceName},
                            {"serverUrl", c.serverUrl},
                            {"serverKeySealed", sealString(c.serverKey)},
                            {"hostServer", c.hostServer},
                            {"serverPort", c.serverPort},
                            {"serverRelay", c.serverRelay},
                            {"serverPublicAddress", c.serverPublicAddress},
                            {"stunServer", c.stunServer},
                            {"turnUrl", c.turnUrl},
                            {"turnUser", c.turnUser},
                            {"turnPasswordSealed", sealString(c.turnPassword)},
                            {"allowIncoming", c.allowIncoming},
                            {"codeSkipsApproval", c.codeSkipsApproval},
                            {"renewCodeAfterSession", c.renewCodeAfterSession},
                            {"lockAfterSession", c.lockAfterSession},
                            {"defaultPermissions", c.defaultPermissions.toJson()},
                            {"fileAccessOffByDefault", true},
                            {"unattendedEnabled", c.unattendedEnabled},
                            {"unattendedSecret", c.unattendedSecret},
                            {"unattendedPermissions", c.unattendedPermissions.toJson()},
                            {"quality", static_cast<int>(c.quality)},
                            {"maxHeight", c.maxHeight},
                            {"fps", c.fps},
                            {"preferHevc", c.preferHevc},
                            {"playAudio", c.playAudio},
                            {"syncClipboard", c.syncClipboard},
                            {"physicalKeys", c.physicalKeys},
                            {"pictureAtOnce", c.pictureAtOnce},
                            {"downloadDir", c.downloadDir},
                            {"sharedFolder", c.sharedFolder},
                            {"startWithWindows", c.startWithWindows},
                            {"minimizeToTray", c.minimizeToTray},
                            {"seenVersion", c.seenVersion},
                            {"updatePopup", c.updatePopup}};
        Json devices = Json::array();
        for (const auto& d : devices_)
            devices.push_back({{"id", d.id},
                               {"name", d.name},
                               {"alias", d.alias},
                               {"publicKey", d.publicKey},
                               {"favorite", d.favorite},
                               {"lastConnected", d.lastConnected}});
        root["devices"] = std::move(devices);
        Json audio = Json::object();
        for (const auto& [id, choices] : audio_) {
            Json apps = Json::object();
            for (const auto& [app, v] : choices.apps) apps[app] = {{"volume", v.volume}, {"muted", v.muted}};
            audio[id] = {{"volume", choices.volume}, {"muted", choices.muted}, {"apps", std::move(apps)}};
        }
        root["audio"] = std::move(audio);
        Json trusted = Json::array();
        for (const auto& t : trusted_)
            trusted.push_back({{"publicKey", t.publicKey},
                               {"id", t.id},
                               {"name", t.name},
                               {"permissions", t.permissions.toJson()},
                               {"added", t.added},
                               {"lastSeen", t.lastSeen}});
        root["trustedSealed"] = sealString(trusted.dump(-1, ' ', false, Json::error_handler_t::replace));
    }
    std::string text = root.dump(2, ' ', false, Json::error_handler_t::replace);
    if (!writeFileAtomic(dir_ / L"settings.json", text.data(), text.size())) FD_WARN("could not save settings.json");
}

void Config::recordConnection(const std::string& id, const std::string& name, const std::string& publicKey) {
    {
        std::lock_guard lock(mutex_);
        auto it = std::find_if(devices_.begin(), devices_.end(), [&](const auto& d) { return d.id == id; });
        if (it == devices_.end()) {
            devices_.push_back({id, name, "", publicKey, false, unixSeconds()});
        } else {
            it->name = name;
            if (it->publicKey.empty()) it->publicKey = publicKey;
            it->lastConnected = unixSeconds();
        }
        std::stable_sort(devices_.begin(), devices_.end(),
                         [](const auto& a, const auto& b) { return a.lastConnected > b.lastConnected; });
        // keep every favourite and the 30 most recent other devices
        int others = 0;
        std::erase_if(devices_, [&](const DeviceEntry& d) { return !d.favorite && ++others > 30; });
    }
    save();
}

std::optional<DeviceEntry> Config::device(const std::string& id) const {
    std::lock_guard lock(mutex_);
    for (const auto& d : devices_)
        if (d.id == id) return d;
    return std::nullopt;
}

void Config::setFavorite(const std::string& id, bool favorite) {
    {
        std::lock_guard lock(mutex_);
        for (auto& d : devices_)
            if (d.id == id) d.favorite = favorite;
    }
    save();
}

void Config::setAlias(const std::string& id, const std::string& alias) {
    {
        std::lock_guard lock(mutex_);
        for (auto& d : devices_)
            if (d.id == id) d.alias = alias;
    }
    save();
}

void Config::removeDevice(const std::string& id) {
    {
        std::lock_guard lock(mutex_);
        std::erase_if(devices_, [&](const auto& d) { return d.id == id; });
        audio_.erase(id);
    }
    save();
}

std::optional<AudioChoices> Config::audioChoices(const std::string& deviceId) const {
    std::lock_guard lock(mutex_);
    auto it = audio_.find(deviceId);
    if (it == audio_.end()) return std::nullopt;
    return it->second;
}

void Config::setAudioChoices(const std::string& deviceId, AudioChoices choices) {
    std::erase_if(choices.apps, [](const auto& a) { return a.second.isDefault(); });
    {
        std::lock_guard lock(mutex_);
        if (!choices.muted && choices.volume >= 0.999f && choices.apps.empty())
            audio_.erase(deviceId);
        else
            audio_[deviceId] = std::move(choices);
    }
    save();
}

void Config::upsertDevice(const DeviceEntry& entry) {
    {
        std::lock_guard lock(mutex_);
        auto it = std::find_if(devices_.begin(), devices_.end(), [&](const auto& d) { return d.id == entry.id; });
        if (it == devices_.end())
            devices_.push_back(entry);
        else
            *it = entry;
    }
    save();
}

void Config::trust(const TrustedEntry& entry) {
    {
        std::lock_guard lock(mutex_);
        std::erase_if(trusted_, [&](const auto& t) { return t.publicKey == entry.publicKey; });
        trusted_.push_back(entry);
    }
    save();
}

void Config::revoke(const std::string& publicKey) {
    {
        std::lock_guard lock(mutex_);
        std::erase_if(trusted_, [&](const auto& t) { return t.publicKey == publicKey; });
    }
    save();
}

std::optional<TrustedEntry> Config::findTrusted(const std::string& publicKey) const {
    std::lock_guard lock(mutex_);
    for (const auto& t : trusted_)
        if (t.publicKey == publicKey) return t;
    return std::nullopt;
}

void Config::touchTrusted(const std::string& publicKey) {
    {
        std::lock_guard lock(mutex_);
        for (auto& t : trusted_)
            if (t.publicKey == publicKey) t.lastSeen = unixSeconds();
    }
    save();
}

fs::path Config::downloadDirectory() const {
    std::string custom = settings().downloadDir;
    if (!custom.empty()) return utf8Path(custom);
    return userFolder(UserFolder::Downloads) / "FeliDesk";
}

fs::path Config::sharedFolder() const {
    {
        std::lock_guard lock(mutex_);
        if (!settings_.sharedFolder.empty()) return utf8Path(settings_.sharedFolder);
    }
    const fs::path documents = userFolder(UserFolder::Documents);
    return documents.empty() ? fs::path() : documents / "FeliDesk Condivisa";
}

}  // namespace fd
