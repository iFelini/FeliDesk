// Checks of the parts of FeliDesk that run on both Windows and Linux: text, files, the shared
// folder, cryptography and the sealing of secrets. No window, no network, nothing outside a
// temporary folder.
//
//   felidesk_selftest                 runs everything
//   felidesk_selftest vector          prints a public key, an ID and a signature (to check them elsewhere)
//   felidesk_selftest verify PUB SIG ID   checks what `vector` printed on another system
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>

#ifndef _WIN32
#include <unistd.h>
#endif

#include "core/config.h"
#include "core/fileio.h"
#include "core/util.h"
#include "crypto/crypto.h"
#include "files/share.h"
#include "input/keymap.h"
#ifndef _WIN32
#include "update/updater.h"
#endif

using namespace fd;

namespace {
int gChecks = 0, gFailures = 0;

void check(bool ok, const char* what) {
    ++gChecks;
    if (!ok) {
        ++gFailures;
        std::printf("[FAIL] %s\n", what);
    }
}
#define CHECK(x) check((x), #x)

std::string hex(const crypto::Hash& h) { return hexEncode(h.data(), h.size()); }
std::string hex(const Bytes& b) { return hexEncode(b.data(), b.size()); }
Bytes bytes(const std::string& s) { return Bytes(s.begin(), s.end()); }
constexpr char kMessage[] = "FeliDesk cross-system check";

void testText() {
    const char* vectors[][2] = {{"", ""},         {"f", "Zg=="},       {"fo", "Zm8="},         {"foo", "Zm9v"},
                                {"foob", "Zm9vYg=="}, {"fooba", "Zm9vYmE="}, {"foobar", "Zm9vYmFy"}};
    for (const auto& v : vectors) {
        CHECK(base64Encode(v[0], std::strlen(v[0])) == v[1]);
        const auto back = base64Decode(v[1]);
        CHECK(back && std::string(back->begin(), back->end()) == v[0]);
    }
    CHECK(!base64Decode("!!!!"));
    Bytes random(300);
    std::mt19937 gen(7);
    for (auto& b : random) b = static_cast<uint8_t>(gen());
    for (size_t n : {0u, 1u, 2u, 3u, 100u, 299u, 300u}) {
        const auto back = base64Decode(base64Encode(random.data(), n));
        CHECK(back && back->size() == n && std::equal(back->begin(), back->end(), random.begin()));
    }
    CHECK(hexEncode("\x01\xab\xff", 3) == "01abff");

    const std::string text = "caff\xC3\xA8 \xE6\x97\xA5\xE6\x9C\xAC \xF0\x9F\x98\x80";
    CHECK(narrow(widen(text)) == text);
    const std::wstring broken = widen(std::string("a\xff") + "b");
    CHECK(broken.size() == 3 && broken[0] == L'a' && broken[1] == 0xFFFD && broken[2] == L'b');
    CHECK(widen("").empty() && narrow(L"").empty());

    CHECK(cleanName("  Mario\nRossi\t ", 40) == "Mario Rossi");
    CHECK(cleanName("ab\xE2\x80\xAE" "cd", 40) == "abcd");  // a mark that turns the writing round
    CHECK(cleanName("abcdefghij", 4) == "abcd");
    CHECK(cleanName("x\xE2\x80\x8B" "y", 40) == "xy");  // a zero-width space
}

void testPaths(const fs::path& root) {
    CHECK(safeJoin(root, "a/b.txt") == root / "a" / "b.txt");
    CHECK(safeJoin(root, "a\\b.txt") == root / "a" / "b.txt");  // the other side may use backslashes
    CHECK(!safeJoin(root, "../a"));
    CHECK(!safeJoin(root, "a/../b"));
    CHECK(!safeJoin(root, ""));
    CHECK(!safeJoin(root, "con.txt") && !safeJoin(root, "NUL") && !safeJoin(root, "a/COM1.txt"));
    CHECK(!safeJoin(root, "a:b") && !safeJoin(root, "a?b") && !safeJoin(root, "a|b"));
    CHECK(!safeJoin(root, "name.") && !safeJoin(root, "name "));
    CHECK(!safeJoin(root, "pho\xE2\x80\xAEgnp.exe"));  // reads as "photoexe.png"
    CHECK(!safeJoin(root, std::string(300, 'x')));

    const fs::path file = root / "unique.txt";
    CHECK(uniquePath(file) == file);
    CHECK(writeFileAtomic(file, "x", 1));
    CHECK(uniquePath(file) == root / "unique (2).txt");
}

void testFiles(const fs::path& root) {
    const fs::path dir = root / "files";
    std::error_code ec;
    fs::create_directories(dir, ec);

    Bytes data(1500000);
    std::mt19937 gen(11);
    for (auto& b : data) b = static_cast<uint8_t>(gen());
    {
        File out = File::create(dir / "part");
        CHECK(out.valid());
        size_t at = 0;
        bool ok = true;
        while (at < data.size()) {
            const size_t n = std::min<size_t>(32 * 1024, data.size() - at);
            ok = out.write(data.data() + at, n) && ok;
            at += n;
        }
        CHECK(ok);
    }
    {
        File in = File::openRead(dir / "part");
        CHECK(in.valid());
        Bytes back(data.size());
        CHECK(in.read(back.data(), back.size()) == back.size() && back == data);
        uint8_t extra = 0;
        CHECK(in.read(&extra, 1) == 0);  // the end
    }
    CHECK(!File::openRead(dir / "missing").valid());

    CHECK(moveFile(dir / "part", dir / "done"));
    CHECK(entryKind(dir / "done") == EntryKind::File && entryKind(dir / "part") == EntryKind::Missing);
    CHECK(writeFileAtomic(dir / "other", "o", 1));
    CHECK(!moveFile(dir / "other", dir / "done"));  // never replaces
    CHECK(readFile(dir / "other") && readFile(dir / "other")->size() == 1);
    CHECK(readFile(dir / "done", 1000) == std::nullopt);  // larger than allowed
    CHECK(removeFile(dir / "other") && !removeFile(dir / "other"));
    CHECK(entryKind(dir) == EntryKind::Folder);

    fs::create_directories(dir / "sub", ec);
    CHECK(writeFileAtomic(dir / "sub" / "Zeta.txt", "z", 1));
    CHECK(writeFileAtomic(dir / "alpha.txt", "aa", 2));
    std::vector<DirEntry> list;
    CHECK(listFolder(dir, false, 100, list));
    bool hasDone = false, hasSub = false, hasAlpha = false;
    for (const auto& e : list) {
        hasDone |= e.name == L"done" && !e.folder && e.size == data.size();
        hasSub |= e.name == L"sub" && e.folder;
        hasAlpha |= e.name == L"alpha.txt" && e.size == 2;
        CHECK(e.name != L"." && e.name != L"..");
    }
    CHECK(hasDone && hasSub && hasAlpha);
    CHECK(compareNames(L"alpha", L"BETA") < 0 && compareNames(L"Same", L"same") == 0);
    std::vector<DirEntry> limited;
    CHECK(listFolder(dir, false, 1, limited) && limited.size() == 1);
    std::vector<DirEntry> none;
    CHECK(!listFolder(dir / "missing", false, 10, none));

    CHECK(!startFolders().empty());
    CHECK(onLocalDisk(dir) && !onLocalDisk(fs::path("relative/path")));
#ifndef _WIN32
    CHECK(!onLocalDisk("/proc/self/mem") && !onLocalDisk("/sys/kernel") && !onLocalDisk("/dev/zero"));
    CHECK(onLocalDisk("/etc/hostname"));
    // received files do not follow a link placed where they go
    fs::path target = dir / "target";
    CHECK(writeFileAtomic(target, "t", 1));
    fs::create_symlink(target, dir / "link", ec);
    CHECK(!ec);
    CHECK(entryKind(dir / "link") == EntryKind::Link);
    CHECK(!File::create(dir / "link").valid());
    CHECK(readFile(target) && readFile(target)->size() == 1);  // untouched
    std::vector<DirEntry> noLinks, withLinks;
    CHECK(listFolder(dir, true, 100, noLinks) && listFolder(dir, false, 100, withLinks));
    auto has = [](const std::vector<DirEntry>& v, const wchar_t* n) {
        for (const auto& e : v)
            if (e.name == n) return true;
        return false;
    };
    CHECK(!has(noLinks, L"link") && has(withLinks, L"link"));
#endif
}

void testShare(const fs::path& root) {
    const fs::path share = root / "share";
    const fs::path outside = root / "outside";
    std::error_code ec;
    fs::create_directories(share / "docs", ec);
    fs::create_directories(outside, ec);
    CHECK(writeFileAtomic(share / "docs" / "a.txt", "inside", 6));
    CHECK(writeFileAtomic(outside / "secret.txt", "secret", 6));

    CHECK(files::shareableFolder(share, root / "own-data"));
    CHECK(!files::shareableFolder(root / "missing", root / "own-data"));
    CHECK(!files::shareableFolder(share / "docs" / "a.txt", root / "own-data"));  // not a folder
#ifdef _WIN32
    CHECK(!files::shareableFolder(fs::path(L"C:\\"), root / "own-data"));
#else
    CHECK(!files::shareableFolder("/", root / "own-data"));
    CHECK(!files::shareableFolder("/etc", root / "own-data"));
    CHECK(!files::shareableFolder("/usr/lib", root / "own-data"));
    CHECK(!files::shareableFolder("relative", root / "own-data"));
    CHECK(!files::shareableFolder(root, share));  // would contain the program's own data
#endif

    CHECK(files::resolveShared(share, "share:docs/a.txt") == share / "docs" / "a.txt");
    CHECK(files::resolveShared(share, "share:") == share);
    CHECK(!files::resolveShared(share, "share:../outside/secret.txt"));
    CHECK(!files::resolveShared(share, "docs/a.txt"));  // not a shared path
    CHECK(!files::resolveShared(share, "share:docs/../../x"));
    CHECK(files::pathInside(share / "docs" / "a.txt", share));
    CHECK(!files::pathInside(outside / "secret.txt", share));
    CHECK(!files::pathInside(root / "share-evil", share));  // same beginning, different folder
    {
        File in = File::openRead(share / "docs" / "a.txt");
        CHECK(in.valid() && files::handleInside(in.native(), share));
        File out = File::openRead(outside / "secret.txt");
        CHECK(out.valid() && !files::handleInside(out.native(), share));
    }
#ifndef _WIN32
    // a link inside the shared folder leads outside: it does not count as inside
    fs::create_symlink(outside, share / "door", ec);
    CHECK(!ec);
    CHECK(!files::resolveShared(share, "share:door/secret.txt"));
    CHECK(!files::pathInside(share / "door" / "secret.txt", share));
    CHECK(files::isLink(share / "door") && !files::isLink(share / "docs"));
    {
        File viaLink = File::openRead(share / "door" / "secret.txt");
        CHECK(viaLink.valid() && !files::handleInside(viaLink.native(), share));
    }
#endif

    CHECK(files::isPicture("x.PNG") && files::isPicture("a.jpeg") && !files::isPicture("a.exe"));
    const char png[] = "\x89PNG\r\n\x1a\n....";
    CHECK(writeFileAtomic(root / "real.png", png, sizeof png - 1));
    CHECK(writeFileAtomic(root / "fake.png", "MZ not a picture", 16));
    CHECK(files::pictureContent(root / "real.png") && !files::pictureContent(root / "fake.png"));
    CHECK(!files::pictureContent(root / "missing.png"));
}

void testCrypto(const fs::path& root) {
    CHECK(hex(crypto::sha256("abc", 3)) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(hex(crypto::sha256("", 0)) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(hex(crypto::Sha256().update("a").update("bc").finish()) == hex(crypto::sha256("abc", 3)));
    const Bytes key(20, 0x0b);
    CHECK(hex(crypto::hmacSha256(key, "Hi There")) == "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    CHECK(hex(crypto::pbkdf2Sha256("password", bytes("salt"), 1, 32)) ==
          "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b");
    CHECK(hex(crypto::pbkdf2Sha256("password", bytes("salt"), 2, 32)) ==
          "ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43");
    CHECK(crypto::constantTimeEqual("abc", "abc", 3) && !crypto::constantTimeEqual("abc", "abd", 3));
    CHECK(crypto::sameSecret("x", "x") && !crypto::sameSecret("x", "xy"));

    const Bytes a = crypto::randomBytes(32), b = crypto::randomBytes(32);
    CHECK(a.size() == 32 && a != b && crypto::randomBytes(0).empty());
    for (int i = 0; i < 200; ++i) CHECK(crypto::randomBelow(10) < 10);

    auto id = crypto::Identity::generate();
    CHECK(id->publicKey().size() == 64 && id->id().size() == 9 && id->id()[0] != '0');
    CHECK(id->id() == crypto::deviceIdFromPublicKey(id->publicKey()));
    const Bytes sig = id->sign(kMessage);
    CHECK(sig.size() == 64 && crypto::verifySignature(id->publicKey(), kMessage, sig));
    CHECK(!crypto::verifySignature(id->publicKey(), "another message", sig));
    Bytes bad = sig;
    bad[10] ^= 1;
    CHECK(!crypto::verifySignature(id->publicKey(), kMessage, bad));
    auto other = crypto::Identity::generate();
    CHECK(!crypto::verifySignature(other->publicKey(), kMessage, sig) && other->id() != id->id());
    Bytes offCurve = id->publicKey();
    offCurve[5] ^= 0x55;
    CHECK(!crypto::verifySignature(offCurve, kMessage, sig));  // not a point of the curve
    CHECK(!crypto::verifySignature(Bytes(63, 1), kMessage, sig) && !crypto::verifySignature(id->publicKey(), kMessage, Bytes(63, 1)));
    CHECK(crypto::keyFingerprint(id->publicKey()).size() == 29);

    // the identity file: created once, then the same
    const fs::path file = root / "identity.bin";
    auto first = crypto::Identity::loadOrCreate(file);
    CHECK(fs::exists(file));
    auto again = crypto::Identity::loadOrCreate(file);
    CHECK(first->id() == again->id() && first->publicKey() == again->publicKey());
    CHECK(crypto::verifySignature(first->publicKey(), kMessage, again->sign(kMessage)));
    {
        // a damaged file is an error, never silently replaced
        auto raw = readFile(file);
        CHECK(raw.has_value());
        (*raw)[raw->size() / 2] ^= 0xFF;
        CHECK(writeFileAtomic(root / "damaged.bin", raw->data(), raw->size()));
        bool threw = false;
        try {
            crypto::Identity::loadOrCreate(root / "damaged.bin");
        } catch (const std::exception&) {
            threw = true;
        }
        CHECK(threw);
    }

    const Bytes secret = bytes("a secret that is kept");
    const auto sealed = crypto::sealSecret(secret);
    CHECK(sealed && *sealed != secret && sealed->size() > secret.size());
    CHECK(crypto::unsealSecret(*sealed) == secret);
    Bytes tampered = *sealed;
    tampered[tampered.size() - 1] ^= 1;
    CHECK(!crypto::unsealSecret(tampered));
    CHECK(!crypto::unsealSecret(Bytes{}) && !crypto::unsealSecret(Bytes(5, 1)));
    const auto sealed2 = crypto::sealSecret(secret);
    CHECK(sealed2 && *sealed2 != *sealed);  // a new nonce every time

    for (const bool same : {true, false}) {
        crypto::Jpake client(true, "K7MQ2X");
        crypto::Jpake server(false, same ? "K7MQ2X" : "K7MQ2Y");
        const Bytes c1 = client.writeRoundOne();
        CHECK(!c1.empty() && server.readRoundOne(c1));
        const Bytes s1 = server.writeRoundOne();
        const Bytes s2 = server.writeRoundTwo();
        CHECK(client.readRoundOne(s1) && client.readRoundTwo(s2));
        const Bytes c2 = client.writeRoundTwo();
        const Bytes ck = client.deriveSecret();
        CHECK(server.readRoundTwo(c2));
        const Bytes sk = server.deriveSecret();
        CHECK(!ck.empty() && !sk.empty() && (ck == sk) == same);
    }
}

void testConfig(const fs::path& root) {
    const fs::path dir = root / "config";
    {
        Config config(dir);
        CHECK(config.firstRun());
        config.update([](Settings& s) { s.deviceName = "Prova"; });
    }
    {
        Config again(dir);
        CHECK(again.settings().deviceName == "Prova");
        CHECK(!again.downloadDirectory().empty());
    }
    // the access to the whole file system is not proposed unless the owner turns it on
    const fs::path fresh = root / "config-files";
    {
        Config n(fresh);
        CHECK(!n.settings().defaultPermissions.files && !n.settings().unattendedPermissions.files);
        CHECK(n.settings().defaultPermissions.view && n.settings().defaultPermissions.control);
        CHECK(!n.settings().defaultPermissions.audio);  // no audio until the owner says so
        n.update([](Settings& s) { s.defaultPermissions.files = true; });
    }
    CHECK(Config(fresh).settings().defaultPermissions.files);  // what the owner chose stays
    // settings written up to 1.12.2 said "on" without having been asked: turned off once
    const fs::path older = root / "config-old";
    std::error_code ec;
    fs::create_directories(older, ec);
    const std::string json = "{\"settings\":{\"defaultPermissions\":{\"view\":true,\"control\":true,\"files\":true}}}";
    CHECK(writeFileAtomic(older / "settings.json", json.data(), json.size()));
    CHECK(!Config(older).settings().defaultPermissions.files);
    CHECK(Config(older).settings().defaultPermissions.control);
    // a damaged settings file is set aside, not lost
    CHECK(writeFileAtomic(dir / "settings.json", "{ not json", 10));
    {
        Config damaged(dir);
        CHECK(fs::exists(dir / "settings.json.bad"));
    }
}

void testKeymap() {
    using input::evdevToScan;
    using input::scanToEvdev;
    using input::ScanKey;
    CHECK((scanToEvdev(0x1E, false) == 30 && evdevToScan(30) == ScanKey{0x1E, false}));  // A
    CHECK(scanToEvdev(0x01, false) == 1 && scanToEvdev(0x39, false) == 57);              // Esc, space
    CHECK(scanToEvdev(0x48, true) == 103 && scanToEvdev(0x48, false) == 72);             // Up, keypad 8
    CHECK(scanToEvdev(0x1C, true) == 96 && scanToEvdev(0x1C, false) == 28);              // keypad Enter, Enter
    CHECK(scanToEvdev(0x1D, true) == 97 && scanToEvdev(0x1D, false) == 29);              // right Ctrl, left Ctrl
    CHECK(scanToEvdev(0x38, true) == 100 && scanToEvdev(0x38, false) == 56);             // AltGr, left Alt
    CHECK(scanToEvdev(0x5B, true) == 125 && scanToEvdev(0x53, true) == 111);             // Windows key, Delete
    CHECK(scanToEvdev(0x53, false) == 83);                                               // keypad .
    CHECK((evdevToScan(69) == ScanKey{0x45, true} && evdevToScan(119) == ScanKey{0x45, false}));  // Num Lock, Pause
    CHECK(scanToEvdev(0x45, true) == 69 && scanToEvdev(0x45, false) == 119);
    CHECK(scanToEvdev(0, false) == 0 && scanToEvdev(0x7F, false) == 0 && scanToEvdev(0x54, false) == 0);
    CHECK(!evdevToScan(0) && !evdevToScan(84) && !evdevToScan(500));
    int known = 0;
    bool seen[1024] = {};
    bool roundTrip = true, distinct = true;
    for (int k = 1; k < 256; ++k) {
        const auto s = evdevToScan(k);
        if (!s) continue;
        ++known;
        roundTrip &= scanToEvdev(s->scan, s->extended) == k;
        const int slot = s->scan | (s->extended ? 512 : 0);
        distinct &= !seen[slot];  // two keys never share a scan code
        seen[slot] = true;
    }
    CHECK(roundTrip && distinct && known > 100);
}

fs::path makeTempRoot() {
    std::random_device rd;
    const fs::path root = fs::temp_directory_path() / ("felidesk-selftest-" + std::to_string(rd()));
    fs::create_directories(root);
    return root;
}
#ifndef _WIN32
// The updater of the AppImage, with the network replaced: only a signed, newer file takes the place.
void testUpdate(const fs::path& root) {
    const fs::path dir = root / "update";
    std::error_code ec;
    fs::create_directories(dir, ec);
    const auto key = crypto::Identity::generate();
    const std::string image = "the new program";
    crypto::Sha256 hasher;
    hasher.update(image.data(), image.size());
    const auto digest = hasher.finish();
    const std::string hash = hexEncode(digest.data(), digest.size());
    const std::string good = base64Encode(key->sign(update::signedAppImageMessage("1.20.0", hash)));
    // signed for Windows: not accepted here
    const std::string windows = base64Encode(key->sign(update::signedMessage("1.20.0", hash)));
    const std::string base = "https://api.github.com/repos/a/b/releases/assets/";
    auto entry = [&](const std::string& tag, const std::string& version, bool draft) {
        const std::string name = "FeliDesk-" + version + "-x86_64.AppImage";
        return R"({"tag_name":")" + tag + R"(","draft":)" + (draft ? "true" : "false") + R"(,"assets":[{"name":")" +
               name + R"(","url":")" + base + R"(1","size":15},{"name":")" + name + R"(.sig","url":")" + base +
               R"(2"}]})";
    };
    const std::string list = "[" + entry("v1.30.0", "1.30.0", false) + "," + entry("linux-1.25.0", "1.25.0", true) +
                             "," + entry("linux-1.20.0", "1.20.0", false) + "," + entry("linux-1.9.0", "1.9.0", false) +
                             "]";
    for (const bool accepted : {false, true}) {
        const fs::path running = dir / "FeliDesk.AppImage";
        CHECK(writeFileAtomic(running, "old", 3));
        std::atomic<bool> launched{false};
        update::Options o;
        o.dataDirectory = dir;
        o.currentVersion = "1.14.1";
        o.repository = "a/b";
        o.publicKey = key->publicKey();
        o.appImage = running;
        o.pollUnitMs = 1;
        o.launch = [&](const fs::path&) {
            launched = true;
            return true;
        };
        o.transport = [&](const update::Request& r, const std::function<void(uint64_t)>&, const std::atomic<bool>&) {
            const std::string& body = !r.asset ? list : r.url == base + "1" ? image : accepted ? good : windows;
            return writeFileAtomic(r.file, body.data(), body.size()) ? 200 : 0;
        };
        update::Updater updater(std::move(o), [] {});
        auto reaches = [&](auto&& what) {
            for (int i = 0; i < 500 && !what(updater.snapshot()); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            return what(updater.snapshot());
        };
        // the newest published release of Linux: not Windows', not a draft
        CHECK(reaches([](const update::Snapshot& s) { return s.state == update::State::Available; }));
        CHECK(updater.snapshot().latest == "1.20.0");
        updater.install();
        if (accepted) {
            CHECK(reaches([](const update::Snapshot& s) { return s.state == update::State::Installing; }));
            for (int i = 0; i < 300 && !launched; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        } else {
            CHECK(reaches([](const update::Snapshot& s) { return s.error == "signature"; }));
        }
        const auto now = readFile(running);
        CHECK(now && std::string(now->begin(), now->end()) == (accepted ? image : "old"));
        CHECK(launched == accepted);
        CHECK(!fs::exists(dir / ".FeliDesk-update.AppImage", ec));
    }
    // not running from an AppImage: nothing is looked for
    update::Options o;
    o.repository = "a/b";
    o.publicKey = key->publicKey();
    update::Updater off(std::move(o), [] {});
    CHECK(off.snapshot().state == update::State::Unavailable);
}
#endif
}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "vector") {
        auto id = crypto::Identity::generate();
        std::printf("PUB=%s\nID=%s\nSIG=%s\n", hex(id->publicKey()).c_str(), id->id().c_str(),
                    hex(id->sign(kMessage)).c_str());
        return 0;
    }
    if (mode == "verify" && argc == 5) {
        auto fromHex = [](const std::string& h) {
            Bytes out;
            for (size_t i = 0; i + 1 < h.size(); i += 2) out.push_back(static_cast<uint8_t>(std::stoi(h.substr(i, 2), nullptr, 16)));
            return out;
        };
        const Bytes pub = fromHex(argv[2]), sig = fromHex(argv[3]);
        const bool signature = crypto::verifySignature(pub, kMessage, sig);
        const bool id = crypto::deviceIdFromPublicKey(pub) == argv[4];
        std::printf("signature from the other system: %s\nID computed here equals the one computed there: %s\n",
                    signature ? "accepted" : "REFUSED", id ? "yes" : "NO");
        return signature && id ? 0 : 1;
    }
    const fs::path root = makeTempRoot();
#ifndef _WIN32
    setenv("XDG_DATA_HOME", (root / "data").c_str(), 1);  // where the key that seals secrets goes
    setenv("XDG_CONFIG_HOME", (root / "cfg").c_str(), 1);
#endif
    testText();
    testKeymap();
    testPaths(root);
    testFiles(root);
    testShare(root);
    testCrypto(root);
    testConfig(root);
#ifndef _WIN32
    testUpdate(root);
#endif
#ifndef _WIN32
    {
        const fs::path keyFile = root / "data" / "FeliDesk" / "seal.key";
        std::error_code ec;
        const auto perms = fs::status(keyFile, ec).permissions();
        CHECK(!ec && perms == (fs::perms::owner_read | fs::perms::owner_write));  // only its owner
    }
#endif
    std::error_code ec;
    fs::remove_all(root, ec);
    std::printf("%d checks, %d failure%s\n", gChecks, gFailures, gFailures == 1 ? "" : "s");
    return gFailures ? 1 : 0;
}
