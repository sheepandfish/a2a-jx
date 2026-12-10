// JCS (RFC 8785) canonicalization vectors plus agent-card JWS signing and
// verification (mirrors a2a-python tests/utils/test_jws.py and the shared
// cross-language test vectors in a2a-python/tests/utils/*.json).
#include "a2a/signing.hpp"

#include "a2a/card_resolver.hpp"
#include "json.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"

namespace json = a2a::json;
using a2atest::Expect;
using a2atest::ExpectThrows;

namespace {

// P-256 keypair generated for this test suite (PKCS#8 private, SPKI publics).
const char* kPrivateKeyPem =
    "-----BEGIN PRIVATE KEY-----\n"
    "MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQgnxSLEDpAKealTYOD\n"
    "dWRnBPNB30QgcwiiBk7s6m8G0EmhRANCAASpMVobwJK7pS78XOMvWrPFRmI6ya9k\n"
    "5v61SLWl9bR6AhNVHJvILA7sYuBfCGkgcFhrvTXc9XFmTOaN0RWtikI5\n"
    "-----END PRIVATE KEY-----\n";
const char* kPublicKeyPem =
    "-----BEGIN PUBLIC KEY-----\n"
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEqTFaG8CSu6Uu/FzjL1qzxUZiOsmv\n"
    "ZOb+tUi1pfW0egITVRybyCwO7GLgXwhpIHBYa7013PVxZkzmjdEVrYpCOQ==\n"
    "-----END PUBLIC KEY-----\n";
const char* kWrongPublicKeyPem =
    "-----BEGIN PUBLIC KEY-----\n"
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEubYjnhEaN5vzieOh1zmSxImd5IMl\n"
    "p3cXTC7SUGejkMCvAaYGs5Wb5vJ0/IbQ1w0Atq//u6mapAB2fbf9AzGEKA==\n"
    "-----END PUBLIC KEY-----\n";

lf::a2a::v1::AgentCard SignableCard() {
  return a2a::ParseAgentCardJson(
      R"({"name":"Example Agent","description":"description","version":"1.0.0",)"
      R"("supportedInterfaces":[{"url":"https://example.com/a2a/v1","protocolBinding":"JSONRPC",)"
      R"("protocolVersion":"1.0"}],"capabilities":{"streaming":true},)"
      R"("defaultInputModes":["text/plain"],"defaultOutputModes":["text/plain"],)"
      R"("skills":[{"id":"skill","name":"skill","description":"skill","tags":["tag"]}]})");
}

void TestJcsVectors() {
  const json::Value jcs = json::Parse(a2atest::ReadFile(A2A_JCS_VECTORS));
  const json::Value* vectors = jcs.Find(json::JsonKey("vectors"));
  Expect(vectors && vectors->type == json::Value::Type::Array, "JCS corpus present");
  if (!vectors) return;
  int accept = 0;
  int reject = 0;
  for (const auto& vector : vectors->array) {
    const std::string id = json::JsonText(*vector.Find(json::JsonKey("id")));
    const std::string disposition = json::JsonText(*vector.Find(json::JsonKey("disposition")));
    const std::string group = json::JsonText(*vector.Find(json::JsonKey("group")));
    if (disposition == "MUST-ACCEPT") {
      json::Value input = *vector.Find(json::JsonKey("input"));
      if (group == "a2-signatures-exclusion") {
        input.Erase(json::JsonKey("signatures"));
        auto cleaned = json::CleanEmpty(input);
        if (cleaned) input = *cleaned;
      }
      try {
        const std::string actual = a2a::CanonicalizeJson(json::Stringify(input));
        const std::string expected = json::JsonText(*vector.Find(json::JsonKey("canonical_utf8_hex")));
        if (a2atest::Hex(actual) != expected) {
          Expect(false, id + " canonical mismatch");
        } else {
          ++accept;
        }
      } catch (const std::exception& error) {
        Expect(false, id + " threw " + error.what());
      }
    } else {
      ++reject;
      if (group == "a2-signatures-exclusion") {
        auto card = SignableCard();
        auto* signature = card.add_signatures();
        signature->set_protected_("abc");
        signature->set_signature("def");
        Expect(a2a::CanonicalizeAgentCard(card).find("signatures") == std::string::npos,
               "canonical card omits signatures");
      } else {
        const std::string literal = json::JsonText(*vector.Find(json::JsonKey("input_raw")));
        bool threw = false;
        try {
          a2a::CanonicalizeJson(literal);
        } catch (const std::exception&) {
          threw = true;
        }
        Expect(threw, id + " should be rejected");
      }
    }
  }
  Expect(accept == 47, "accepted JCS vectors " + std::to_string(accept));
  Expect(reject == 10, "rejected JCS vectors " + std::to_string(reject));
}

void TestInteropVectors() {
  const json::Value signing = json::Parse(a2atest::ReadFile(A2A_SIGN_VECTORS));
  const json::Value& jwk = *signing.Find(json::JsonKey("test_key"))->Find(json::JsonKey("jwk"));
  const json::Value* sample = nullptr;
  for (const auto& vector : signing.Find(json::JsonKey("vectors"))->array) {
    if (json::JsonText(*vector.Find(json::JsonKey("id"))) == "S0-001") sample = &vector;
  }
  Expect(sample != nullptr, "S0-001 present");
  if (!sample) return;
  const std::string canonical = a2atest::UnHex(json::JsonText(*sample->Find(json::JsonKey("canonical_utf8_hex"))));
  const auto& signature =
      sample->Find(json::JsonKey("served_card"))->Find(json::JsonKey("signatures"))->array.at(0);
  const std::string input =
      json::JsonText(*signature.Find(json::JsonKey("protected"))) + "." + a2atest::Base64Url(canonical);
  Expect(a2a::VerifyEs256(input, json::JsonText(*signature.Find(json::JsonKey("signature"))),
                          json::JsonText(*jwk.Find(json::JsonKey("x"))),
                          json::JsonText(*jwk.Find(json::JsonKey("y")))),
         "ES256 interop signature");
  const auto card = a2a::ParseAgentCardJson(json::Stringify(*sample->Find(json::JsonKey("served_card"))));
  Expect(a2atest::Hex(a2a::CanonicalizeAgentCard(card)) ==
             json::JsonText(*sample->Find(json::JsonKey("canonical_utf8_hex"))),
         "served card canonical bytes");
  // The wrong coordinates must not verify.
  Expect(!a2a::VerifyEs256(input, json::JsonText(*signature.Find(json::JsonKey("signature"))),
                           json::JsonText(*jwk.Find(json::JsonKey("y"))),
                           json::JsonText(*jwk.Find(json::JsonKey("x")))),
         "swapped coordinates rejected");
}

void TestSignVerifyRoundTrip() {
  auto card = SignableCard();
  a2a::SignAgentCard(&card, kPrivateKeyPem, "ES256", "kid-1");
  Expect(card.signatures_size() == 1, "one signature appended");

  // The protected header carries alg, kid and typ.
  const json::Value header = json::Parse(a2atest::Base64UrlDecode(card.signatures(0).protected_()));
  Expect(json::JsonText(*header.Find(json::JsonKey("alg"))) == "ES256", "header alg");
  Expect(json::JsonText(*header.Find(json::JsonKey("kid"))) == "kid-1", "header kid");
  Expect(json::JsonText(*header.Find(json::JsonKey("typ"))) == "JOSE", "header typ");

  // Signing must not change the canonical bytes (signatures excluded).
  Expect(a2a::CanonicalizeAgentCard(card) == a2a::CanonicalizeAgentCard(SignableCard()),
         "signatures excluded from canonical form");

  // Round trip verifies; an empty allowlist accepts any supported algorithm.
  a2a::VerifyAgentCard(card, kPublicKeyPem, {"ES256"});
  a2a::VerifyAgentCard(card, kPublicKeyPem, {});

  // A second signature from the same key also verifies.
  a2a::SignAgentCard(&card, kPrivateKeyPem, "ES256", "kid-2");
  Expect(card.signatures_size() == 2, "multiple signatures supported");
  a2a::VerifyAgentCard(card, kPublicKeyPem, {"ES256"});
}

void TestVerifyFailures() {
  auto card = SignableCard();
  a2a::SignAgentCard(&card, kPrivateKeyPem, "ES256", "kid-1");

  // Wrong key.
  ExpectThrows<a2a::InvalidSignaturesError>(
      [&] { a2a::VerifyAgentCard(card, kWrongPublicKeyPem, {"ES256"}); }, "wrong key rejected");
  // Algorithm not in the allowlist.
  ExpectThrows<a2a::InvalidSignaturesError>(
      [&] { a2a::VerifyAgentCard(card, kPublicKeyPem, {"RS256"}); }, "allowlist enforced");
  // Tampered payload.
  auto tampered = card;
  tampered.set_name("Mallory");
  ExpectThrows<a2a::InvalidSignaturesError>(
      [&] { a2a::VerifyAgentCard(tampered, kPublicKeyPem, {"ES256"}); }, "tampered card rejected");
  // Tampered signature bytes.
  auto bad_sig = card;
  bad_sig.mutable_signatures(0)->set_signature(a2atest::Base64Url(std::string(64, '\x01')));
  ExpectThrows<a2a::InvalidSignaturesError>(
      [&] { a2a::VerifyAgentCard(bad_sig, kPublicKeyPem, {"ES256"}); }, "bad signature rejected");
  // No signatures at all.
  ExpectThrows<a2a::NoSignatureError>(
      [&] { a2a::VerifyAgentCard(SignableCard(), kPublicKeyPem, {}); }, "unsigned card rejected");
  // Malformed protected header is skipped, not fatal.
  auto junk = card;
  junk.mutable_signatures(0)->set_protected_("%%%not-base64-json%%%");
  ExpectThrows<a2a::InvalidSignaturesError>(
      [&] { a2a::VerifyAgentCard(junk, kPublicKeyPem, {}); }, "junk header skipped then fails");
}

}  // namespace

void TestSigning() {
  TestJcsVectors();
  TestInteropVectors();
  TestSignVerifyRoundTrip();
  TestVerifyFailures();
}
