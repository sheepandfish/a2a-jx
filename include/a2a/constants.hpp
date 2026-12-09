#pragma once

namespace a2a {

inline constexpr char kAgentCardWellKnownPath[] = "/.well-known/agent-card.json";
inline constexpr char kVersionHeader[] = "A2A-Version";
inline constexpr char kProtocolVersion10[] = "1.0";
inline constexpr char kProtocolVersion03[] = "0.3";
inline constexpr char kJsonMediaType[] = "application/a2a+json";
inline constexpr int kDefaultListTasksPageSize = 50;
inline constexpr int kMaxListTasksPageSize = 100;

}  // namespace a2a
