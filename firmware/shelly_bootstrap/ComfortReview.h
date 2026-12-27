#pragma once
#include "SupplyLearning.h"
#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstring>

namespace circulation {
// Local civil days since 1970-01-01, independent of DST/UTC midnight.
inline int32_t civilDay(int y,unsigned m,unsigned d){y-=m<=2;int era=(y>=0?y:y-399)/400;unsigned yo=unsigned(y-era*400),mp=m>2?m-3:m+9;return era*146097+int(yo*365+yo/4-yo/100+(153*mp+2)/5+d-1)-719468;}
enum class ReviewOutcome:uint8_t { Confirmed, Missed, Inconclusive, Excluded };
inline const char* name(ReviewOutcome o){switch(o){case ReviewOutcome::Confirmed:return "PROXY_CONFIRMED";case ReviewOutcome::Missed:return "OBSERVABLE_NO_PROXY";case ReviewOutcome::Inconclusive:return "INSUFFICIENT_EXPOSURE";case ReviewOutcome::Excluded:return "EXCLUDED";}return "UNKNOWN";}
struct ReviewRecord { int32_t day=0;uint16_t slot=0,exposure_s=0;ReviewOutcome outcome=ReviewOutcome::Inconclusive; };
struct ReviewData {
 bool enabled=true;
 int32_t not_before_day=0;
 std::array<uint8_t,192> misses{};
 std::array<uint16_t,192> confirmations{},negative_checks{};
 std::array<int32_t,192> last_day{},positive_day{};
 std::array<ReviewRecord,16> records{};
 uint32_t cursor=0,count=0,revision=0;
};
struct ReviewInput {
 uint64_t now=0;int64_t utc=0;int32_t local_day=0;uint16_t slot=0;
 bool time_valid=false,enabled=false,home=false,heating_clear=false,hot_tank=false;
 bool pump=false,automatic_cycle=false,maintenance=false,healthy=false;
 uint32_t settle_remaining_s=0;
 float supply=0,returned=0,tank=0;
 bool use_proxy=false;
};
class ComfortReview {
 public:
 static constexpr float kTargetC=34;
 static constexpr uint32_t kMinimumExposureMs=300000;
 static constexpr size_t kStorageSize=4096;
 static unsigned groupIndex(uint16_t slot){return (slot/96>=5?96:0)+slot%96;}
 static bool selectedDay(int32_t day){unsigned d=unsigned((day+3)%7);int32_t week=(day-int32_t(d)+3)/7;return d<5?d==unsigned(week%5):d==5+unsigned(week%2);}
 static float multiplier(uint8_t misses){return std::pow(.85f,float(misses>2?misses-2:0));}
 const ReviewData& data()const{return data_;}
 bool active()const{return active_;}
 bool reviewDay()const{return selected_;}
 // A review day lowers the target for the whole comfort window. It is not a
 // one-shot pump trial: normal cooldown and temperature guards regulate any
 // further cycles while the window remains active.
 bool canStart()const{return active_;}
 uint32_t exposureSeconds()const{return current_q_<96?exposure_[current_q_]/1000:0;}
 int32_t nextDay(int32_t from,bool weekend)const{for(int32_t day=std::max(from,data_.not_before_day);day<from+22;++day)if(((day+3)%7>=5)==weekend&&selectedDay(day))return day;return 0;}
 const char* status()const{return status_;}
 bool configure(bool enabled){if(data_.enabled!=enabled){data_.enabled=enabled;active_=selected_=false;if(current_q_<96){excluded_.set(current_q_);exposure_[current_q_]=0;}++data_.revision;}return true;}
 void reset(){bool enabled=data_.enabled;uint32_t revision=data_.revision+1;data_=ReviewData{};data_.enabled=enabled;data_.revision=revision;day_=0;active_=selected_=false;}
 void tick(const ReviewInput& in,const std::bitset<96>& covered,const std::bitset<96>& sources){
  if(!in.time_valid||in.local_day<=0||in.slot>=672){active_=false;status_="TIME_INVALID";previous_valid_=false;return;}
  if(!data_.not_before_day){data_.not_before_day=in.local_day+1;++data_.revision;}
  unsigned q=in.slot%96;
  bool continuous=previous_valid_&&in.now>=last_now_&&in.now-last_now_<=2000&&in.utc>=last_utc_&&in.utc-last_utc_<=3;
  if(in.local_day!=day_){
   if(day_&&in.local_day>day_&&continuous)finish(current_q_);
   day_=in.local_day;current_q_=q;plan_=covered;sources_=sources;exposure_.fill(0);positive_.reset();excluded_.reset();
   selected_=data_.enabled&&day_>=data_.not_before_day&&selectedDay(day_);
  }else if(q!=current_q_){if(q>current_q_&&continuous)finish(current_q_);current_q_=q;}
  window_start_=q;while(window_start_>0&&plan_[window_start_-1])--window_start_;
  selected_=data_.enabled&&day_>=data_.not_before_day&&selectedDay(day_);
  bool base=selected_&&in.enabled&&in.home&&in.heating_clear&&in.hot_tank&&in.healthy&&!in.maintenance;
  active_=base&&plan_[q];
  // Pump-running time is excluded from observation, but does not consume the
  // rest of the comfort window. The controller may cycle again at the reduced
  // target after its normal restart guard permits it.
  if(selected_&&sources_[q]&&(!base||!continuous))excluded_.set(q);
  if(active_&&!in.pump&&!in.settle_remaining_s&&continuous&&in.supply<=34&&in.tank-in.supply>=6){
   exposure_[q]=uint32_t(std::min(uint64_t(900000),uint64_t(exposure_[q])+in.now-last_now_));
  }
  // A genuine new proxy can restore a removed window too, on any day.
  // Otherwise a heavily discounted window could never recover because it is no longer tested.
  if(in.use_proxy&&in.enabled&&in.home&&in.heating_clear&&in.hot_tank&&in.healthy&&!in.pump&&!in.maintenance&&!in.settle_remaining_s){
   for(int at=std::max(0,int(q)-2);at<=std::min(95,int(q)+2);++at){unsigned index=unsigned((day_+3)%7>=5?96:0)+unsigned(at);
    if(data_.misses[index]){confirm(unsigned(at));if(!selected_||!sources_[unsigned(at)])record(unsigned(at),ReviewOutcome::Confirmed);}
   }
  }
  if(active_&&in.use_proxy&&!in.pump&&!in.settle_remaining_s){
   // A rise may land in an adjacent quarter. Attribute within the same planned window.
   for(int at=std::max(0,int(q)-2);at<=std::min(95,int(q)+2);++at)if(sources_[unsigned(at)]&&plan_[unsigned(at)]&&sameWindow(q,unsigned(at))){
    positive_.set(unsigned(at));confirm(unsigned(at));
   }
  }
  status_=!data_.enabled?"DISABLED":!selected_?"NORMAL_DAY":!in.enabled?"AUTOMATION_DISABLED":!in.home?"PRESENCE_UNCONFIRMED":!in.heating_clear?"HEATING_OR_UNKNOWN":!in.hot_tank?"TANK_UNAVAILABLE":!in.healthy?"SENSOR_OR_CONTROLLER_FAULT":!plan_[q]?"OUTSIDE_WINDOW":in.pump?"REDUCED_CYCLE":in.settle_remaining_s?"SETTLING":in.supply>34?"PIPE_TOO_WARM":"OBSERVING";
  last_now_=in.now;last_utc_=in.utc;previous_valid_=true;
 }
 size_t encode(uint8_t* out,size_t cap)const{
  constexpr size_t n=8+1+4+192*(1+2+2+4+4)+8+16*9+4;
  if(cap<n)return 0;size_t p=0;auto put=[&](uint32_t v,unsigned bytes){for(unsigned j=0;j<bytes;++j)out[p++]=uint8_t(v>>(8*j));};
  put(0x43525631,4);put(1,4);put(data_.enabled,1);put(uint32_t(data_.not_before_day),4);
  for(unsigned i=0;i<192;++i){put(data_.misses[i],1);put(data_.confirmations[i],2);put(data_.negative_checks[i],2);put(uint32_t(data_.last_day[i]),4);put(uint32_t(data_.positive_day[i]),4);}
  put(data_.cursor,4);put(data_.count,4);
  for(const auto& r:data_.records){put(uint32_t(r.day),4);put(r.slot,2);put(r.exposure_s,2);put(unsigned(r.outcome),1);}
  auto crc=checksum(out,p);put(crc,4);return p;
 }
 bool restore(const uint8_t* in,size_t n){
  constexpr size_t size=8+1+4+192*13+8+16*9+4;if(n!=size)return false;
  size_t p=0;auto get=[&](unsigned bytes){uint32_t v=0;for(unsigned j=0;j<bytes;++j)v|=uint32_t(in[p++])<<(8*j);return v;};
  p=n-4;if(get(4)!=checksum(in,n-4))return false;p=0;if(get(4)!=0x43525631||get(4)!=1)return false;
  auto enabled=get(1);if(enabled>1)return false;data_.enabled=enabled;data_.not_before_day=int32_t(get(4));if(data_.not_before_day<0||data_.not_before_day>50000)return failRestore();
  for(unsigned i=0;i<192;++i){data_.misses[i]=uint8_t(get(1));data_.confirmations[i]=uint16_t(get(2));data_.negative_checks[i]=uint16_t(get(2));data_.last_day[i]=int32_t(get(4));data_.positive_day[i]=int32_t(get(4));if(data_.misses[i]>20||data_.last_day[i]<0||data_.last_day[i]>50000||data_.positive_day[i]<0||data_.positive_day[i]>50000)return failRestore();}
  data_.cursor=get(4);data_.count=get(4);if(data_.cursor>=16||data_.count>16)return failRestore();
  for(auto& r:data_.records){r.day=int32_t(get(4));r.slot=uint16_t(get(2));r.exposure_s=uint16_t(get(2));r.outcome=ReviewOutcome(get(1));if(r.day<0||r.day>50000||r.slot>=672||r.exposure_s>900||unsigned(r.outcome)>3)return failRestore();}
  return true;
 }
 private:
 ReviewData data_{};
 std::bitset<96> plan_{},sources_{},positive_{},excluded_{};
 std::array<uint32_t,96> exposure_{};
 int32_t day_=0;unsigned current_q_=96,window_start_=0;
 uint64_t last_now_=0;int64_t last_utc_=0;bool previous_valid_=false,selected_=false,active_=false;
 const char* status_="WAITING_FOR_TIME";
 bool sameWindow(unsigned a,unsigned b)const{for(unsigned q=std::min(a,b);q<=std::max(a,b);++q)if(!plan_[q])return false;return true;}
 bool failRestore(){data_=ReviewData{};return false;}
 void confirm(unsigned q){unsigned i=unsigned((day_+3)%7>=5?96:0)+q;if(data_.positive_day[i]>=day_)return;
  data_.positive_day[i]=day_;data_.misses[i]=0;if(data_.confirmations[i]<UINT16_MAX)++data_.confirmations[i];++data_.revision;}
 void finish(unsigned q){
  if(!selected_||q>=96||!sources_[q])return;
  unsigned i=unsigned((day_+3)%7>=5?96:0)+q;if(data_.last_day[i]>=day_)return;
  auto outcome=positive_[q]?ReviewOutcome::Confirmed:excluded_[q]?ReviewOutcome::Excluded:exposure_[q]>=kMinimumExposureMs?ReviewOutcome::Missed:ReviewOutcome::Inconclusive;
  if(outcome==ReviewOutcome::Missed){data_.misses[i]=std::min(uint8_t(20),uint8_t(data_.misses[i]+1));if(data_.negative_checks[i]<UINT16_MAX)++data_.negative_checks[i];}
  data_.last_day[i]=day_;record(q,outcome);
 }
 void record(unsigned q,ReviewOutcome outcome){
  data_.records[data_.cursor]={day_,uint16_t(((day_+3)%7)*96+q),uint16_t(exposure_[q]/1000),outcome};data_.cursor=(data_.cursor+1)%16;data_.count=std::min(data_.count+1,uint32_t(16));++data_.revision;
 }
 static uint32_t checksum(const uint8_t* p,size_t n){uint32_t c=~0u;while(n--){c^=*p++;for(unsigned i=0;i<8;++i)c=(c>>1)^(0xedb88320u&uint32_t(0-(c&1)));}return ~c;}
};
}
