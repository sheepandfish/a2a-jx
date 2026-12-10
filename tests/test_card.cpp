// Agent card tests: the v0.3 -> v1.0 legacy rewrite performed while parsing
// card JSON, and the CardResolver HTTP fetch (mirrors a2a-python
// tests/test_types.py card fixtures and client card resolution tests).
#include "a2a/card_resolver.hpp"

#include "test_framework.hpp"
#include "test_helpers.hpp"

namespace {

using a2atest::CaptureServer;
using a2atest::Expect;
using a2atest::ExpectThrows;

std::string WrapSchemes(const std::string& scheme_name, const std::string& scheme_body) {
  return std::string(R"({"name":"a","description":"d","version":"1.0.0",)") +
         R"("supportedInterfaces":[{"url":"http://x/","protocolBinding":"JSONRPC","protocolVersion":"1.0"}],)" +
         R"("securitySchemes":{")" + scheme_name + "\":" + scheme_body + "}}";
}

void TestSchemeWrappers() {
  // apiKey: the legacy "in" field becomes "location".
  const auto api_key = a2a::ParseAgentCardJson(
      WrapSchemes("key", R"({"type":"apiKey","in":"header","name":"X-API-Key"})"));
  const auto& key_scheme = api_key.security_schemes().at("key");
  Expect(key_scheme.has_api_key_security_scheme(), "apiKey wrapped");
  Expect(key_scheme.api_key_security_scheme().location() == "header", "apiKey in->location");
  Expect(key_scheme.api_key_security_scheme().name() == "X-API-Key", "apiKey name kept");

  // http.
  const auto http = a2a::ParseAgentCardJson(
      WrapSchemes("bearer", R"({"type":"http","scheme":"Bearer","bearerFormat":"JWT"})"));
  const auto& http_scheme = http.security_schemes().at("bearer");
  Expect(http_scheme.has_http_auth_security_scheme(), "http wrapped");
  Expect(http_scheme.http_auth_security_scheme().scheme() == "Bearer", "http scheme kept");
  Expect(http_scheme.http_auth_security_scheme().bearer_format() == "JWT", "bearerFormat kept");

  // oauth2 with a single flow is left alone.
  const auto single = a2a::ParseAgentCardJson(WrapSchemes(
      "oauth", R"({"type":"oauth2","flows":{"clientCredentials":{"tokenUrl":"https://t","scopes":{"s":"d"}}}})"));
  Expect(single.security_schemes().at("oauth").oauth2_security_scheme().flows().has_client_credentials(),
         "single oauth flow kept");

  // oauth2 with several flows keeps exactly one, in priority order
  // authorizationCode > clientCredentials > implicit > password.
  const auto multi = a2a::ParseAgentCardJson(WrapSchemes(
      "oauth",
      R"({"type":"oauth2","flows":{"password":{"tokenUrl":"https://t","scopes":{}},)"
      R"("authorizationCode":{"authorizationUrl":"https://a","tokenUrl":"https://t","scopes":{"s":"d"}}}})"));
  const auto& flows = multi.security_schemes().at("oauth").oauth2_security_scheme().flows();
  Expect(flows.has_authorization_code(), "multi-flow oauth keeps authorizationCode");
  Expect(!flows.has_password(), "lower priority flow dropped");

  const auto cc = a2a::ParseAgentCardJson(WrapSchemes(
      "oauth",
      R"({"type":"oauth2","flows":{"implicit":{"authorizationUrl":"https://a","scopes":{}},)"
      R"("clientCredentials":{"tokenUrl":"https://t","scopes":{}}}})"));
  Expect(cc.security_schemes().at("oauth").oauth2_security_scheme().flows().has_client_credentials(),
         "clientCredentials beats implicit");

  // openIdConnect.
  const auto oidc = a2a::ParseAgentCardJson(
      WrapSchemes("oidc", R"({"type":"openIdConnect","openIdConnectUrl":"https://idp/.well-known"})"));
  Expect(oidc.security_schemes().at("oidc").has_open_id_connect_security_scheme(), "oidc wrapped");
  Expect(oidc.security_schemes().at("oidc").open_id_connect_security_scheme().open_id_connect_url() ==
             "https://idp/.well-known",
         "oidc url kept");

  // mutualTLS.
  const auto mtls =
      a2a::ParseAgentCardJson(WrapSchemes("tls", R"({"type":"mutualTLS","description":"m"})"));
  Expect(mtls.security_schemes().at("tls").has_mtls_security_scheme(), "mutualTLS wrapped");
}

void TestExtendedCardFlag() {
  const std::string base =
      R"({"name":"a","description":"d","version":"1.0.0",)"
      R"("supportedInterfaces":[{"url":"http://x/","protocolBinding":"JSONRPC","protocolVersion":"1.0"}])";
  const auto on = a2a::ParseAgentCardJson(base + R"(,"supportsAuthenticatedExtendedCard":true})");
  Expect(on.capabilities().extended_agent_card(), "supportsAuthenticatedExtendedCard -> capability");
  const auto off = a2a::ParseAgentCardJson(base + R"(,"supportsAuthenticatedExtendedCard":false})");
  Expect(!off.capabilities().extended_agent_card(), "false flag stays off");

  // An explicit capability wins over a stale legacy flag? The legacy flag is
  // removed and only enables the capability, never disables it.
  const auto keep =
      a2a::ParseAgentCardJson(base +
                              R"(,"capabilities":{"streaming":true,"extendedAgentCard":true},)"
                              R"("supportsAuthenticatedExtendedCard":true})");
  Expect(keep.capabilities().streaming(), "existing capabilities preserved");
}

void TestInterfaceRewrite() {
  const auto card = a2a::ParseAgentCardJson(
      R"({"name":"a","description":"d","version":"1.0.0","url":"https://agent.example/a2a",)"
      R"("preferredTransport":"GRPC","protocolVersion":"0.3",)"
      R"("additionalInterfaces":[{"url":"https://agent.example/rest","transport":"HTTP+JSON"}]})");
  Expect(card.supported_interfaces_size() == 2, "url + additionalInterfaces -> supportedInterfaces");
  Expect(card.supported_interfaces(0).url() == "https://agent.example/a2a", "primary url");
  Expect(card.supported_interfaces(0).protocol_binding() == "GRPC", "preferredTransport used");
  Expect(card.supported_interfaces(0).protocol_version() == "0.3", "protocolVersion carried");
  Expect(card.supported_interfaces(1).url() == "https://agent.example/rest", "extra url");
  Expect(card.supported_interfaces(1).protocol_binding() == "HTTP+JSON", "extra transport mapped");

  // No preferredTransport defaults to JSONRPC; no protocolVersion defaults 0.3.0.
  const auto minimal = a2a::ParseAgentCardJson(
      R"({"name":"a","description":"d","version":"1.0.0","url":"https://agent.example/"})");
  Expect(minimal.supported_interfaces(0).protocol_binding() == "JSONRPC", "default JSONRPC");
  Expect(minimal.supported_interfaces(0).protocol_version() == "0.3.0", "default version 0.3.0");
}

void TestSecurityRequirements() {
  const auto card = a2a::ParseAgentCardJson(
      R"({"name":"a","description":"d","version":"1.0.0",)"
      R"("supportedInterfaces":[{"url":"http://x/","protocolBinding":"JSONRPC","protocolVersion":"1.0"}],)"
      R"("security":[{"oauth2":["read","write"]},{"apiKey":[]}],)"
      R"("skills":[{"id":"s","name":"s","description":"s","tags":["t"],)"
      R"("security":[{"mtls":[]}]}],)"
      R"("securitySchemes":{"oauth2":{"type":"oauth2","flows":{"clientCredentials":{"tokenUrl":"https://t","scopes":{}}}},)"
      R"("apiKey":{"type":"apiKey","in":"query","name":"k"},)"
      R"("mtls":{"type":"mutualTLS"}}})");
  Expect(card.security_requirements_size() == 2, "top-level security -> securityRequirements");
  const auto& first = card.security_requirements(0).schemes();
  Expect(first.at("oauth2").list_size() == 2 && first.at("oauth2").list(0) == "read",
         "scopes preserved");
  Expect(card.security_requirements(1).schemes().at("apiKey").list_size() == 0,
         "empty scope list preserved");
  Expect(card.skills(0).security_requirements_size() == 1, "skill-level security rewritten");
  Expect(card.skills(0).security_requirements(0).schemes().contains("mtls"),
         "skill scheme requirement kept");
}

void TestParseErrors() {
  ExpectThrows<a2a::InvalidParamsError>([] { a2a::ParseAgentCardJson("not json"); },
                                      "malformed card rejected");
  ExpectThrows<a2a::InvalidParamsError>([] { a2a::ParseAgentCardJson("[1,2]"); },
                                      "non-object card rejected");
}

void TestCardResolver() {
  CaptureServer server;
  const std::string card_json =
      R"({"name":"a","description":"d","version":"1.0.0",)"
      R"("supportedInterfaces":[{"url":"http://x/","protocolBinding":"JSONRPC","protocolVersion":"1.0"}]})";
  server.Respond("GET", R"(/.well-known/agent-card\.json)", 200, card_json);
  server.Respond("GET", R"(/custom/card\.json)", 200, card_json);
  server.Respond("GET", R"(/missing)", 404, "{}");
  server.Start();

  // Default well-known path.
  a2a::CardResolver resolver(server.BaseUrl());
  Expect(resolver.Get().name() == "a", "resolver fetches the well-known card");
  // Constructor-provided custom path, and per-call relative path.
  a2a::CardResolver custom(server.BaseUrl() + "/", "/custom/card.json");
  Expect(custom.Get().name() == "a", "custom card path honored (slashes trimmed)");
  // Non-2xx responses fail.
  ExpectThrows<a2a::InternalError>([&] { resolver.Get("/missing"); }, "404 surfaces as InternalError");
  // Connection refused fails.
  const int dead = CaptureServer::DeadPort();
  a2a::CardResolver unreachable("http://127.0.0.1:" + std::to_string(dead));
  ExpectThrows<a2a::InternalError>([&] { unreachable.Get(); }, "unreachable host raises InternalError");
}

}  // namespace

void TestCard() {
  TestSchemeWrappers();
  TestExtendedCardFlag();
  TestInterfaceRewrite();
  TestSecurityRequirements();
  TestParseErrors();
  TestCardResolver();
}
