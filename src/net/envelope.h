// Signed signalling envelopes. Every connection-setup message is signed with the sender's
// device key, bound to the recipient, timestamped and carries a single-use nonce. Because
// the SDP (with the DTLS certificate fingerprint) is inside the signed body, a malicious
// rendezvous server cannot splice itself into the encrypted channel.
#pragma once
#include <map>
#include <memory>
#include <mutex>

#include <json.hpp>

#include "crypto/crypto.h"

namespace fd::net {

using Json = nlohmann::json;

inline constexpr int64_t kEnvelopeMaxSkewSeconds = 600;

Json sealEnvelope(const crypto::Identity& identity, const std::string& to, const Json& body);

struct OpenedEnvelope {
    std::string from;
    Bytes publicKey;
    Json body;
};

class EnvelopeVerifier {
public:
    // `claimedFrom` is the sender reported by the server; it must match the signing key.
    std::optional<OpenedEnvelope> open(const Json& envelope, const std::string& claimedFrom, const std::string& myId,
                                       std::string* why = nullptr);

private:
    std::mutex mutex_;
    std::map<std::string, int64_t> seen_;  // nonce -> expiry
};

}  // namespace fd::net
