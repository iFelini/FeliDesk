// Cryptographic primitives. On Windows hashing, signatures and secret storage use CNG/DPAPI; on
// Linux everything uses Mbed TLS, as does the password-authenticated key exchange (EC J-PAKE).
#pragma once
#include <array>
#include <memory>
#include <string>
#include <string_view>

#include "core/util.h"

namespace fd::crypto {

using Hash = std::array<uint8_t, 32>;

Bytes randomBytes(size_t n);
uint32_t randomBelow(uint32_t bound);

class Sha256 {
public:
    Sha256();
    ~Sha256();
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    Sha256& update(const void* data, size_t size);
    Sha256& update(std::string_view s) { return update(s.data(), s.size()); }
    // Length-prefixed field, so that concatenations cannot be confused with each other.
    Sha256& field(const void* data, size_t size);
    Sha256& field(std::string_view s) { return field(s.data(), s.size()); }
    Sha256& field(const Bytes& b) { return field(b.data(), b.size()); }
    Hash finish();

private:
    void* handle_ = nullptr;
};

Hash sha256(const void* data, size_t size);
Hash hmacSha256(const void* key, size_t keySize, const void* data, size_t size);
inline Hash hmacSha256(const Bytes& key, std::string_view data) {
    return hmacSha256(key.data(), key.size(), data.data(), data.size());
}
Bytes pbkdf2Sha256(std::string_view password, const Bytes& salt, unsigned iterations, size_t length);
bool constantTimeEqual(const void* a, const void* b, size_t size);
// The same for two texts: how long the comparison takes says nothing about where they differ.
bool sameSecret(std::string_view a, std::string_view b);

// Seals a secret so that it can be stored on disk: with the Windows account (DPAPI) on Windows, with
// a key file only the owner can read on Linux. Nothing comes back for a blob from another user or PC.
std::optional<Bytes> sealSecret(const Bytes& plain);
std::optional<Bytes> unsealSecret(const Bytes& blob);

// Long-lived device identity: an ECDSA P-256 key pair.
class Identity {
public:
    ~Identity();
    static std::shared_ptr<Identity> generate();
    // Loads the sealed key from `file`, creating it on first run.
    // Throws if the file exists but cannot be decrypted (it is never silently replaced).
    static std::shared_ptr<Identity> loadOrCreate(const fs::path& file);

    const Bytes& publicKey() const { return publicKey_; }  // 64 bytes: X || Y
    const std::string& id() const { return id_; }          // 9 digits
    Bytes sign(std::string_view message) const;

private:
    Identity() = default;
    void init();
    void* key_ = nullptr;
    Bytes publicKey_;
    std::string id_;
};

bool verifySignature(const Bytes& publicKey, std::string_view message, const Bytes& signature);
// Deterministic, deliberately slow derivation of the numeric ID from a public key.
std::string deviceIdFromPublicKey(const Bytes& publicKey);
std::string keyFingerprint(const Bytes& publicKey);  // "1A2B 3C4D ..." for humans

// EC J-PAKE. The viewer is the "client", the host the "server". Both ends obtain the same
// secret only if they used the same password; a wrong guess reveals nothing else.
class Jpake {
public:
    Jpake(bool client, std::string_view password);
    ~Jpake();
    Bytes writeRoundOne();
    bool readRoundOne(const Bytes& data);
    Bytes writeRoundTwo();
    bool readRoundTwo(const Bytes& data);
    Bytes deriveSecret();  // empty on failure

private:
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace fd::crypto
