#include "crypto/crypto.h"

#include <bcrypt.h>
#include <dpapi.h>
#include <mbedtls/ecjpake.h>

#include <map>
#include <mutex>

#include "core/log.h"

namespace fd::crypto {
namespace {

void checkNt(NTSTATUS status, const char* what) {
    if (!BCRYPT_SUCCESS(status)) throw HrError(what, HRESULT_FROM_NT(status));
}

BCRYPT_ALG_HANDLE shaAlg() {
    static BCRYPT_ALG_HANDLE h = [] {
        BCRYPT_ALG_HANDLE a = nullptr;
        checkNt(BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, nullptr, 0), "open SHA-256");
        return a;
    }();
    return h;
}

BCRYPT_ALG_HANDLE hmacAlg() {
    static BCRYPT_ALG_HANDLE h = [] {
        BCRYPT_ALG_HANDLE a = nullptr;
        checkNt(BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG),
                "open HMAC");
        return a;
    }();
    return h;
}

BCRYPT_ALG_HANDLE ecdsaAlg() {
    static BCRYPT_ALG_HANDLE h = [] {
        BCRYPT_ALG_HANDLE a = nullptr;
        checkNt(BCryptOpenAlgorithmProvider(&a, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0), "open ECDSA");
        return a;
    }();
    return h;
}

constexpr char kDpapiEntropy[] = "FeliDesk-DPAPI-v1";

}  // namespace

