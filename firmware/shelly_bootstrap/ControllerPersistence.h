#pragma once
#include "ControllerCore.h"
#include "SensorBus.h"
#include <array>
#include <cstddef>

namespace circulation {
struct StoredRecord {
  std::array<uint8_t, 384> bytes{};
  size_t size = 0;
};
StoredRecord encodeConfig(const Config& config);
bool decodeConfig(const uint8_t* data, size_t size, Config& config);
StoredRecord encodeCounters(const Counters& counters);
bool decodeCounters(const uint8_t* data, size_t size, Counters& counters);
StoredRecord encodeRoles(const SensorRoles& roles);
bool decodeRoles(const uint8_t* data,size_t size,SensorRoles& roles);
StoredRecord encodeEnabled(bool enabled);
bool decodeEnabled(const uint8_t* data,size_t size,bool& enabled);
class WriteLimiter {
 public:
  explicit WriteLimiter(uint64_t interval_ms) : interval_(interval_ms) {}
  bool due(uint64_t now, bool dirty) const { return dirty && (!written_ || (now >= last_ && now - last_ >= interval_)); }
  void committed(uint64_t now) { written_ = true; last_ = now; }
 private:
  uint64_t interval_, last_ = 0;
  bool written_ = false;
};
}
