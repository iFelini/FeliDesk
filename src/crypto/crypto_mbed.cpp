// Linux implementation of the primitives, all on Mbed TLS. Keys and signatures have the same
// layout as on Windows (public key X || Y, signature r || s, 32 bytes each), so both systems
// understand each other.
#include <fcntl.h>
#include <mbedtls/bignum.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include "core/log.h"
#include "crypto/crypto.h"

namespace fd::crypto {
namespace {

void check(int code, const char* what) {
    if (code != 0) throw std::runtime_error(std::string(what) + " failed (Mbed TLS " + std::to_string(code) + ")");
}

int rng(void*, unsigned char* out, size_t len) {
    size_t got = 0;
    while (got < len) {
        const ssize_t n = ::getrandom(out + got, len - got, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        got += static_cast<size_t>(n);
    }
    return 0;
}

struct Key {
    Key() { mbedtls_ecp_keypair_init(&pair); }
    ~Key() { mbedtls_ecp_keypair_free(&pair); }
    mbedtls_ecp_keypair pair;
};

}  // namespace

Bytes randomBytes(size_t n) {
    Bytes out(n);
    if (n) check(rng(nullptr, out.data(), n), "random");
    return out;
}

Sha256::Sha256() {
    auto* ctx = new mbedtls_sha256_context;
    mbedtls_sha256_init(ctx);
    handle_ = ctx;
    check(mbedtls_sha256_starts(ctx, 0), "create hash");
}
Sha256::~Sha256() {
    auto* ctx = static_cast<mbedtls_sha256_context*>(handle_);
    if (ctx) {
        mbedtls_sha256_free(ctx);
        delete ctx;
    }
}
Sha256& Sha256::update(const void* data, size_t size) {
    if (size) check(mbedtls_sha256_update(static_cast<mbedtls_sha256_context*>(handle_),
                                          static_cast<const unsigned char*>(data), size),
                    "hash data");
    return *this;
}
Hash Sha256::finish() {
    Hash h{};
    check(mbedtls_sha256_finish(static_cast<mbedtls_sha256_context*>(handle_), h.data()), "finish hash");
    return h;
}

Hash hmacSha256(const void* key, size_t keySize, const void* data, size_t size) {
    Hash out{};
    check(mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), static_cast<const unsigned char*>(key), keySize,
                          static_cast<const unsigned char*>(data), size, out.data()),
          "hmac");
    return out;
}

Bytes pbkdf2Sha256(std::string_view password, const Bytes& salt, unsigned iterations, size_t length) {
    Bytes out(length);
    check(mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, reinterpret_cast<const unsigned char*>(password.data()),
                                        password.size(), salt.data(), salt.size(), iterations,
                                        static_cast<uint32_t>(length), out.data()),
          "pbkdf2");
    return out;
}

// ---- sealing ----
// On Windows the system seals secrets with the user's account. Here a random key lives in a file
// that only its owner can read, next to the other data of the program; what is stored sealed
// cannot be read from a copy of the settings alone (a backup, a copied folder).

namespace {
constexpr char kSealAad[] = "FeliDesk-seal-v1";

fs::path sealKeyFile() { return xdgDir("XDG_DATA_HOME", ".local/share") / "FeliDesk" / "seal.key"; }

std::optional<Bytes> sealKey(bool create) {
    const fs::path file = sealKeyFile();
    if (auto key = readFile(file, 64); key && key->size() == 32) return key;
    if (!create) return std::nullopt;
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    ::chmod(file.parent_path().c_str(), 0700);
    Bytes key = randomBytes(32);
    // O_EXCL: two programs starting together do not each keep a different key
    const int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return errno == EEXIST ? readFile(file, 64) : std::nullopt;
    const bool ok = ::write(fd, key.data(), key.size()) == static_cast<ssize_t>(key.size()) && ::fsync(fd) == 0;
    ::close(fd);
    if (!ok) {
        ::unlink(file.c_str());
        return std::nullopt;
    }
    return key;
}
}  // namespace

std::optional<Bytes> sealSecret(const Bytes& plain) {
    auto key = sealKey(true);
    if (!key) return std::nullopt;
    Bytes out(1 + 12 + plain.size() + 16);
    out[0] = 1;
    if (rng(nullptr, out.data() + 1, 12) != 0) return std::nullopt;
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    bool ok = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key->data(), 256) == 0 &&
              mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, plain.size(), out.data() + 1, 12,
                                        reinterpret_cast<const unsigned char*>(kSealAad), sizeof kSealAad - 1,
                                        plain.data(), out.data() + 13, 16, out.data() + 13 + plain.size()) == 0;
    mbedtls_gcm_free(&gcm);
    mbedtls_platform_zeroize(key->data(), key->size());
    if (!ok) return std::nullopt;
    return out;
}

