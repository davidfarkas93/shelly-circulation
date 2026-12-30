#pragma once
#include <cstdint>
#include <array>
#include <cmath>

namespace circulation {
// One bounded history per active controller. Keep the latest conversion in
// each second, so repeated control ticks cannot manufacture a plateau.
class ThermalLimit {
 public:
  void begin(float initial) {
    initial_ = initial;
    history_[0] = {0, initial};
    count_ = cursor_ = 1;
    stable_since_ = last_ms_ = 0;
  }

  bool update(uint32_t measured, float supply, float returned,
              bool tank_hot, bool normal_target, float& trend) {
    const bool eligible = tank_hot && !normal_target && supply >= 38 && returned >= 35 &&
                          supply >= returned && supply - returned <= 5 && returned - initial_ >= 2;
    if (!eligible) stable_since_ = 0;
    if (measured <= last_ms_) return false;
    if (measured - last_ms_ > 30000) {
      count_ = cursor_ = stable_since_ = 0;
    }
    last_ms_ = measured;
    trend = NAN;
    const auto previous = (cursor_ + history_.size() - 1) % history_.size();
    const bool rising = count_ && returned > history_[previous].c;
    // Interpolate across conversions bracketing the exact one-minute mark.
    Sample newer{measured, returned};
    for (unsigned i = 0; i < count_; ++i) {
      const auto& sample = history_[(cursor_ + history_.size() - 1 - i) % history_.size()];
      const auto age = measured - sample.ms;
      if (age >= 60000) {
        const float fraction = float(age - 60000) / (newer.ms - sample.ms);
        trend = returned - (sample.c + fraction * (newer.c - sample.c));
        break;
      }
      newer = sample;
    }
    if (count_ && history_[previous].ms / 1000 == measured / 1000) {
      history_[previous] = {measured, returned};
    } else {
      history_[cursor_] = {measured, returned};
      cursor_ = (cursor_ + 1) % history_.size();
      if (count_ < history_.size()) ++count_;
    }
    if (!eligible || !std::isfinite(trend) || std::fabs(trend) > 0.5f || (returned > 37.5f && (trend > 0 || rising))) {
      stable_since_ = 0;
      return false;
    }
    if (!stable_since_) stable_since_ = measured;
    return measured >= 480000 && measured - stable_since_ >= 30000;
  }
 private:
  struct Sample { uint32_t ms; float c; };
  std::array<Sample, 62> history_{};
  uint32_t cursor_ = 0, count_ = 0, stable_since_ = 0, last_ms_ = 0;
  float initial_ = 0;
};
}
