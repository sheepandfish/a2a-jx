#pragma once

// Tiny shared test framework for the a2a-cpp suites. Each test file
// implements one or more `void TestXxx()` functions; test_main.cpp runs them
// all and exits non-zero when any Expect failed.

#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace a2atest {

inline int& FailureCount() {
  static int count = 0;
  return count;
}

inline void Expect(bool condition, const std::string& message) {
  if (condition) return;
  std::cerr << "FAIL " << message << "\n";
  ++FailureCount();
}

// Expects fn() to throw exactly Error (derived classes count).
template <typename Error, typename Fn>
void ExpectThrows(Fn&& fn, const std::string& message) {
  try {
    fn();
  } catch (const Error&) {
    return;
  } catch (const std::exception& error) {
    std::cerr << "FAIL " << message << " (threw " << typeid(error).name() << ": " << error.what()
              << ")\n";
    ++FailureCount();
    return;
  }
  std::cerr << "FAIL " << message << " (nothing thrown)\n";
  ++FailureCount();
}

// Expects fn() to throw Error whose what() contains `needle`.
template <typename Error, typename Fn>
void ExpectThrowsWith(Fn&& fn, const std::string& needle, const std::string& message) {
  try {
    fn();
  } catch (const Error& error) {
    if (std::string(error.what()).find(needle) == std::string::npos) {
      std::cerr << "FAIL " << message << " (message '" << error.what() << "' lacks '" << needle
                << "')\n";
      ++FailureCount();
    }
    return;
  } catch (const std::exception& error) {
    std::cerr << "FAIL " << message << " (threw " << typeid(error).name() << ": " << error.what()
              << ")\n";
    ++FailureCount();
    return;
  }
  std::cerr << "FAIL " << message << " (nothing thrown)\n";
  ++FailureCount();
}

inline std::string ReadFile(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) throw std::runtime_error("cannot read " + path);
  std::ostringstream buffer;
  buffer << input.rdbuf();
  return buffer.str();
}

inline std::string Hex(const std::string& bytes) {
  static const char* digits = "0123456789abcdef";
  std::string out(bytes.size() * 2, '0');
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    const auto value = static_cast<unsigned char>(bytes[i]);
    out[i * 2] = digits[value >> 4];
    out[i * 2 + 1] = digits[value & 0xF];
  }
  return out;
}

inline std::string UnHex(const std::string& hex) {
  std::string out;
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    out.push_back(static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16)));
  }
  return out;
}

inline std::string Base64Url(const std::string& data) {
  static const char* digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string out;
  std::uint32_t buffer = 0;
  int bits = 0;
  for (unsigned char byte : data) {
    buffer = (buffer << 8) | byte;
    bits += 8;
    while (bits >= 6) {
      bits -= 6;
      out.push_back(digits[(buffer >> bits) & 0x3F]);
    }
  }
  if (bits > 0) out.push_back(digits[(buffer << (6 - bits)) & 0x3F]);
  return out;
}

inline std::string Base64UrlDecode(const std::string& text) {
  auto value_of = [](char ch) -> int {
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '-' || ch == '+') return 62;
    if (ch == '_' || ch == '/') return 63;
    return -1;
  };
  std::string out;
  std::uint32_t buffer = 0;
  int bits = 0;
  for (char ch : text) {
    const int value = value_of(ch);
    if (value < 0) continue;
    buffer = (buffer << 6) | static_cast<std::uint32_t>(value);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<char>((buffer >> bits) & 0xFF));
    }
  }
  return out;
}

}  // namespace a2atest