std::optional<Bytes> unsealSecret(const Bytes& blob) {
    if (blob.size() < 1 + 12 + 16 || blob[0] != 1) return std::nullopt;
    auto key = sealKey(false);
    if (!key) return std::nullopt;
    const size_t n = blob.size() - 1 - 12 - 16;
    Bytes plain(n);
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    const bool ok = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key->data(), 256) == 0 &&
                    mbedtls_gcm_auth_decrypt(&gcm, n, blob.data() + 1, 12,
                                             reinterpret_cast<const unsigned char*>(kSealAad), sizeof kSealAad - 1,
                                             blob.data() + 13 + n, 16, blob.data() + 13, plain.data()) == 0;
    mbedtls_gcm_free(&gcm);
    mbedtls_platform_zeroize(key->data(), key->size());
    if (!ok) return std::nullopt;
    return plain;
}

// ---- device identity ----

Identity::~Identity() { delete static_cast<Key*>(key_); }

void Identity::init() {
    auto* key = static_cast<Key*>(key_);
    unsigned char point[65];
    size_t n = 0;
    mbedtls_ecp_group grp;
    mbedtls_ecp_point q;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&q);
    int rc = mbedtls_ecp_export(&key->pair, &grp, nullptr, &q);
    if (rc == 0) rc = mbedtls_ecp_point_write_binary(&grp, &q, MBEDTLS_ECP_PF_UNCOMPRESSED, &n, point, sizeof point);
    mbedtls_ecp_point_free(&q);
    mbedtls_ecp_group_free(&grp);
    check(rc, "export public key");
    if (n != 65 || point[0] != 4) throw std::runtime_error("unexpected public key format");
    publicKey_.assign(point + 1, point + 65);
    id_ = deviceIdFromPublicKey(publicKey_);
}

std::shared_ptr<Identity> Identity::generate() {
    std::shared_ptr<Identity> id(new Identity());
    auto* key = new Key();
    id->key_ = key;
    check(mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, &key->pair, rng, nullptr), "generate key");
    id->init();
    return id;
}

std::shared_ptr<Identity> Identity::loadOrCreate(const fs::path& file) {
    std::error_code ec;
    if (fs::exists(file, ec)) {
        auto raw = readFile(file, 64 * 1024);
        auto plain = raw ? unsealSecret(*raw) : std::nullopt;
        if (!plain || plain->size() != 32)
            throw std::runtime_error("identity.bin cannot be decrypted (it belongs to another user or PC)");
        std::shared_ptr<Identity> id(new Identity());
        auto* key = new Key();
        id->key_ = key;
        int rc = mbedtls_ecp_read_key(MBEDTLS_ECP_DP_SECP256R1, &key->pair, plain->data(), plain->size());
        if (rc == 0) rc = mbedtls_ecp_keypair_calc_public(&key->pair, rng, nullptr);
        mbedtls_platform_zeroize(plain->data(), plain->size());
        check(rc, "import identity");
        id->init();
        return id;
    }
    auto id = generate();
    Bytes priv(32);
    size_t written = 0;
    check(mbedtls_ecp_write_key_ext(&static_cast<Key*>(id->key_)->pair, &written, priv.data(), priv.size()),
          "export private key");
    auto sealed = sealSecret(priv);
    mbedtls_platform_zeroize(priv.data(), priv.size());
    if (!sealed || !writeFileAtomic(file, sealed->data(), sealed->size()))
        throw std::runtime_error("cannot store the device identity");
    return id;
}

Bytes Identity::sign(std::string_view message) const {
    auto* key = static_cast<Key*>(key_);
    Hash h = sha256(message.data(), message.size());
    mbedtls_ecp_group grp;
    mbedtls_mpi d, r, s;
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);
    Bytes sig(64);
    int rc = mbedtls_ecp_export(&key->pair, &grp, &d, nullptr);
    if (rc == 0) rc = mbedtls_ecdsa_sign(&grp, &r, &s, &d, h.data(), h.size(), rng, nullptr);
    if (rc == 0) rc = mbedtls_mpi_write_binary(&r, sig.data(), 32);
    if (rc == 0) rc = mbedtls_mpi_write_binary(&s, sig.data() + 32, 32);
    mbedtls_mpi_free(&d);
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&s);
    mbedtls_ecp_group_free(&grp);
    check(rc, "sign");
    return sig;
}

bool verifySignature(const Bytes& publicKey, std::string_view message, const Bytes& signature) {
    if (publicKey.size() != 64 || signature.size() != 64) return false;
    mbedtls_ecp_group grp;
    mbedtls_ecp_point q;
    mbedtls_mpi r, s;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&q);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);
    unsigned char point[65];
    point[0] = 4;
    memcpy(point + 1, publicKey.data(), 64);
    Hash h = sha256(message.data(), message.size());
    bool ok = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
              mbedtls_ecp_point_read_binary(&grp, &q, point, sizeof point) == 0 &&
              mbedtls_ecp_check_pubkey(&grp, &q) == 0 &&  // the point must lie on the curve
              mbedtls_mpi_read_binary(&r, signature.data(), 32) == 0 &&
              mbedtls_mpi_read_binary(&s, signature.data() + 32, 32) == 0 &&
              mbedtls_ecdsa_verify(&grp, h.data(), h.size(), &q, &r, &s) == 0;
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&s);
    mbedtls_ecp_point_free(&q);
    mbedtls_ecp_group_free(&grp);
    return ok;
}

}  // namespace fd::crypto
