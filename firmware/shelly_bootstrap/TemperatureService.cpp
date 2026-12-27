#include "TemperatureService.h"
#include <cmath>
#include <initializer_list>

namespace circulation {
bool Temperature::valid(uint64_t now, uint32_t max_age_ms) const {
  return error == SensorError::None && std::isfinite(c) && c >= -20 && c <= 100 &&
         now >= measured_ms && now - measured_ms <= max_age_ms;
}
void TemperatureService::submit(bool supply, float c, uint32_t sequence, uint64_t now,
                                bool crc_ok, bool complete, bool power_on) {
  auto& value = supply ? values_.supply : values_.returned;
  if (!crc_ok) { value.error = SensorError::Crc; return; }
  if (!complete) { value.error = SensorError::Conversion; return; }
  if (power_on) { value.error = SensorError::PowerOn; return; }
  if (!std::isfinite(c) || c < -20 || c > 100) { value.error = SensorError::Range; return; }
  // Sequence may wrap once; reject duplicates and old/out-of-order readings.
  if (value.conversion_id && int32_t(sequence - value.conversion_id) <= 0) return;
  if (!sequence) { value.error = SensorError::Conversion; return; }
  value = {c, now, sequence, SensorError::None};
}
void TemperatureService::unavailable(bool supply, SensorError error) {
  (supply ? values_.supply : values_.returned).error = error;
}
Temperatures TemperatureService::snapshot(uint64_t now, uint32_t max_age_ms) const {
  auto result = values_;
  for (auto* value : {&result.supply, &result.returned}) {
    if (value->error == SensorError::None && !value->valid(now, max_age_ms)) value->error = SensorError::Stale;
  }
  return result;
}
const char* name(SensorError error) {
  switch (error) {
    case SensorError::None: return "OK";
    case SensorError::NotImplemented: return "DRIVER_NOT_IMPLEMENTED";
    case SensorError::Missing: return "MISSING";
    case SensorError::Crc: return "CRC";
    case SensorError::Conversion: return "CONVERSION";
    case SensorError::PowerOn: return "POWER_ON_VALUE";
    case SensorError::Range: return "RANGE";
    case SensorError::Stale: return "STALE";
    case SensorError::UnsupportedPower: return "PARASITE_POWER_UNSUPPORTED";
    case SensorError::Unassigned: return "ROLE_UNASSIGNED";
  }
  return "UNKNOWN";
}
}
