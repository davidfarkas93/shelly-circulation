#pragma once
#include "TemperatureService.h"
#include <array>
#include <cstddef>
#include <cstdint>

namespace circulation {
struct LearningConfig {
  bool enabled = true;
  float rise_c = 3, slope_c_min = 2;
  uint32_t settle_s = 300, merge_s = 1800;
};
bool validLearningConfig(const LearningConfig& c);
struct CalendarTime {
  bool valid = false;
  int64_t utc = 0;
  uint16_t week_slot = 0; // Monday 00:00 == 0, Europe/Budapest.
  int32_t local_day = 0;
};
struct LearnedSlot {
  float weight = 0;
  uint32_t last_day = 0;
  uint16_t events = 0, days = 0;
};
enum class LearningOutcome : uint8_t { Learned, Merged, NoTime, Disabled };
const char* name(LearningOutcome result);
struct LearningEvent {
  int64_t utc = 0;
  uint16_t slot = 0;
  LearningOutcome outcome = LearningOutcome::NoTime;
  float from_c = 0, to_c = 0, slope = 0, return_c = 0;
  uint32_t duration_ms = 0, pump_off_s = 0;
  bool return_valid = false;
};
struct LearningData {
  LearningConfig config{};
  std::array<LearnedSlot,672> slots{};
  std::array<LearningEvent,32> events{};
  uint32_t cursor = 0, count = 0, accepted = 0, merged = 0, revision = 0;
  int64_t last_accepted_utc = 0;
};
class SupplyLearning {
 public:
  void tick(uint64_t now, const Temperatures& temperatures, bool pump_on,
            bool maintenance, CalendarTime time, bool away = false, bool heating = false);
  bool configure(LearningConfig config);
  void reset();
  const LearningData& data() const { return data_; }
  bool restore(const uint8_t* bytes, size_t size);
  size_t encode(uint8_t* bytes, size_t capacity) const;
  const char* status() const { return status_; }
  float currentSlope() const { return slope_; }
  float currentRise() const { return rise_; }
  uint32_t settleRemaining(uint64_t now) const;
  static float weight(const LearnedSlot& slot, int64_t utc);
  static constexpr size_t kStorageSize = 16384;
 private:
  struct Point { uint64_t ms = 0; float c = 0; };
  LearningData data_{};
  std::array<Point,64> points_{};
  uint32_t point_cursor_ = 0, point_count_ = 0, last_conversion_ = 0;
  std::array<float,3> filter_{};
  uint32_t filter_count_ = 0;
  uint64_t off_since_ = 0, last_now_ = 0, last_sample_ = 0, candidate_since_ = 0, last_event_ms_ = 0;
  int64_t last_wall_ = 0;
  bool initialized_ = false, was_on_ = false, candidate_ = false, have_event_ = false;
  float slope_ = 0, rise_ = 0;
  const char* status_ = "BOOT_SETTLING";
  void clearWindow();
  void event(uint64_t now, const Point& base, float current, const Temperatures& t, CalendarTime time);
};
}
