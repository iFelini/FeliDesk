#include "crypto/crypto.h"

#include <mbedtls/ecjpake.h>

#include <cstring>
#include <map>
#include <mutex>

#include "core/log.h"

namespace fd::crypto {

uint32_t randomBelow(uint32_t bound) {
    const uint32_t limit = UINT32_MAX - UINT32_MAX % bound;
    uint32_t v;
    do {
        Bytes b = randomBytes(4);
        memcpy(&v, b.data(), 4);
    } while (v >= limit);
    return v % bound;
}

Sha256& Sha256::field(const void* data, size_t size) {
    uint32_t len = static_cast<uint32_t>(size);
    update(&len, sizeof len);
    return update(data, size);
}

Hash sha256(const void* data, size_t size) { return Sha256().update(data, size).finish(); }

bool constantTimeEqual(const void* a, const void* b, size_t size) {
    auto x = static_cast<const volatile uint8_t*>(a);
    auto y = static_cast<const volatile uint8_t*>(b);
    uint8_t diff = 0;
    for (size_t i = 0; i < size; ++i) diff |= static_cast<uint8_t>(x[i] ^ y[i]);
    return diff == 0;
}

bool sameSecret(std::string_view a, std::string_view b) {
    return a.size() == b.size() && constantTimeEqual(a.data(), b.data(), a.size());
}

std::string deviceIdFromPublicKey(const Bytes& publicKey) {
    static std::mutex mutex;
    static std::map<Bytes, std::string> cache;
    {
        std::lock_guard lock(mutex);
        if (auto it = cache.find(publicKey); it != cache.end()) return it->second;
    }
    static constexpr char salt[] = "FeliDesk-ID-v1";
    // Key stretching raises the cost of searching for a second key with the same 9 digits.
    // The ID is only an address: authenticity comes from signatures, key pinning and codes.
    Bytes d = pbkdf2Sha256(std::string_view(reinterpret_cast<const char*>(publicKey.data()), publicKey.size()),
                           Bytes(salt, salt + sizeof salt - 1), 100000, 8);
    uint64_t v;
    memcpy(&v, d.data(), 8);
    std::string id = std::to_string(100000000ull + v % 900000000ull);
    std::lock_guard lock(mutex);
    if (cache.size() > 4096) cache.clear();
    cache[publicKey] = id;
    return id;
}

std::string keyFingerprint(const Bytes& publicKey) {
    Hash h = sha256(publicKey.data(), publicKey.size());
    std::string hex = hexEncode(h.data(), 12);
    std::string out;
    for (size_t i = 0; i < hex.size(); ++i) {
        if (i && i % 4 == 0) out += ' ';
        out += static_cast<char>(toupper(static_cast<unsigned char>(hex[i])));
    }
    return out;
}

// ---- EC J-PAKE ----

struct Jpake::State {
    mbedtls_ecjpake_context ctx;
    bool ok = false;
};

namespace {
int mbedRng(void*, unsigned char* out, size_t len) {
    try {
        const Bytes b = randomBytes(len);
        memcpy(out, b.data(), len);
        return 0;
    } catch (...) {
        return -1;
    }
}
}  // namespace

Jpake::Jpake(bool client, std::string_view password) : s_(std::make_unique<State>()) {
    mbedtls_ecjpake_init(&s_->ctx);
    s_->ok = !password.empty() &&
             mbedtls_ecjpake_setup(&s_->ctx, client ? MBEDTLS_ECJPAKE_CLIENT : MBEDTLS_ECJPAKE_SERVER,
                                   MBEDTLS_MD_SHA256, MBEDTLS_ECP_DP_SECP256R1,
                                   reinterpret_cast<const unsigned char*>(password.data()), password.size()) == 0;
}

Jpake::~Jpake() { mbedtls_ecjpake_free(&s_->ctx); }

Bytes Jpake::writeRoundOne() {
    Bytes b(1024);
    size_t n = 0;
    if (!s_->ok || mbedtls_ecjpake_write_round_one(&s_->ctx, b.data(), b.size(), &n, mbedRng, nullptr) != 0) return {};
    b.resize(n);
    return b;
}

bool Jpake::readRoundOne(const Bytes& data) {
    return s_->ok && !data.empty() && mbedtls_ecjpake_read_round_one(&s_->ctx, data.data(), data.size()) == 0;
}

Bytes Jpake::writeRoundTwo() {
    Bytes b(1024);
    size_t n = 0;
    if (!s_->ok || mbedtls_ecjpake_write_round_two(&s_->ctx, b.data(), b.size(), &n, mbedRng, nullptr) != 0) return {};
    b.resize(n);
    return b;
}

bool Jpake::readRoundTwo(const Bytes& data) {
    return s_->ok && !data.empty() && mbedtls_ecjpake_read_round_two(&s_->ctx, data.data(), data.size()) == 0;
}

Bytes Jpake::deriveSecret() {
    Bytes b(64);
    size_t n = 0;
    if (!s_->ok || mbedtls_ecjpake_derive_secret(&s_->ctx, b.data(), b.size(), &n, mbedRng, nullptr) != 0) return {};
    b.resize(n);
    return b;
}

}  // namespace fd::crypto
