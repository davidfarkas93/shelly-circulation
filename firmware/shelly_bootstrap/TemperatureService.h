#pragma once
#include <cstdint>

namespace circulation {
enum class SensorError : uint8_t { None, NotImplemented, Missing, Crc, Conversion, PowerOn, Range, Stale, UnsupportedPower, Unassigned };
struct Temperature {
  float c = 0;
  uint64_t measured_ms = 0;
  uint32_t conversion_id = 0;
  SensorError error = SensorError::NotImplemented;
  bool valid(uint64_t now, uint32_t max_age_ms) const;
};
struct Temperatures { Temperature supply, returned; };

// Adapter contract: one increasing conversion_id per COMPLETED hardware conversion.
// The hardware driver must verify ROM/scratchpad CRC and the conversion-complete bit.
// Merely re-reading a cached scratchpad must never refresh measured_ms.
class TemperatureService {
 public:
  void submit(bool supply, float c, uint32_t conversion_id, uint64_t now,
              bool crc_ok, bool conversion_complete, bool power_on_value);
  void unavailable(bool supply, SensorError error);
  Temperatures snapshot(uint64_t now, uint32_t max_age_ms) const;
 private:
  Temperatures values_{};
};
const char* name(SensorError error);
}  // namespace circulation
