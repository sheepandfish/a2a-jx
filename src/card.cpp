#include "a2a/card_resolver.hpp"

#include "http_call.hpp"
#include "json.hpp"
#include "util.hpp"

namespace a2a {
namespace {

json::Value MapSecurity(const json::Value& list) {
  json::Value out;
  out.type = json::Value::Type::Array;
  if (list.type != json::Value::Type::Array) return out;
  for (const auto& item : list.array) {
    json::Value schemes;
    schemes.type = json::Value::Type::Object;
    if (item.type == json::Value::Type::Object) {
      for (const auto& entry : item.object) {
        json::Value scopes;
        scopes.type = json::Value::Type::Object;
        json::Value names;
        names.type = json::Value::Type::Array;
        if (entry.second.type == json::Value::Type::Array) names = entry.second;
        scopes.Set(json::JsonKey("list"), names);
        schemes.Set(entry.first, scopes);
      }
    }
    json::Value requirement;
    requirement.type = json::Value::Type::Object;
    requirement.Set(json::JsonKey("schemes"), schemes);
    out.array.push_back(std::move(requirement));
  }
  return out;
}

void KeepOneOauthFlow(json::Value& scheme) {
  auto* flows = scheme.Find(json::JsonKey("flows"));
  if (!flows || flows->type != json::Value::Type::Object) return;
  const char* order[] = {"authorizationCode", "clientCredentials", "implicit", "password"};
  std::u32string kept_name;
  json::Value kept;
  int present = 0;
  for (const char* name : order) {
    auto* flow = flows->Find(json::JsonKey(name));
    if (!flow || flow->type == json::Value::Type::Null) continue;
    ++present;
    if (kept_name.empty()) {
      kept_name = json::JsonKey(name);
      kept = *flow;
    }
  }
  if (present > 1) {
    flows->object.clear();
    flows->Set(kept_name, kept);
  }
}

json::Value RewriteCard(json::Value doc) {
  if (doc.type != json::Value::Type::Object) {
    throw InvalidParamsError("Agent card must be a JSON object");
  }
  if (auto* legacy = doc.Find(json::JsonKey("supportsAuthenticatedExtendedCard"))) {
    const bool enabled = legacy->type == json::Value::Type::Bool && legacy->b;
    doc.Erase(json::JsonKey("supportsAuthenticatedExtendedCard"));
    if (enabled) {
      json::Value caps;
      caps.type = json::Value::Type::Object;
      if (auto* existing = doc.Find(json::JsonKey("capabilities"))) {
        if (existing->type == json::Value::Type::Object) caps = *existing;
      }
      if (!caps.Find(json::JsonKey("extendedAgentCard"))) {
        json::Value flag;
        flag.type = json::Value::Type::Bool;
        flag.b = true;
        caps.Set(json::JsonKey("extendedAgentCard"), flag);
      }
      doc.Set(json::JsonKey("capabilities"), caps);
    }
  }

  std::string version = "0.3.0";
  if (auto* protocol = doc.Find(json::JsonKey("protocolVersion"))) {
    if (protocol->type == json::Value::Type::String) version = json::JsonText(*protocol);
  }
  if (!doc.Find(json::JsonKey("supportedInterfaces"))) {
    if (auto* url = doc.Find(json::JsonKey("url"))) {
      std::string transport = "JSONRPC";
      if (auto* preferred = doc.Find(json::JsonKey("preferredTransport"))) {
        if (preferred->type == json::Value::Type::String) transport = json::JsonText(*preferred);
      }
      json::Value interfaces;
      interfaces.type = json::Value::Type::Array;
      json::Value primary;
      primary.type = json::Value::Type::Object;
      primary.Set(json::JsonKey("url"), *url);
      primary.Set(json::JsonKey("protocolBinding"), json::JsonString(transport));
      primary.Set(json::JsonKey("protocolVersion"), json::JsonString(version));
      interfaces.array.push_back(std::move(primary));
      if (auto* extra = doc.Find(json::JsonKey("additionalInterfaces"))) {
        if (extra->type == json::Value::Type::Array) {
          for (const auto& item : extra->array) {
            json::Value mapped;
            mapped.type = json::Value::Type::Object;
            if (item.type == json::Value::Type::Object) {
              if (auto* item_url = item.Find(json::JsonKey("url"))) {
                mapped.Set(json::JsonKey("url"), *item_url);
              }
              if (auto* item_transport = item.Find(json::JsonKey("transport"))) {
                mapped.Set(json::JsonKey("protocolBinding"), *item_transport);
              }
            }
            mapped.Set(json::JsonKey("protocolVersion"), json::JsonString(version));
            interfaces.array.push_back(std::move(mapped));
          }
        }
      }
      doc.Set(json::JsonKey("supportedInterfaces"), interfaces);
    }
  }
  doc.Erase(json::JsonKey("url"));
  doc.Erase(json::JsonKey("preferredTransport"));
  doc.Erase(json::JsonKey("protocolVersion"));
  doc.Erase(json::JsonKey("additionalInterfaces"));

  if (auto* security = doc.Find(json::JsonKey("security"))) {
    if (!doc.Find(json::JsonKey("securityRequirements"))) {
      doc.Set(json::JsonKey("securityRequirements"), MapSecurity(*security));
    }
    doc.Erase(json::JsonKey("security"));
  }
  if (auto* skills = doc.Find(json::JsonKey("skills"))) {
    if (skills->type == json::Value::Type::Array) {
      for (auto& skill : skills->array) {
        if (skill.type != json::Value::Type::Object) continue;
        if (auto* skill_security = skill.Find(json::JsonKey("security"))) {
          if (!skill.Find(json::JsonKey("securityRequirements"))) {
            skill.Set(json::JsonKey("securityRequirements"), MapSecurity(*skill_security));
          }
          skill.Erase(json::JsonKey("security"));
        }
      }
    }
  }
  if (auto* schemes = doc.Find(json::JsonKey("securitySchemes"))) {
    if (schemes->type == json::Value::Type::Object) {
      for (auto& entry : schemes->object) {
        auto& scheme = entry.second;
        if (scheme.type != json::Value::Type::Object) continue;
        auto* kind = scheme.Find(json::JsonKey("type"));
        if (!kind) continue;
        const std::string type_name = json::JsonText(*kind);
        scheme.Erase(json::JsonKey("type"));
        std::string wrapper;
        if (type_name == "apiKey") {
          wrapper = "apiKeySecurityScheme";
          if (auto* location = scheme.Find(json::JsonKey("in"))) {
            scheme.Set(json::JsonKey("location"), *location);
            scheme.Erase(json::JsonKey("in"));
          }
        } else if (type_name == "http") {
          wrapper = "httpAuthSecurityScheme";
        } else if (type_name == "oauth2") {
          wrapper = "oauth2SecurityScheme";
          KeepOneOauthFlow(scheme);
        } else if (type_name == "openIdConnect") {
          wrapper = "openIdConnectSecurityScheme";
        } else if (type_name == "mutualTLS") {
          wrapper = "mtlsSecurityScheme";
        }
        if (wrapper.empty()) continue;
        json::Value wrapped;
        wrapped.type = json::Value::Type::Object;
        wrapped.Set(json::JsonKey(wrapper), scheme);
        scheme = std::move(wrapped);
      }
    }
  }
  return doc;
}

std::string StripSlash(std::string path) {
  while (!path.empty() && path.front() == '/') path.erase(path.begin());
  return path;
}

}  // namespace

lf::a2a::v1::AgentCard ParseAgentCardJson(const std::string& json_text) {
  json::Value rewritten;
  try {
    rewritten = RewriteCard(json::Parse(json_text));
  } catch (const json::ParseError& error) {
    throw InvalidParamsError(error.what());
  }
  lf::a2a::v1::AgentCard card;
  FromJson(json::Stringify(rewritten), &card);
  return card;
}

CardResolver::CardResolver(std::string base_url, std::string agent_card_path)
    : base_url_(std::move(base_url)), agent_card_path_(StripSlash(std::move(agent_card_path))) {
  while (!base_url_.empty() && base_url_.back() == '/') base_url_.pop_back();
}

lf::a2a::v1::AgentCard CardResolver::Get(const std::string& relative_card_path) const {
  const std::string segment =
      relative_card_path.empty() ? agent_card_path_ : StripSlash(relative_card_path);
  const std::string url = segment.empty() ? base_url_ : base_url_ + "/" + segment;
  const HttpResult response = HttpCall("GET", url, {}, "", "");
  if (response.status == 0) {
    throw InternalError("failed to fetch agent card from " + url + ": " + response.error);
  }
  if (response.status < 200 || response.status >= 300) {
    throw InternalError("failed to fetch agent card from " + url + " (HTTP " +
                        std::to_string(response.status) + ")");
  }
  return ParseAgentCardJson(response.body);
}

}  // namespace a2a
