#pragma once
#include "TemperatureService.h"
#include <array>
#include <cstddef>
#include <cstdint>

namespace circulation {
using Rom = std::array<uint8_t,8>;
uint8_t dallasCrc(const uint8_t* bytes,size_t size);
bool validRom(const Rom& rom);
bool parseRom(const char* text,Rom& rom);
void formatRom(const Rom& rom,char (&text)[17]);  // wire byte order, starts with family 28
struct SensorRoles { Rom supply{},returned{}; };
bool validRoles(const SensorRoles& roles);
bool decodeDs18b20(const std::array<uint8_t,9>& scratch,float& c);

class OneWireTransport {
 public:
  virtual ~OneWireTransport() = default;
  virtual bool reset() = 0;
  virtual void writeBit(bool value) = 0;
  virtual bool readBit() = 0;
  virtual bool idleHigh() = 0;
  virtual uint64_t clockMs(uint64_t fallback) const { return fallback; }
  void writeByte(uint8_t byte);
  uint8_t readByte();
  void select(const Rom& rom);
};
enum class BusState : uint8_t { Starting,NoDevices,StuckLow,Converting,Reading,Ready,ConversionFailed };
const char* name(BusState state);
struct SensorReading {
  Rom rom{};
  float c = 0;
  uint64_t measured_ms = 0;
  uint32_t conversion_id = 0;
  SensorError error = SensorError::Missing;
  bool externally_powered = false;
  uint8_t consecutive_85 = 0;
};
struct BusSnapshot {
  std::array<SensorReading,8> devices{};
  size_t count = 0;
  BusState state = BusState::Starting;
  uint32_t crc_errors = 0,search_errors = 0,conversion_errors = 0,cancelled_conversions = 0;
  bool device_limit = false;
  bool busy_seen = false,last_poll_ready = false;
  uint32_t status_polls = 0;
  const char* last_conversion_error = "NONE";
};
class SensorBus {
 public:
  explicit SensorBus(OneWireTransport& transport) : wire_(transport) {}
  void tick(uint64_t now);
  void cancel(uint64_t now);
  BusSnapshot snapshot(uint64_t now) const;
 private:
  OneWireTransport& wire_;
  BusSnapshot data_{};
  uint64_t next_scan_ = 0,next_cycle_ = 0,conversion_started_ = 0;
  uint32_t sequence_ = 0;
  bool converting_ = false,busy_observed_ = false;
  void scan();
  void conversionFailure();
};
}
