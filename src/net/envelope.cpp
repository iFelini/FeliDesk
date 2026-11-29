#include "net/envelope.h"
#include "core/json.h"

#include <cstdlib>

namespace fd::net {
namespace {

std::string signedText(const std::string& from, const std::string& to, int64_t ts, const std::string& nonce,
                       const std::string& body) {
    return "FeliDesk-envelope-v1\n" + from + "\n" + to + "\n" + std::to_string(ts) + "\n" + nonce + "\n" + body;
}

}  // namespace

Json sealEnvelope(const crypto::Identity& identity, const std::string& to, const Json& body) {
    const std::string text = body.dump(-1, ' ', false, Json::error_handler_t::replace);
    const std::string nonce = base64Encode(crypto::randomBytes(16));
    const int64_t ts = unixSeconds();
    return {{"pub", base64Encode(identity.publicKey())},
            {"ts", ts},
            {"nonce", nonce},
            {"body", text},
            {"sig", base64Encode(identity.sign(signedText(identity.id(), to, ts, nonce, text)))}};
}

std::optional<OpenedEnvelope> EnvelopeVerifier::open(const Json& e, const std::string& claimedFrom,
                                                     const std::string& myId, std::string* why) {
    auto fail = [&](const char* reason) -> std::optional<OpenedEnvelope> {
        if (why) *why = reason;
        return std::nullopt;
    };
    if (!e.is_object()) return fail("malformed");
    for (const char* k : {"pub", "nonce", "body", "sig"})
        if (!e.contains(k) || !e[k].is_string()) return fail("malformed");
    if (!e.contains("ts") || !e["ts"].is_number_integer()) return fail("malformed");
    const auto pub = base64Decode(e["pub"].get<std::string>());
    const auto sig = base64Decode(e["sig"].get<std::string>());
    const std::string nonce = e["nonce"].get<std::string>();
    const std::string body = e["body"].get<std::string>();
    const int64_t ts = e["ts"].get<int64_t>();
    if (!pub || !sig || pub->size() != 64 || nonce.size() > 64 || body.size() > 32 * 1024) return fail("malformed");
    const int64_t now = unixSeconds();
    if (ts < now - kEnvelopeMaxSkewSeconds || ts > now + kEnvelopeMaxSkewSeconds) return fail("clock");
    // verify the signature before the (deliberately slow) ID derivation
    if (!crypto::verifySignature(*pub, signedText(claimedFrom, myId, ts, nonce, body), *sig))
        return fail("signature");
    if (crypto::deviceIdFromPublicKey(*pub) != claimedFrom) return fail("identity");
    {
        std::lock_guard lock(mutex_);
        std::erase_if(seen_, [&](const auto& kv) { return kv.second < now; });
        if (seen_.size() > 20000) return fail("flood");
        if (!seen_.emplace(nonce, ts + kEnvelopeMaxSkewSeconds + 1).second) return fail("replay");
    }
    Json parsed = parseJson(body);
    if (!parsed.is_object()) return fail("malformed");
    return OpenedEnvelope{claimedFrom, *pub, std::move(parsed)};
}

}  // namespace fd::net
