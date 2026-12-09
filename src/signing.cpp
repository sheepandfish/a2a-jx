#include "a2a/signing.hpp"

#include "json.hpp"
#include "util.hpp"

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/pem.h>

#include <cstring>
#include <memory>
#include <vector>

namespace a2a {
namespace {

struct BioDeleter {
  void operator()(BIO* bio) const { BIO_free(bio); }
};
struct PkeyDeleter {
  void operator()(EVP_PKEY* key) const { EVP_PKEY_free(key); }
};
struct MdDeleter {
  void operator()(EVP_MD_CTX* ctx) const { EVP_MD_CTX_free(ctx); }
};
struct SigDeleter {
  void operator()(ECDSA_SIG* sig) const { ECDSA_SIG_free(sig); }
};
struct PkeyCtxDeleter {
  void operator()(EVP_PKEY_CTX* ctx) const { EVP_PKEY_CTX_free(ctx); }
};

using BioPtr = std::unique_ptr<BIO, BioDeleter>;
using PkeyPtr = std::unique_ptr<EVP_PKEY, PkeyDeleter>;
using MdPtr = std::unique_ptr<EVP_MD_CTX, MdDeleter>;

std::string Base64UrlEncode(const unsigned char* data, std::size_t size) {
  if (size == 0) return {};
  std::string out(4 * ((size + 2) / 3), '\0');
  const int written = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(&out[0]), data,
                                      static_cast<int>(size));
  out.resize(static_cast<std::size_t>(written));
  for (char& ch : out) {
    if (ch == '+') ch = '-';
    else if (ch == '/') ch = '_';
  }
  while (!out.empty() && out.back() == '=') out.pop_back();
  return out;
}

std::string Base64UrlEncode(const std::string& data) {
  return Base64UrlEncode(reinterpret_cast<const unsigned char*>(data.data()), data.size());
}

std::string Base64UrlDecode(std::string text) {
  for (char& ch : text) {
    if (ch == '-') ch = '+';
    else if (ch == '_') ch = '/';
  }
  while (text.size() % 4 != 0) text.push_back('=');
  std::string out(text.size() / 4 * 3, '\0');
  const int written = EVP_DecodeBlock(reinterpret_cast<unsigned char*>(&out[0]),
                                      reinterpret_cast<const unsigned char*>(text.data()),
                                      static_cast<int>(text.size()));
  if (written < 0) throw InvalidSignaturesError("signature is not valid base64url");
  int padding = 0;
  if (!text.empty() && text.back() == '=') ++padding;
  if (text.size() > 1 && text[text.size() - 2] == '=') ++padding;
  out.resize(static_cast<std::size_t>(written - padding));
  return out;
}

std::vector<unsigned char> RawToDer(const std::string& raw) {
  if (raw.size() != 64) throw InvalidSignaturesError("ES256 signature must be 64 bytes");
  BIGNUM* r = BN_bin2bn(reinterpret_cast<const unsigned char*>(raw.data()), 32, nullptr);
  BIGNUM* s = BN_bin2bn(reinterpret_cast<const unsigned char*>(raw.data() + 32), 32, nullptr);
  std::unique_ptr<ECDSA_SIG, SigDeleter> sig(ECDSA_SIG_new());
  if (!sig || !r || !s || ECDSA_SIG_set0(sig.get(), r, s) != 1) {
    BN_free(r);
    BN_free(s);
    throw InvalidSignaturesError("failed to encode ES256 signature");
  }
  const int length = i2d_ECDSA_SIG(sig.get(), nullptr);
  std::vector<unsigned char> der(static_cast<std::size_t>(length));
  unsigned char* cursor = der.data();
  i2d_ECDSA_SIG(sig.get(), &cursor);
  return der;
}

std::string DerToRaw(const unsigned char* der, std::size_t size) {
  const unsigned char* cursor = der;
  std::unique_ptr<ECDSA_SIG, SigDeleter> sig(d2i_ECDSA_SIG(nullptr, &cursor, static_cast<long>(size)));
  if (!sig) throw SignatureVerificationError("failed to decode ECDSA signature");
  const BIGNUM* r = nullptr;
  const BIGNUM* s = nullptr;
  ECDSA_SIG_get0(sig.get(), &r, &s);
  std::string raw(64, '\0');
  if (BN_bn2binpad(r, reinterpret_cast<unsigned char*>(&raw[0]), 32) != 32 ||
      BN_bn2binpad(s, reinterpret_cast<unsigned char*>(&raw[32]), 32) != 32) {
    throw SignatureVerificationError("failed to encode raw ES256 signature");
  }
  return raw;
}

PkeyPtr ReadPrivate(const std::string& pem) {
  BioPtr bio(BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())));
  PkeyPtr key(PEM_read_bio_PrivateKey(bio.get(), nullptr, nullptr, nullptr));
  if (!key) throw SignatureVerificationError("failed to read PEM private key");
  return key;
}

