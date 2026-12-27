#pragma once
#include "EnergyService.h"
#include "LearningService.h"
#include "HaTelemetrySchema.h"
class HaTelemetry {
 public:
  void poll(EnergyService& energy,LearningService& learning,circulation::Runtime& runtime,const char* version);
  uint32_t publishedStates()const{return published_;}
 private:
  uint32_t generation_=UINT32_MAX,published_=0;
  size_t discovery_=0;
  uint64_t last_discovery_=0,last_state_=0,last_transition_=UINT64_MAX;
  bool online_sent_=false,final_state_needed_=false;
  String identity_;
  String discovery(size_t index,const char* version);
  String state(EnergyService& energy,LearningService& learning,const circulation::RuntimeStatus& status,const char* version);
};
