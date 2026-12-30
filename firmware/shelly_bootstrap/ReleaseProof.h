#pragma once
#include <cstdint>
#include <string>
#include <cstdio>

namespace release {
inline bool version(const std::string& text, uint64_t& value) {
  value = 0;
  size_t pos = 0;
  for (int i = 0; i < 3; ++i) {
    if (i && (pos >= text.size() || text[pos++] != '.')) return false;
    size_t start = pos;
    unsigned part = 0;
    while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
      part = part * 10 + (text[pos++] - '0');
      if (part > 65535) return false;
    }
    if (start == pos || (pos > start + 1 && text[start] == '0')) return false;
    value = (value << 16) | part;
  }
  return pos == text.size();
}

inline bool unhex(const std::string& s, unsigned char* dest) {
  for (size_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    int n = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
    if (n < 0) return false;
    dest[i/2] = i%2 ? dest[i/2] | n : n << 4;
  }
  return true;
}

struct Proof {
  unsigned char digest[32], signature[72];
  size_t length = 0;
  std::string message;
  bool parse(const std::string& header, size_t size, const char* current, bool migrating) {
    auto a = header.find(':');
    if (a == std::string::npos || a > 17 || header.size() < a + 66 ||
        header[a+65] != ':' || header.size() > a + 66 + 144) return false;
    auto next = header.substr(0, a);
    auto hash = header.substr(a + 1, 64);
    auto sig = header.substr(a + 66);
    uint64_t before, after;
    if (!version(current, before) || !version(next, after) ||
        after < before || (after == before && !migrating) ||
        sig.size() < 16 || sig.size()%2 || !unhex(hash, digest) || !unhex(sig, signature)) return false;
    length = sig.size()/2;
    message = "shelly-circulation:esp32c6:8mb:ota:" + next + ":" + std::to_string(size) + ":" + hash;
    return true;
  }
};
}
