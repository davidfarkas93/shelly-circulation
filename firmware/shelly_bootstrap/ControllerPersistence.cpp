#include "ControllerPersistence.h"
#include <cstring>

namespace circulation {
namespace {
uint32_t crc32(const uint8_t* bytes, size_t length) {
  uint32_t crc = 0xffffffffu;
  for (size_t i = 0; i < length; ++i) {
    crc ^= bytes[i];
    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}
struct Writer {
  StoredRecord record{};
  void u32(uint32_t value) { for (int i=0; i<4; ++i) record.bytes[record.size++] = uint8_t(value >> (i*8)); }
  void u64(uint64_t value) { u32(uint32_t(value)); u32(uint32_t(value >> 32)); }
  void real(float value) { uint32_t bits; std::memcpy(&bits, &value, 4); u32(bits); }
  StoredRecord finish() { u32(crc32(record.bytes.data(), record.size)); return record; }
};
struct Reader {
  const uint8_t* data;
  size_t cursor = 0;
  uint32_t u32() { uint32_t value=0; for (int i=0;i<4;++i) value |= uint32_t(data[cursor++]) << (8*i); return value; }
  uint64_t u64() { uint64_t low=u32(); return low | (uint64_t(u32()) << 32); }
  float real() { uint32_t bits=u32(); float value; std::memcpy(&value,&bits,4); return value; }
};
bool envelope(const uint8_t* data, size_t size, size_t expected, uint32_t magic, uint32_t version=1) {
  if (!data || size != expected) return false;
  Reader reader{data};
  if (reader.u32() != magic || reader.u32() != version) return false;
  Reader footer{data + size - 4};
  return footer.u32() == crc32(data,size-4);
}
}
StoredRecord encodeConfig(const Config& c) {
  Writer w;
  w.u32(0x43495243); w.u32(4);  // Schemas 1–3 upgrade in observation mode.
  w.u32(c.min_run_ms); w.u32(c.max_run_ms); w.u32(c.min_restart_ms); w.u32(c.technical_restart_ms);
  w.u32(c.stable_ms); w.u32(c.sensor_max_age_ms); w.u32(c.ready_max_ms); w.u32(c.recovery_ms); w.u32(c.degraded_manual_max_ms);
  w.real(c.supply_min_c); w.real(c.target_delta_c); w.real(c.ready_return_min_c); w.real(c.ready_hysteresis_c); w.real(c.over_temperature_c);
  w.u32(c.automatic_enabled); w.u32(c.manual_allow_cold); w.u32(c.allow_single_sensor_manual); w.u32(c.allow_no_sensor_manual);
  w.u32(c.priming_max_ms);w.u32(c.predictive_enabled);w.u32(c.thermal_control);
  return w.finish();
}
bool decodeConfig(const uint8_t* data, size_t size, Config& config) {
  bool old=envelope(data,size,84,0x43495243);
  bool v2=envelope(data,size,88,0x43495243,2);
  bool v3=envelope(data,size,92,0x43495243,3);
  if (!old && !v2 && !v3 && !envelope(data,size,96,0x43495243,4)) return false;
  Reader r{data,8}; Config c;
  c.min_run_ms=r.u32(); c.max_run_ms=r.u32(); c.min_restart_ms=r.u32(); c.technical_restart_ms=r.u32();
  c.stable_ms=r.u32(); c.sensor_max_age_ms=r.u32(); c.ready_max_ms=r.u32(); c.recovery_ms=r.u32(); c.degraded_manual_max_ms=r.u32();
  c.supply_min_c=r.real(); c.target_delta_c=r.real(); c.ready_return_min_c=r.real(); c.ready_hysteresis_c=r.real(); c.over_temperature_c=r.real();
  uint32_t flags[4]; for (auto& flag:flags) { flag=r.u32(); if(flag>1) return false; }
  c.automatic_enabled=flags[0]; c.manual_allow_cold=flags[1]; c.allow_single_sensor_manual=flags[2]; c.allow_no_sensor_manual=flags[3];
  if(!old)c.priming_max_ms=r.u32();
  if(!old&&!v2){auto flag=r.u32();if(flag>1)return false;c.predictive_enabled=flag==1;}
  if(!old&&!v2&&!v3){auto flag=r.u32();if(flag>1)return false;c.thermal_control=flag==1;}
  if (!validConfig(c)) return false;
  config=c; return true;
}
StoredRecord encodeCounters(const Counters& c) {
  Writer w; w.u32(0x53544154); w.u32(3);
  w.u64(c.starts_total); w.u64(c.runtime_total_ms); w.u64(c.manual_starts); w.u64(c.external_starts);
  w.u64(c.successful_cycles); w.u64(c.timeout_cycles); w.u64(c.blocked_ready); w.u64(c.blocked_cooldown);
  for (auto time:c.warmup_ms) w.u32(time);
  w.u32(c.warmup_count); w.u32(c.warmup_cursor);w.u64(c.predictive_starts);
  w.u64(c.thermal_cycles); w.u64(c.thermal_proposals);
  return w.finish();
}
bool decodeCounters(const uint8_t* data, size_t size, Counters& counters) {
  bool old=envelope(data,size,164,0x53544154);
  bool v2=envelope(data,size,172,0x53544154,2);
  if (!old && !v2 && !envelope(data,size,188,0x53544154,3)) return false;
  Reader r{data,8}; Counters c;
  c.starts_total=r.u64(); c.runtime_total_ms=r.u64(); c.manual_starts=r.u64(); c.external_starts=r.u64();
  c.successful_cycles=r.u64(); c.timeout_cycles=r.u64(); c.blocked_ready=r.u64(); c.blocked_cooldown=r.u64();
  for (auto& time:c.warmup_ms) { time=r.u32(); if (time>kHardMaxRunMs) return false; }
  auto count=r.u32(),cursor=r.u32(); if(count>20 || cursor>=20) return false;
  c.warmup_count=uint8_t(count); c.warmup_cursor=uint8_t(cursor);
  if(!old)c.predictive_starts=r.u64();
  if(!old&&!v2){c.thermal_cycles=r.u64();c.thermal_proposals=r.u64();}
  counters=c; return true;
}
StoredRecord encodeRoles(const SensorRoles& roles) {
  Writer w; w.u32(0x53454e53); w.u32(1);
  for(auto byte:roles.supply) w.record.bytes[w.record.size++]=byte;
  for(auto byte:roles.returned) w.record.bytes[w.record.size++]=byte;
  return w.finish();
}
bool decodeRoles(const uint8_t* data,size_t size,SensorRoles& roles) {
  if(!envelope(data,size,28,0x53454e53)) return false;
  SensorRoles result;
  std::memcpy(result.supply.data(),data+8,8);
  std::memcpy(result.returned.data(),data+16,8);
  if(!validRoles(result)) return false;
  roles=result; return true;
}
StoredRecord encodeEnabled(bool enabled) {
  Writer w; w.u32(0x454e4142); w.u32(1); w.u32(enabled ? 1 : 0); return w.finish();
}
bool decodeEnabled(const uint8_t* data,size_t size,bool& enabled) {
  if(!envelope(data,size,16,0x454e4142)) return false;
  Reader r{data,8}; uint32_t flag=r.u32();
  if(flag>1) return false;
  enabled=flag==1; return true;
}
}
