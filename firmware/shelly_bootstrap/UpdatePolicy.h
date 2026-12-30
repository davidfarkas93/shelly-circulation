#pragma once
#include "ReleaseProof.h"
#include <cstring>

namespace release {
constexpr auto releases = "https://github.com/davidfarkas93/shelly-circulation/releases/";
constexpr size_t maxBytes = 0x330000;

struct Offer {
  std::string version, proof;
  size_t bytes = 0;
  bool newer(const char* running) const {
    uint64_t before, after;
    return release::version(running, before) && release::version(version, after) && after > before;
  }
};

inline bool allowedUrl(const std::string& url) {
  if (url.size() > 3072) return false;
  for (unsigned char c : url) if (c <= 32 || c >= 127 || c == '\\' || c == '#') return false;
  return url.find(releases) == 0 || url.find("https://release-assets.githubusercontent.com/") == 0;
}

inline bool allowedControl(bool enabled, bool tls, bool authenticated, bool migration) {
  return enabled && tls && authenticated && !migration;
}

struct Command {
  char payload[80]{};
  uint32_t generation = 0;
  uint64_t time = 0;

  bool capture(const char* data, int length, int total, bool retained, bool duplicate,
               uint32_t epoch, uint64_t received) {
    if (!data || retained || duplicate || length != total || length <= 0 ||
        size_t(length) >= sizeof(payload) || std::memchr(data, 0, length)) return false;
    std::memcpy(payload, data, length);
    payload[length] = 0;
    generation = epoch;
    time = received;
    return true;
  }

  bool matches(const std::string& expected, uint32_t epoch, uint64_t now) const {
    return !expected.empty() && generation == epoch && now - time < 15000 && expected == payload;
  }
};

template<class Status, class Fault>
bool idle(const Status& status, Fault clear) {
  const auto& c = status.controller;
  return status.task_running && status.persistence_ok && !status.maintenance_acknowledged &&
         !c.pump_running && !c.diagnostic_running && !c.hygiene_running && c.fault == clear;
}

// Both the host fixture and the ESP use the same length, digest and activation gate.
template<class Source, class Sink, class Verifier>
bool transfer(Source& source, Sink& sink, Verifier& verifier, size_t expected) {
  if (expected < 1024 || expected > maxBytes || !source.open(expected)) return false;
  unsigned char buffer[1024];
  size_t left = expected;
  while (left) {
    size_t count = left < sizeof(buffer) ? left : sizeof(buffer);
    size_t used = 0;
    while (used < count) {
      int n = source.read(buffer + used, count - used);
      if (n <= 0 || size_t(n) > count - used) return false;
      used += size_t(n);
    }
    if (left == expected && !sink.begin(buffer, expected)) return false;
    if (!verifier.append(buffer, count) || !sink.write(buffer, count)) return false;
    left -= count;
  }
  return source.complete() && verifier.matches() && sink.activate();
}
}
