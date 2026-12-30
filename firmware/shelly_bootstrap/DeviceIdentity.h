#pragma once
#include <string>

namespace release {
struct Identity {
  std::string admin, ap;

  bool decode(const std::string& record) {
    if (record.size() < 7 || record.compare(0, 3, "v1|") || record[6] != '|') return false;
    size_t count = 0;
    for (size_t i = 3; i <= 5; ++i) {
      if (record[i] < '0' || record[i] > '9') return false;
      count = count * 10 + record[i] - '0';
    }
    if (record.size() < count + 7) return false;
    auto first = record.substr(7, count);
    auto second = record.substr(7 + count);
    if (first.size() < 16 || first.size() > 128 || second.size() < 8 ||
        second.size() > 63 || first == second) return false;
    for (unsigned char c : first + second) if (c < 32 || c > 126) return false;
    admin = first;
    ap = second;
    return true;
  }
};

// A single NVS record avoids activating half-written credentials.
template<class Store>
bool load(Store& store, Identity& identity, const char* seed = nullptr) {
  if (!store.isKey("credentials")) {
    Identity candidate;
    if (!seed || !candidate.decode(seed) || !store.putString("credentials", seed)) return false;
  }
  std::string record = store.getString("credentials", "").c_str();
  if (seed && record != seed) return false;
  return identity.decode(record);
}
}