PkeyPtr ReadPublic(const std::string& pem) {
  BioPtr bio(BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())));
  PkeyPtr key(PEM_read_bio_PUBKEY(bio.get(), nullptr, nullptr, nullptr));
  if (!key) throw SignatureVerificationError("failed to read PEM public key");
  return key;
}

PkeyPtr P256FromXY(const std::string& x, const std::string& y) {
  unsigned char point[65];
  point[0] = 0x04;
  if (x.size() != 32 || y.size() != 32) return nullptr;
  std::memcpy(point + 1, x.data(), 32);
  std::memcpy(point + 33, y.data(), 32);
  std::unique_ptr<EVP_PKEY_CTX, PkeyCtxDeleter> ctx(EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr));
  if (!ctx || EVP_PKEY_fromdata_init(ctx.get()) != 1) return nullptr;
  char group[] = "P-256";
  OSSL_PARAM params[] = {
      OSSL_PARAM_construct_utf8_string(OSSL_PKEY_PARAM_GROUP_NAME, group, 0),
      OSSL_PARAM_construct_octet_string(OSSL_PKEY_PARAM_PUB_KEY, point, sizeof(point)),
      OSSL_PARAM_construct_end(),
  };
  EVP_PKEY* raw = nullptr;
  if (EVP_PKEY_fromdata(ctx.get(), &raw, EVP_PKEY_PUBLIC_KEY, params) != 1) return nullptr;
  return PkeyPtr(raw);
}

const EVP_MD* HashFor(const std::string& algorithm) {
  if (algorithm == "ES256" || algorithm == "RS256") return EVP_sha256();
  return nullptr;
}

bool VerifyWithKey(EVP_PKEY* key, const std::string& algorithm, const std::string& input,
                   const std::string& signature) {
  const EVP_MD* hash = HashFor(algorithm);
  if (!hash || !key) return false;
  std::string material = signature;
  if (algorithm == "ES256") {
    if (signature.size() != 64) return false;
    const auto der = RawToDer(signature);
    material.assign(reinterpret_cast<const char*>(der.data()), der.size());
  }
  MdPtr ctx(EVP_MD_CTX_new());
  if (!ctx || EVP_DigestVerifyInit(ctx.get(), nullptr, hash, nullptr, key) != 1) return false;
  return EVP_DigestVerify(ctx.get(), reinterpret_cast<const unsigned char*>(material.data()),
                          material.size(), reinterpret_cast<const unsigned char*>(input.data()),
                          input.size()) == 1;
}

std::string SignWithKey(EVP_PKEY* key, const std::string& algorithm, const std::string& input) {
  const EVP_MD* hash = HashFor(algorithm);
  if (!hash) throw SignatureVerificationError("unsupported JWS algorithm " + algorithm);
  MdPtr ctx(EVP_MD_CTX_new());
  if (!ctx || EVP_DigestSignInit(ctx.get(), nullptr, hash, nullptr, key) != 1) {
    throw SignatureVerificationError("failed to initialize signer");
  }
  std::size_t length = 0;
  if (EVP_DigestSign(ctx.get(), nullptr, &length, reinterpret_cast<const unsigned char*>(input.data()),
                     input.size()) != 1) {
    throw SignatureVerificationError("failed to sign agent card");
  }
  std::vector<unsigned char> der(length);
  if (EVP_DigestSign(ctx.get(), der.data(), &length,
                     reinterpret_cast<const unsigned char*>(input.data()), input.size()) != 1) {
    throw SignatureVerificationError("failed to sign agent card");
  }
  der.resize(length);
  if (algorithm == "ES256") return DerToRaw(der.data(), der.size());
  return std::string(reinterpret_cast<char*>(der.data()), der.size());
}

