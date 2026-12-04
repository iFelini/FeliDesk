// Windows implementation of the primitives: CNG for hashing and signatures, DPAPI for sealing secrets.
#include "crypto/crypto.h"

#include <bcrypt.h>
#include <dpapi.h>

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
Hash Sha256::finish() {
    Hash h{};
    checkNt(BCryptFinishHash(handle_, h.data(), static_cast<ULONG>(h.size()), 0), "finish hash");
    return h;
}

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

std::optional<Bytes> sealSecret(const Bytes& plain) {
    DATA_BLOB in{static_cast<DWORD>(plain.size()), const_cast<BYTE*>(plain.data())};
    DATA_BLOB entropy{sizeof kDpapiEntropy, reinterpret_cast<BYTE*>(const_cast<char*>(kDpapiEntropy))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"FeliDesk", &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return std::nullopt;
    Bytes result(out.pbData, out.pbData + out.cbData);
    LocalFree(out.pbData);
    return result;
}

std::optional<Bytes> unsealSecret(const Bytes& blob) {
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
        auto plain = raw ? unsealSecret(*raw) : std::nullopt;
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
    auto sealed = sealSecret(priv);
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

}  // namespace fd::crypto
