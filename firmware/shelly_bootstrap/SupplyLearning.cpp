#include "SupplyLearning.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace circulation {
bool validLearningConfig(const LearningConfig& c) {
  return std::isfinite(c.rise_c) && c.rise_c>=1 && c.rise_c<=15 &&
    std::isfinite(c.slope_c_min) && c.slope_c_min>=0.5f && c.slope_c_min<=20 &&
    c.settle_s>=60 && c.settle_s<=1800 && c.merge_s>=1200 && c.merge_s<=7200;
}
const char* name(LearningOutcome o) {
  switch(o) { case LearningOutcome::Learned:return "PROXY_LEARNED"; case LearningOutcome::Merged:return "MERGED";
    case LearningOutcome::NoTime:return "TIME_INVALID"; case LearningOutcome::Disabled:return "LEARNING_DISABLED"; }
  return "UNKNOWN";
}
void SupplyLearning::clearWindow() { point_count_=point_cursor_=filter_count_=0; candidate_=false; slope_=rise_=0; }
bool SupplyLearning::configure(LearningConfig c) {
  if(!validLearningConfig(c)) return false;
  data_.config=c; ++data_.revision; clearWindow(); return true;
}
void SupplyLearning::reset() {
  auto config=data_.config; auto revision=data_.revision+1;
  data_=LearningData{}; data_.config=config; data_.revision=revision;
  clearWindow(); have_event_=false;
}
float SupplyLearning::weight(const LearnedSlot& s,int64_t utc) {
  if(!s.last_day || utc<0) return 0;
  auto day=uint32_t(utc/86400);
  return s.weight*std::exp2(-float(day>s.last_day ? day-s.last_day : 0)/28.0f);
}
uint32_t SupplyLearning::settleRemaining(uint64_t now) const {
  if(!initialized_ || now<off_since_) return data_.config.settle_s;
  uint64_t elapsed=(now-off_since_)/1000;
  return elapsed>=data_.config.settle_s ? 0 : data_.config.settle_s-uint32_t(elapsed);
}
void SupplyLearning::event(uint64_t now,const Point& base,float c,const Temperatures& t,CalendarTime time) {
  LearningOutcome outcome=LearningOutcome::Learned;
  if(!data_.config.enabled) outcome=LearningOutcome::Disabled;
  else if(!time.valid || time.week_slot>=672) outcome=LearningOutcome::NoTime;
  else if((have_event_ && now>=last_event_ms_ && now-last_event_ms_<uint64_t(data_.config.merge_s)*1000) ||
          (data_.last_accepted_utc && time.utc-data_.last_accepted_utc<int64_t(data_.config.merge_s))) outcome=LearningOutcome::Merged;
  const uint32_t duration=uint32_t(now-base.ms);
  auto& e=data_.events[data_.cursor];
  e={time.valid ? time.utc : 0,time.valid ? time.week_slot : uint16_t(0),outcome,base.c,c,
     (c-base.c)*60000.0f/float(duration),t.returned.valid(now,30000) ? t.returned.c : 0,
     duration,uint32_t((now-off_since_)/1000),t.returned.valid(now,30000)};
  data_.cursor=(data_.cursor+1)%data_.events.size();
  data_.count=std::min(data_.count+1,uint32_t(data_.events.size()));
  if(outcome==LearningOutcome::Learned) {
    auto& slot=data_.slots[time.week_slot];
    const auto day=uint32_t(time.utc/86400);
    slot.weight=std::min(100.0f,weight(slot,time.utc)+0.35f); // weak proxy, not confirmed water consumption
    if(slot.last_day!=day && slot.days<UINT16_MAX) ++slot.days;
    if(slot.events<UINT16_MAX) ++slot.events;
    slot.last_day=day;
    ++data_.accepted; data_.last_accepted_utc=time.utc;
    last_event_ms_=now; have_event_=true;
  } else if(outcome==LearningOutcome::Merged) ++data_.merged;
  ++data_.revision;
  clearWindow();
}
void SupplyLearning::tick(uint64_t now,const Temperatures& t,bool pump,bool maintenance,CalendarTime time,bool away,bool heating) {
  if(!initialized_ || now<last_now_) {
    initialized_=true; off_since_=now; clearWindow(); last_sample_=0; last_conversion_=0;
  }
  last_now_=now;
  if(pump || maintenance) { off_since_=now; was_on_=true; clearWindow(); status_=pump ? "PUMP_RUNNING" : "MAINTENANCE"; return; }
  if(heating) { off_since_=now;clearWindow();status_="DHW_HEATING";return; }
  if(away) { off_since_=now;clearWindow();status_="AWAY_NO_LEARNING";return; }
  if(was_on_) { off_since_=now; was_on_=false; clearWindow(); }
  if(settleRemaining(now)) { clearWindow(); status_="POST_PUMP_OR_BOOT_SETTLING"; return; }
  if(!t.supply.valid(now,30000)) { clearWindow(); status_="SUPPLY_INVALID"; return; }
  if(time.valid && last_wall_ && (time.utc<last_wall_ || time.utc-last_wall_>10)) {
    clearWindow(); last_sample_=0; status_="CLOCK_CHANGED";
  }
  last_wall_=time.valid ? time.utc : 0;
  if(t.supply.conversion_id==last_conversion_) return;
  last_conversion_=t.supply.conversion_id;
  if(last_sample_ && (t.supply.measured_ms<=last_sample_ || t.supply.measured_ms-last_sample_>10000)) clearWindow();
  last_sample_=t.supply.measured_ms;
  filter_[filter_count_%3]=t.supply.c; ++filter_count_;
  if(filter_count_<3) { status_="COLLECTING_BASELINE"; return; }
  auto sorted=filter_; std::sort(sorted.begin(),sorted.end()); const float current=sorted[1];
  Point base{}; bool found=false;
  for(uint32_t i=0;i<point_count_;++i) {
    const auto& p=points_[i];
    if(now>=p.ms && now-p.ms>=15000 && now-p.ms<=120000 && (!found || p.c<base.c)) { base=p; found=true; }
  }
  points_[point_cursor_]={t.supply.measured_ms,current};
  point_cursor_=(point_cursor_+1)%points_.size(); point_count_=std::min(point_count_+1,uint32_t(points_.size()));
  rise_=found ? current-base.c : 0;
  slope_=found ? rise_*60000.0f/float(now-base.ms) : 0;
  if(found && rise_>=data_.config.rise_c && slope_>=data_.config.slope_c_min) {
    if(!candidate_) { candidate_=true; candidate_since_=now; }
    status_="RISE_CONFIRMING";
    if(now-candidate_since_>=10000) { event(now,base,current,t,time); status_="RISE_RECORDED"; }
  } else { candidate_=false; status_=data_.config.enabled ? "OBSERVING" : "LEARNING_DISABLED"; }
}
// Portable versioned wire format: explicit little endian integers + IEEE754 floats + CRC32.
namespace {
uint32_t crc(const uint8_t* p,size_t n) { uint32_t c=~0u; for(size_t i=0;i<n;++i) { c^=p[i]; for(int j=0;j<8;++j)c=(c>>1)^(0xedb88320u & (0u-(c&1))); } return ~c; }
struct Codec {
  uint8_t* out=nullptr; const uint8_t* in=nullptr; size_t pos=0;
  uint32_t u32(uint32_t v=0) { if(out) for(unsigned i=0;i<4;++i)out[pos+i]=uint8_t(v>>(8*i));
    else { v=0; for(unsigned i=0;i<4;++i)v|=uint32_t(in[pos+i])<<(8*i); } pos+=4; return v; }
  uint64_t u64(uint64_t v=0) { auto lo=u32(uint32_t(v)); auto hi=u32(uint32_t(v>>32)); return uint64_t(lo)|(uint64_t(hi)<<32); }
  float f32(float v=0) { uint32_t bits=0; if(out)std::memcpy(&bits,&v,4); bits=u32(bits); std::memcpy(&v,&bits,4); return v; }
};
constexpr size_t kBaseBytes=8+20+24+4+32*44+4; // header + sparse slot count + events + CRC
}
size_t SupplyLearning::encode(uint8_t* bytes,size_t cap) const {
  uint32_t active=0; for(const auto& s:data_.slots) if(s.events)++active;
  if(cap<kBaseBytes+active*20) return 0;
  Codec c{bytes,nullptr,0}; c.u32(0x4c524e31);c.u32(1);
  c.u32(data_.config.enabled); c.f32(data_.config.rise_c);c.f32(data_.config.slope_c_min);c.u32(data_.config.settle_s);c.u32(data_.config.merge_s);
  c.u32(data_.cursor);c.u32(data_.count);c.u32(data_.accepted);c.u32(data_.merged);c.u64(uint64_t(data_.last_accepted_utc));
  c.u32(active);
  for(size_t i=0;i<data_.slots.size();++i) { const auto& s=data_.slots[i]; if(!s.events)continue; c.u32(uint32_t(i));c.f32(s.weight);c.u32(s.last_day);c.u32(s.events);c.u32(s.days); }
  for(const auto& e:data_.events) { c.u64(uint64_t(e.utc));c.u32(e.slot);c.u32(uint32_t(e.outcome));c.f32(e.from_c);c.f32(e.to_c);c.f32(e.slope);c.f32(e.return_c);c.u32(e.duration_ms);c.u32(e.pump_off_s);c.u32(e.return_valid); }
  c.u32(crc(bytes,c.pos)); return c.pos;
}
bool SupplyLearning::restore(const uint8_t* bytes,size_t size) {
  if(size<kBaseBytes || size>kStorageSize || (size-kBaseBytes)%20) return false;
  Codec tail{nullptr,bytes,size-4}; if(tail.u32()!=crc(bytes,size-4)) return false;
  Codec c{nullptr,bytes,0}; if(c.u32()!=0x4c524e31 || c.u32()!=1) return false;
  // Decode only after CRC/size validation. A rejected semantic record resets to safe defaults.
  auto fail=[this](){data_=LearningData{}; return false;};
  uint32_t enabled=c.u32(); data_.config.enabled=enabled==1;
  data_.config.rise_c=c.f32();data_.config.slope_c_min=c.f32();data_.config.settle_s=c.u32();data_.config.merge_s=c.u32();
  if(enabled>1 || !validLearningConfig(data_.config))return fail();
  data_.cursor=c.u32();data_.count=c.u32();data_.accepted=c.u32();data_.merged=c.u32();data_.last_accepted_utc=int64_t(c.u64());
  if(data_.cursor>=32 || data_.count>32 || data_.last_accepted_utc<0)return fail();
  auto active=c.u32(); if(active>672 || size!=kBaseBytes+active*20)return fail();
  data_.slots={};
  for(uint32_t i=0;i<active;++i) { auto index=c.u32(); if(index>=672 || data_.slots[index].events)return fail();
    auto& s=data_.slots[index]; s.weight=c.f32();s.last_day=c.u32();uint32_t events=c.u32(),days=c.u32();
    if(!std::isfinite(s.weight)||s.weight<0||s.weight>100||events>65535||days>events)return fail();
    s.events=uint16_t(events);s.days=uint16_t(days); }
  for(auto& e:data_.events) { e.utc=int64_t(c.u64());auto slot=c.u32(),outcome=c.u32();
    e.slot=uint16_t(slot);e.outcome=LearningOutcome(outcome);e.from_c=c.f32();e.to_c=c.f32();e.slope=c.f32();e.return_c=c.f32();
    e.duration_ms=c.u32();e.pump_off_s=c.u32();auto valid=c.u32();e.return_valid=valid==1;
    if(slot>=672||outcome>3||valid>1||e.utc<0||!std::isfinite(e.from_c)||!std::isfinite(e.to_c)||!std::isfinite(e.slope)||!std::isfinite(e.return_c))return fail(); }
  data_.revision=0;clearWindow();return true;
}
}