std::string ProtectedHeader(const std::string& algorithm, const std::string& kid) {
  std::string json = "{\"alg\":\"" + algorithm + "\"";
  if (!kid.empty()) json += ",\"kid\":\"" + kid + "\"";
  json += ",\"typ\":\"JOSE\"}";
  return Base64UrlEncode(json);
}

}  // namespace

std::string CanonicalizeAgentCard(const lf::a2a::v1::AgentCard& card) {
  lf::a2a::v1::AgentCard copy = card;
  copy.clear_signatures();
  try {
    json::Value value = json::Parse(ToJson(copy));
    value.Erase(json::JsonKey("signatures"));
    auto cleaned = json::CleanEmpty(value);
    if (!cleaned) return "{}";
    return CanonicalizeJson(json::Stringify(*cleaned));
  } catch (const json::ParseError& error) {
    throw CanonicalizationError(error.what());
  } catch (const CanonicalizationError&) {
    throw;
  }
}

void SignAgentCard(lf::a2a::v1::AgentCard* card,
                   const std::string& pem_private_key,
                   const std::string& algorithm,
                   const std::string& kid) {
  if (!card) throw InvalidParamsError("Agent card is required");
  const std::string payload = CanonicalizeAgentCard(*card);
  const std::string protected_header = ProtectedHeader(algorithm, kid);
  const std::string input = protected_header + "." + Base64UrlEncode(payload);
  auto key = ReadPrivate(pem_private_key);
  const std::string raw = SignWithKey(key.get(), algorithm, input);
  auto* signature = card->add_signatures();
  signature->set_protected_(protected_header);
  signature->set_signature(Base64UrlEncode(raw));
}

void VerifyAgentCard(const lf::a2a::v1::AgentCard& card,
                     const std::string& pem_public_key,
                     const std::vector<std::string>& algorithms) {
  if (card.signatures_size() == 0) {
    throw NoSignatureError("Agent card has no signatures");
  }
  const std::string payload = CanonicalizeAgentCard(card);
  auto key = ReadPublic(pem_public_key);
  bool verified = false;
  for (const auto& signature : card.signatures()) {
    json::Value header;
    try {
      header = json::Parse(Base64UrlDecode(signature.protected_()));
    } catch (const std::exception&) {
      continue;
    }
    const std::string algorithm = json::JsonText(
        header.Find(json::JsonKey("alg")) ? *header.Find(json::JsonKey("alg")) : json::Value{});
    if (algorithm.empty()) continue;
    bool allowed = algorithms.empty();
    for (const auto& candidate : algorithms) {
      if (candidate == algorithm) allowed = true;
    }
    if (!allowed) continue;
    try {
      const std::string raw = Base64UrlDecode(signature.signature());
      const std::string input = signature.protected_() + "." + Base64UrlEncode(payload);
      if (VerifyWithKey(key.get(), algorithm, input, raw)) verified = true;
    } catch (const std::exception&) {
    }
  }
  if (!verified) throw InvalidSignaturesError("no valid agent card signature");
}

bool VerifyEs256(const std::string& signing_input,
                 const std::string& signature_b64url,
                 const std::string& x_b64url,
                 const std::string& y_b64url) {
  try {
    const std::string raw = Base64UrlDecode(signature_b64url);
    auto key = P256FromXY(Base64UrlDecode(x_b64url), Base64UrlDecode(y_b64url));
    if (!key) return false;
    return VerifyWithKey(key.get(), "ES256", signing_input, raw);
  } catch (const std::exception&) {
    return false;
  }
}

}  // namespace a2a
