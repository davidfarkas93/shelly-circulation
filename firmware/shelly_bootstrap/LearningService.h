#pragma once
#include "SupplyLearning.h"
#include "ComfortModel.h"
#include "ComfortReview.h"
#include "Runtime.h"
#include <Arduino.h>
#include <LittleFS.h>

class LearningService {
 public:
  void begin();
  void poll(circulation::Runtime& runtime);
  String json();
  bool configure(circulation::LearningConfig config);
  bool reset();
  bool configureReview(bool enabled);
  bool timeValid() const;
  circulation::LearningConfig config() const { return learner_.data().config; }
  int64_t lastProxyUtc()const{const auto& d=learner_.data();if(!d.count)return 0;const auto& e=d.events[(d.cursor+31)%32];return e.outcome==circulation::LearningOutcome::Learned||e.outcome==circulation::LearningOutcome::Merged?e.utc:0;}
  uint32_t learnedEvents()const{return learner_.data().accepted;}
  bool enabled() const { return learner_.data().config.enabled; }
 private:
  circulation::SupplyLearning learner_{};
  circulation::ComfortModel comfort_{};
  circulation::ComfortReview review_{};
  uint32_t review_saved_revision_=0,review_model_revision_=UINT32_MAX,event_cursor_=0;
  bool review_storage_ok_=true,review_fallback_=false;
  int32_t local_day_=0;
  bool saveReview();
  String reviewJson() const;
  uint32_t model_revision_=UINT32_MAX;int64_t model_day_=-1;
  bool predictive_enabled_=false,away_active_=false,away_fresh_=false,window_open_=false;
  void refreshModel(circulation::CalendarTime time);
  std::array<uint8_t,circulation::SupplyLearning::kStorageSize> buffer_{};
  uint32_t saved_revision_=0, writes_=0;
  uint64_t dirty_since_=0,last_write_=0,last_poll_=0;
  bool storage_ok_=false,write_ok_=true,fallback_=false;
  circulation::CalendarTime clock() const;
  bool save();
};