Bytes randomBytes(size_t n) {
    Bytes out(n);
    if (n)
        checkNt(BCryptGenRandom(nullptr, out.data(), static_cast<ULONG>(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG), "random");
    return out;
}

uint32_t randomBelow(uint32_t bound) {
    const uint32_t limit = UINT32_MAX - UINT32_MAX % bound;
    uint32_t v;
    do {
        Bytes b = randomBytes(4);
        memcpy(&v, b.data(), 4);
    } while (v >= limit);
    return v % bound;
}

Sha256::Sha256() {
    checkNt(BCryptCreateHash(shaAlg(), &handle_, nullptr, 0, nullptr, 0, 0), "create hash");
}
Sha256::~Sha256() {
    if (handle_) BCryptDestroyHash(handle_);
}
Sha256& Sha256::update(const void* data, size_t size) {
    auto p = static_cast<const uint8_t*>(data);
    while (size) {
        ULONG n = static_cast<ULONG>(size > 0x40000000 ? 0x40000000 : size);
        checkNt(BCryptHashData(handle_, const_cast<PUCHAR>(p), n, 0), "hash data");
        p += n;
        size -= n;
    }
    return *this;
}
Sha256& Sha256::field(const void* data, size_t size) {
    uint32_t len = static_cast<uint32_t>(size);
    update(&len, sizeof len);
    return update(data, size);
}
Hash Sha256::finish() {
    Hash h{};
    checkNt(BCryptFinishHash(handle_, h.data(), static_cast<ULONG>(h.size()), 0), "finish hash");
    return h;
}

Hash sha256(const void* data, size_t size) { return Sha256().update(data, size).finish(); }

Hash hmacSha256(const void* key, size_t keySize, const void* data, size_t size) {
    Hash out{};
    checkNt(BCryptHash(hmacAlg(), static_cast<PUCHAR>(const_cast<void*>(key)), static_cast<ULONG>(keySize),
                       static_cast<PUCHAR>(const_cast<void*>(data)), static_cast<ULONG>(size), out.data(),
                       static_cast<ULONG>(out.size())),
            "hmac");
    return out;
}

Bytes pbkdf2Sha256(std::string_view password, const Bytes& salt, unsigned iterations, size_t length) {
    Bytes out(length);
    checkNt(BCryptDeriveKeyPBKDF2(hmacAlg(), reinterpret_cast<PUCHAR>(const_cast<char*>(password.data())),
                                  static_cast<ULONG>(password.size()), const_cast<PUCHAR>(salt.data()),
                                  static_cast<ULONG>(salt.size()), iterations, out.data(), static_cast<ULONG>(length), 0),
            "pbkdf2");
    return out;
}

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

std::optional<Bytes> dpapiProtect(const Bytes& plain) {
    DATA_BLOB in{static_cast<DWORD>(plain.size()), const_cast<BYTE*>(plain.data())};
    DATA_BLOB entropy{sizeof kDpapiEntropy, reinterpret_cast<BYTE*>(const_cast<char*>(kDpapiEntropy))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"FeliDesk", &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return std::nullopt;
    Bytes result(out.pbData, out.pbData + out.cbData);
    LocalFree(out.pbData);
    return result;
}

std::optional<Bytes> dpapiUnprotect(const Bytes& blob) {
    DATA_BLOB in{static_cast<DWORD>(blob.size()), const_cast<BYTE*>(blob.data())};
    DATA_BLOB entropy{sizeof kDpapiEntropy, reinterpret_cast<BYTE*>(const_cast<char*>(kDpapiEntropy))};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return std::nullopt;
    Bytes result(out.pbData, out.pbData + out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return result;
}

Identity::~Identity() {
    if (key_) BCryptDestroyKey(key_);
}

void Identity::init() {
    ULONG n = 0;
    checkNt(BCryptExportKey(key_, nullptr, BCRYPT_ECCPUBLIC_BLOB, nullptr, 0, &n, 0), "export public key");
    Bytes blob(n);
    checkNt(BCryptExportKey(key_, nullptr, BCRYPT_ECCPUBLIC_BLOB, blob.data(), n, &n, 0), "export public key");
    publicKey_.assign(blob.begin() + sizeof(BCRYPT_ECCKEY_BLOB), blob.begin() + n);
    id_ = deviceIdFromPublicKey(publicKey_);
}

std::shared_ptr<Identity> Identity::generate() {
    std::shared_ptr<Identity> id(new Identity());
    checkNt(BCryptGenerateKeyPair(ecdsaAlg(), &id->key_, 256, 0), "generate key");
    checkNt(BCryptFinalizeKeyPair(id->key_, 0), "finalize key");
    id->init();
    return id;
}

std::shared_ptr<Identity> Identity::loadOrCreate(const fs::path& file) {
    std::error_code ec;
    if (fs::exists(file, ec)) {
        auto raw = readFile(file, 64 * 1024);
        auto plain = raw ? dpapiUnprotect(*raw) : std::nullopt;
        if (!plain)
            throw std::runtime_error(
                "identity.bin cannot be decrypted (it belongs to another Windows user or PC)");
        std::shared_ptr<Identity> id(new Identity());
        checkNt(BCryptImportKeyPair(ecdsaAlg(), nullptr, BCRYPT_ECCPRIVATE_BLOB, &id->key_, plain->data(),
                                    static_cast<ULONG>(plain->size()), 0),
                "import identity");
        SecureZeroMemory(plain->data(), plain->size());
        id->init();
        return id;
    }
    auto id = generate();
    ULONG n = 0;
    checkNt(BCryptExportKey(id->key_, nullptr, BCRYPT_ECCPRIVATE_BLOB, nullptr, 0, &n, 0), "export private key");
    Bytes priv(n);
    checkNt(BCryptExportKey(id->key_, nullptr, BCRYPT_ECCPRIVATE_BLOB, priv.data(), n, &n, 0), "export private key");
    auto sealed = dpapiProtect(priv);
    SecureZeroMemory(priv.data(), priv.size());
    if (!sealed || !writeFileAtomic(file, sealed->data(), sealed->size()))
        throw std::runtime_error("cannot store the device identity");
    return id;
}

Bytes Identity::sign(std::string_view message) const {
    Hash h = sha256(message.data(), message.size());
    ULONG n = 0;
    Bytes sig(64);
    checkNt(BCryptSignHash(key_, nullptr, h.data(), static_cast<ULONG>(h.size()), sig.data(),
                           static_cast<ULONG>(sig.size()), &n, 0),
            "sign");
    sig.resize(n);
    return sig;
}

bool verifySignature(const Bytes& publicKey, std::string_view message, const Bytes& signature) {
    if (publicKey.size() != 64 || signature.size() != 64) return false;
    Bytes blob(sizeof(BCRYPT_ECCKEY_BLOB) + 64);
    auto head = reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(blob.data());
    head->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
    head->cbKey = 32;
    memcpy(blob.data() + sizeof(BCRYPT_ECCKEY_BLOB), publicKey.data(), 64);
    BCRYPT_KEY_HANDLE key = nullptr;
    // Import validates that the point lies on the curve.
    if (!BCRYPT_SUCCESS(BCryptImportKeyPair(ecdsaAlg(), nullptr, BCRYPT_ECCPUBLIC_BLOB, &key, blob.data(),
                                            static_cast<ULONG>(blob.size()), 0)))
        return false;
    Hash h = sha256(message.data(), message.size());
    NTSTATUS s = BCryptVerifySignature(key, nullptr, h.data(), static_cast<ULONG>(h.size()),
                                       const_cast<PUCHAR>(signature.data()), static_cast<ULONG>(signature.size()), 0);
    BCryptDestroyKey(key);
    return BCRYPT_SUCCESS(s);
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
    return BCRYPT_SUCCESS(BCryptGenRandom(nullptr, out, static_cast<ULONG>(len), BCRYPT_USE_SYSTEM_PREFERRED_RNG))
               ? 0
               : -1;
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
