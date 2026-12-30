// Degraded Operation Manager - shared command line support.
//
// Copyright 2026 Summon Software Labs.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <shellapi.h>
#endif

#include <algorithm>
#include <filesystem>
#include <initializer_list>
#include <utility>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dom/dom.hpp"

namespace dom::tools {

/// Parsed command line: positional arguments plus --name value options.
struct Arguments {
  std::vector<std::string> positional;
  std::map<std::string, std::string> options;

  bool Has(const std::string& name) const { return options.find(name) != options.end(); }

  std::optional<std::string> Get(const std::string& name) const {
    const auto found = options.find(name);
    if (found == options.end()) {
      return std::nullopt;
    }
    return found->second;
  }

  std::string GetOr(const std::string& name, const std::string& fallback) const {
    const auto found = options.find(name);
    return found == options.end() ? fallback : found->second;
  }
};

inline Result<std::uint64_t> ParseUnsigned(const std::string& text, const char* what) {
  if (text.empty()) {
    return Result<std::uint64_t>::Err(ErrorCode::InvalidArgument,
                                      std::string(what) + " must not be empty");
  }
  std::uint64_t value = 0;
  for (char c : text) {
    if (c < '0' || c > '9') {
      return Result<std::uint64_t>::Err(ErrorCode::InvalidArgument,
                                        std::string(what) + " must be a decimal integer");
    }
    const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
    if (value > (0xFFFFFFFFFFFFFFFFull - digit) / 10ull) {
      return Result<std::uint64_t>::Err(ErrorCode::Overflow,
                                        std::string(what) + " does not fit in 64 bits");
    }
    value = value * 10ull + digit;
  }
  return Result<std::uint64_t>::Ok(value);
}

/// The arguments of the process as UTF-8, which is what every path has to be.
/// On Windows main() receives them in the code page of the machine.
inline std::vector<std::string> ProcessArguments(int argc, char** argv) {
#ifdef _WIN32
  static_cast<void>(argc);
  static_cast<void>(argv);
  std::vector<std::string> arguments;
  int count = 0;
  LPWSTR* wide = CommandLineToArgvW(GetCommandLineW(), &count);
  for (int i = 0; wide != nullptr && i < count; ++i) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, nullptr, 0, nullptr, nullptr);
    std::string text(static_cast<std::size_t>(size > 0 ? size : 1), '\0');
    if (size > 0) {
      WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, text.data(), size, nullptr, nullptr);
    }
    text.pop_back();
    arguments.push_back(std::move(text));
  }
  if (wide != nullptr) {
    LocalFree(wide);
  }
  return arguments;
#else
  return std::vector<std::string>(argv, argv + argc);
#endif
}

/// The first token names the program or the command and is not parsed.
inline Result<Arguments> ParseArguments(const std::vector<std::string>& tokens) {
  Arguments arguments;
  std::size_t index = 1;
  while (index < tokens.size()) {
    const std::string& token = tokens[index];
    if (token.size() > 2 && token.compare(0, 2, "--") == 0) {
      const std::string name = token.substr(2);
      if (index + 1 >= tokens.size() || tokens[index + 1].compare(0, 2, "--") == 0) {
        return Result<Arguments>::Err(ErrorCode::InvalidArgument,
                                      "option --" + name + " requires a value");
      }
      if (!arguments.options.emplace(name, tokens[index + 1]).second) {
        return Result<Arguments>::Err(ErrorCode::InvalidArgument,
                                      "option --" + name + " is given twice");
      }
      index += 2;
      continue;
    }
    arguments.positional.push_back(token);
    ++index;
  }
  return Result<Arguments>::Ok(std::move(arguments));
}

/// Refuses what a command does not know instead of leaving it unnoticed.
inline Status CheckArguments(const Arguments& arguments, std::size_t positional,
                             std::initializer_list<std::string_view> known) {
  if (arguments.positional.size() > positional) {
    return Status::Error(ErrorCode::InvalidArgument,
                         "unexpected argument " + arguments.positional[positional]);
  }
  for (const auto& option : arguments.options) {
    if (std::find(known.begin(), known.end(), option.first) == known.end()) {
      return Status::Error(ErrorCode::InvalidArgument, "unknown option --" + option.first);
    }
  }
  if (const auto key = arguments.Get("key"); key.has_value() && !Digest::FromHex(key.value())) {
    return Status::Error(ErrorCode::InvalidArgument, "key must be 64 hex characters");
  }
  return Status::Ok();
}

inline Result<std::string> ReadWholeFile(const std::string& path) {
  std::ifstream stream(std::filesystem::path(std::u8string(path.begin(), path.end())),
                       std::ios::binary);
  if (!stream) {
    return Result<std::string>::Err(ErrorCode::NotFound, "cannot open " + path);
  }
  std::string text;
  // The staging buffer lives on the heap: a 64 KB stack frame is a real
  // limitation on threads with small stacks.
  std::vector<char> buffer(16384);
  while (stream) {
    stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const std::streamsize got = stream.gcount();
    if (got <= 0) {
      break;
    }
    text.append(buffer.data(), static_cast<std::size_t>(got));
    if (text.size() > 64u * 1024u * 1024u) {
      return Result<std::string>::Err(ErrorCode::LimitExceeded, "input file is too large");
    }
  }
  return Result<std::string>::Ok(std::move(text));
}

inline Result<PolicyDocument> LoadPolicy(const std::string& path) {
  auto text = ReadWholeFile(path);
  if (!text) {
    return Result<PolicyDocument>::Err(text.status());
  }
  auto policy = DecodePolicyText(text.value());
  if (!policy) {
    return Result<PolicyDocument>::Err(policy.status());
  }
  Status validation = ValidatePolicy(policy.value());
  if (!validation.ok()) {
    return Result<PolicyDocument>::Err(validation);
  }
  return policy;
}

inline Result<EvidenceSnapshot> LoadEvidence(const std::string& path) {
  auto text = ReadWholeFile(path);
  if (!text) {
    return Result<EvidenceSnapshot>::Err(text.status());
  }
  return DecodeEvidenceText(text.value());
}

inline Result<Digest> LoadDigestOr(const std::optional<std::string>& text, const Digest& fallback) {
  if (!text.has_value()) {
    return Result<Digest>::Ok(fallback);
  }
  return Digest::FromHex(text.value());
}

/// Deterministic idempotency key derived from the operation name and its
/// canonical arguments, so replaying the same command line is idempotent while
/// a different command line is a different request.
inline Digest DerivedKey(const std::string& operation,
                         const std::vector<std::string>& parts) {
  Sha256 hasher;
  hasher.Update(std::string_view(operation));
  for (const std::string& part : parts) {
    hasher.Update(std::string_view("\x1f"));
    hasher.Update(std::string_view(part));
  }
  return hasher.Finish();
}

inline std::uint64_t NowMillis() {
  using namespace std::chrono;
  return static_cast<std::uint64_t>(
      duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

inline int Fail(const Status& status) {
  std::cerr << "error: " << status.ToString() << "\n";
  return 2;
}

/// A command whose answer could not be written has not succeeded.
inline int Finish(int code) {
  std::cout.flush();
  if (!std::cout && code == 0) {
    std::cerr << "error: the answer could not be written\n";
    return 2;
  }
  return code;
}
inline int Fail(const std::string& message) {
  std::cerr << "error: " << message << "\n";
  return 1;
}

}  // namespace dom::tools
