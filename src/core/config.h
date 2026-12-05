// Persistent settings, address book (favourites / recents) and unattended authorisations.
#pragma once
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <json.hpp>

#include "core/util.h"

namespace fd {

using Json = nlohmann::json;

struct Permissions {
    bool view = true;
    bool control = true;
    bool audio = true;
    bool files = true;  // access to the whole file system
    bool clipboard = true;
    bool shared = false;  // only the shared folder (Settings::sharedFolder)
    bool operator==(const Permissions&) const = default;
    Json toJson() const;
    static Permissions fromJson(const Json& j);
    Permissions intersect(const Permissions& o) const {
        return {view && o.view,   control && o.control,     audio && o.audio,
                files && o.files, clipboard && o.clipboard, shared && o.shared};
    }
};

enum class Quality { Auto = 0, Smooth = 1, Sharp = 2, DataSaver = 3 };

struct Settings {
    std::string language;  // "it", "en" or empty (follow Windows)
    std::string deviceName;

    // network
    std::string serverUrl;  // ws://host:port of the rendezvous server
    std::string serverKey;
    bool hostServer = false;  // run the rendezvous/relay server inside this app
    int serverPort = 21116;
    bool serverRelay = true;
    std::string serverPublicAddress;
    std::string stunServer = "stun:stun.l.google.com:19302";
    std::string turnUrl;  // optional external TURN: host:port
    std::string turnUser;
    std::string turnPassword;  // stored DPAPI-protected

    // security
    bool allowIncoming = true;
    bool codeSkipsApproval = false;
    bool renewCodeAfterSession = true;
    bool lockAfterSession = false;
    // What is proposed to whoever asks to connect (screen, input and clipboard) and what an unattended
    // access gets (those and the audio). The access to the whole file system and the shared folder are
    // for the owner to turn on.
    Permissions defaultPermissions{true, true, false, false, true, false};
    bool unattendedEnabled = false;
    std::string unattendedSecret;  // base64(DPAPI(derived password))
    Permissions unattendedPermissions{true, true, true, false, true, false};

    // video / audio
    Quality quality = Quality::Auto;
    int maxHeight = 0;  // 0 = native resolution
    int fps = 60;
    bool preferHevc = false;
    bool playAudio = true;
    bool syncClipboard = true;
    bool physicalKeys = false;  // send key positions even if the two layouts differ
    bool pictureAtOnce = true;  // Windows: show the remote picture without waiting for the screen (may cut)

    std::string downloadDir;
    std::string sharedFolder;  // what the "shared folder" permission opens; empty = none
    bool startWithWindows = false;
    bool minimizeToTray = true;
    std::string seenVersion;  // whose news the owner has closed
    bool updatePopup = true;  // ask at start-up when there is a newer version
};

struct DeviceEntry {
    std::string id;
    std::string name;
    std::string alias;
    std::string publicKey;  // base64, pinned on first successful connection
    bool favorite = false;
    int64_t lastConnected = 0;
    std::string displayName() const { return !alias.empty() ? alias : (!name.empty() ? name : id); }
};

struct TrustedEntry {
    std::string publicKey;
    std::string id;
    std::string name;
    Permissions permissions;
    int64_t added = 0;
    int64_t lastSeen = 0;
};

// How loud the person watching wants one application of the remote computer.
struct AppVolume {
    float volume = 1.0f;  // 0..1
    bool muted = false;
    bool isDefault() const { return !muted && volume >= 0.999f; }
    // what multiplies the samples: a curve that feels even to the ear
    float gain() const { return muted ? 0.0f : volume * volume; }
};

// The listening choices remembered for one remote computer.
struct AudioChoices {
    float volume = 1.0f;
    bool muted = false;
    std::map<std::string, AppVolume> apps;  // by application id, only those that differ
};

// Thread-safe store. Readers take copies; writers go through update(), which saves to disk.
class Config {
public:
    explicit Config(fs::path directory);
    const fs::path& directory() const { return dir_; }
    bool firstRun() const { return firstRun_; }  // there were no settings yet

    Settings settings() const;
    std::vector<DeviceEntry> devices() const;
    std::vector<TrustedEntry> trusted() const;

    template <class Fn>
    void update(Fn&& fn) {
        {
            std::lock_guard lock(mutex_);
            fn(settings_);
        }
        save();
    }

    void recordConnection(const std::string& id, const std::string& name, const std::string& publicKey);
    std::optional<DeviceEntry> device(const std::string& id) const;
    void setFavorite(const std::string& id, bool favorite);
    void setAlias(const std::string& id, const std::string& alias);
    void removeDevice(const std::string& id);
    void upsertDevice(const DeviceEntry& entry);

    void trust(const TrustedEntry& entry);
    void revoke(const std::string& publicKey);
    std::optional<TrustedEntry> findTrusted(const std::string& publicKey) const;
    void touchTrusted(const std::string& publicKey);

    std::optional<AudioChoices> audioChoices(const std::string& deviceId) const;
    void setAudioChoices(const std::string& deviceId, AudioChoices choices);

    fs::path downloadDirectory() const;
    // The chosen folder, or "FeliDesk Condivisa" among the documents. Each session that may
    // use it gets its own folder inside.
    fs::path sharedFolder() const;

private:
    void load();
    void save();
    fs::path dir_;
    bool firstRun_ = false;
    mutable std::mutex mutex_;
    std::mutex saveMutex_;
    Settings settings_;
    std::vector<DeviceEntry> devices_;
    std::vector<TrustedEntry> trusted_;
    std::map<std::string, AudioChoices> audio_;
};

}  // namespace fd
