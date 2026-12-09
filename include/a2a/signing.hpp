#pragma once

#include "a2a/export.hpp"

#include "a2a.pb.h"

#include <string>
#include <vector>

namespace a2a {

// RFC 8785 canonical JSON. `json` must be one JSON value.
A2A_API std::string CanonicalizeJson(const std::string& json);

// Agent Card bytes that a JWS signature covers: ProtoJSON, signatures removed,
// empty strings and containers removed, then RFC 8785.
A2A_API std::string CanonicalizeAgentCard(const lf::a2a::v1::AgentCard& card);

// Appends a JWS signature (ES256 or RS256) over the canonical card.
// `pem_private_key` is a PEM PKCS#8 or SEC1 private key.
A2A_API void SignAgentCard(lf::a2a::v1::AgentCard* card,
                           const std::string& pem_private_key,
                           const std::string& algorithm,
                           const std::string& kid);

// Succeeds when at least one signature verifies with the PEM public key
// and an allowlisted algorithm.
A2A_API void VerifyAgentCard(const lf::a2a::v1::AgentCard& card,
                             const std::string& pem_public_key,
                             const std::vector<std::string>& algorithms);

// Verifies a compact JWS ES256 signature. `x_b64` and `y_b64` are the P-256
// public key coordinates from a JWK, base64url without padding.
A2A_API bool VerifyEs256(const std::string& signing_input,
                         const std::string& signature_b64url,
                         const std::string& x_b64url,
                         const std::string& y_b64url);

}  // namespace a2a
