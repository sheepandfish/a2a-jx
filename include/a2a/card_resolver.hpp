#pragma once

#include "a2a/export.hpp"

#include "a2a.pb.h"

#include <string>

namespace a2a {

// Parses an Agent Card JSON document, including the 0.3 field names
// (url, preferredTransport, additionalInterfaces, security, security scheme type).
A2A_API lf::a2a::v1::AgentCard ParseAgentCardJson(const std::string& json);

class A2A_API CardResolver {
 public:
  CardResolver(std::string base_url,
               std::string agent_card_path = kCardPath());
  lf::a2a::v1::AgentCard Get(const std::string& relative_card_path = {}) const;

  static const char* kCardPath() { return "/.well-known/agent-card.json"; }

 private:
  std::string base_url_;
  std::string agent_card_path_;
};

}  // namespace a2a
