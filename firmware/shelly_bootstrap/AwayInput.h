#pragma once
#include "ControllerCore.h"
#include <algorithm>
namespace circulation {
class AwayInput {
 public:
  static constexpr uint32_t kTtlS=120;
  enum class Result { Accepted, NoTime, Invalid, Stale, Duplicate };
  Result receive(double value,int64_t timestamp,uint64_t received_ms,uint64_t now,bool time_valid,int64_t utc){
    if(!time_valid)return Result::NoTime;
    if((value!=0&&value!=1)||timestamp<1735689600||timestamp>utc||received_ms>now)return Result::Invalid;
    if(utc-timestamp>=kTtlS||now-received_ms>=uint64_t(kTtlS)*1000)return Result::Stale;
    if(timestamp<=last_timestamp_)return Result::Duplicate;
    last_timestamp_=timestamp;observed_ms_=received_ms;away_=value==1;
    expires_ms_=std::min(received_ms+uint64_t(kTtlS)*1000,now+uint64_t(kTtlS-(utc-timestamp))*1000);return Result::Accepted;
  }
  void invalidate(){expires_ms_=0;}
  bool fresh(uint64_t now)const{return now>=observed_ms_&&now<expires_ms_;}
  Context context(uint64_t now)const{return fresh(now)?Context{away_?Occupancy::Away:Occupancy::Home,Mode::Normal,false,expires_ms_}:Context{};}
  int64_t timestamp()const{return last_timestamp_;}
 private:
  bool away_=false;int64_t last_timestamp_=0;uint64_t observed_ms_=0,expires_ms_=0;
};
}
