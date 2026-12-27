#pragma once
#include "SupplyLearning.h"
#include <bitset>

namespace circulation {
// Read-only weekly projection, NOT an actuation policy. Interval semantics
// live outside the UI so a future scheduler need not duplicate them.
struct ComfortWindow { uint16_t start_slot = 0, slot_count = 0; };
class ComfortPreview {
 public:
  static constexpr uint16_t kSlots = 672;
  static constexpr uint16_t kLeadSlots = 1; // 15 minutes before the observed bin.
  explicit ComfortPreview(const LearningData& data) {
    for(uint16_t i=0;i<kSlots;++i) if(data.slots[i].events) {
      ++observed_;
      for(uint16_t lead=0;lead<=kLeadSlots;++lead) covered_.set((i+kSlots-lead)%kSlots);
    }
  }
  bool covers(uint16_t i) const { return i<kSlots && covered_[i]; }
  bool startsAt(uint16_t i) const {
    return i<kSlots && (covered_.all() ? i==0 : covers(i) && !covers((i+kSlots-1)%kSlots));
  }
  ComfortWindow windowAt(uint16_t i) const {
    ComfortWindow w{i,0};
    if(!startsAt(i))return w;
    while(w.slot_count<kSlots && covers((i+w.slot_count)%kSlots))++w.slot_count;
    return w;
  }
  uint16_t windowCount() const {
    uint16_t count=0;for(uint16_t i=0;i<kSlots;++i)if(startsAt(i))++count;return count;
  }
  uint16_t coveredSlots() const { return uint16_t(covered_.count()); }
  uint16_t observedSlots() const { return observed_; }
 private:
  std::bitset<kSlots> covered_{};
  uint16_t observed_ = 0;
};
}
