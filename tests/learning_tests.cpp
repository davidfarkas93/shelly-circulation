#include "SupplyLearning.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <vector>
using namespace circulation;
struct Simulation {
  SupplyLearning learner;
  uint64_t now=0;
  uint32_t seq=0;
  CalendarTime time{true,1795000000,200};
  void tick(float c,bool pump=false,bool valid=true,bool clock=true) {
    now+=2000;time.utc+=2;time.valid=clock;
    Temperatures t{{c,now,++seq,valid?SensorError::None:SensorError::Crc},{30,now,seq,SensorError::None}};
    learner.tick(now,t,pump,false,time);
  }
  void flat(unsigned seconds,float c=25,bool pump=false,bool valid=true,bool clock=true) {for(unsigned i=0;i<seconds/2;++i)tick(c,pump,valid,clock);}
  void rise(float start=25,bool clock=true) {for(unsigned i=0;i<45;++i)tick(start+float(i)*0.15f,false,true,clock);}
};
int main() {
  unsigned tests=0;
  {Simulation s;s.flat(360);s.rise();assert(s.learner.data().accepted==1);const auto& e=s.learner.data().events[0];assert(e.outcome==LearningOutcome::Learned && e.to_c-e.from_c>=3 && e.slope>=2 && e.pump_off_s>=300);++tests;}
  {Simulation s;s.flat(600);assert(!s.learner.data().count);s.flat(60,55,true);s.rise(55);assert(!s.learner.data().count);++tests;}
  {Simulation s;s.flat(360);s.tick(65);s.flat(120);assert(!s.learner.data().count);++tests;}
  {Simulation s;s.flat(360);for(int i=0;i<600;++i)s.tick(25+i*0.01f);assert(!s.learner.data().count);++tests;}
  {Simulation s;s.flat(360);s.rise();s.flat(60);s.rise();assert(s.learner.data().accepted==1 && s.learner.data().merged>=1);++tests;}
  {Simulation s;s.flat(360);s.rise();s.flat(1900);s.rise();assert(s.learner.data().accepted==2);assert(s.learner.data().slots[200].days==1);++tests;}
  {Simulation s;s.flat(360,25,false,true,false);s.rise(25,false);assert(s.learner.data().accepted==0 && s.learner.data().events[0].outcome==LearningOutcome::NoTime);++tests;}
  {Simulation s;auto c=s.learner.data().config;c.enabled=false;assert(s.learner.configure(c));s.flat(360);s.rise();assert(!s.learner.data().accepted && s.learner.data().events[0].outcome==LearningOutcome::Disabled);++tests;}
  {Simulation s;s.flat(360);s.flat(20,45,false,false);s.flat(120,45);assert(!s.learner.data().count);++tests;}
  {Simulation s;s.flat(360);s.now+=60000;s.tick(55);s.flat(120,55);assert(!s.learner.data().count);++tests;}
  {Simulation s;s.flat(360);s.rise();std::vector<uint8_t> bytes(SupplyLearning::kStorageSize);auto n=s.learner.encode(bytes.data(),bytes.size());assert(n>0 && n<2000);
    SupplyLearning reboot;assert(reboot.restore(bytes.data(),n));assert(reboot.data().accepted==1 && reboot.data().slots[200].events==1);assert(reboot.data().events[0].slope==s.learner.data().events[0].slope);
    reboot.tick(1,{},false,false,s.time);assert(reboot.settleRemaining(1)==300);
    bytes[100]^=1;assert(!reboot.restore(bytes.data(),n));assert(!reboot.restore(bytes.data(),n-1));assert(!reboot.encode(bytes.data(),1));++tests;}
  {Simulation s;s.flat(360);s.rise();auto slot=s.learner.data().slots[200];assert(std::fabs(SupplyLearning::weight(slot,int64_t(slot.last_day+28)*86400)-slot.weight/2)<0.001);++tests;}
  {Simulation s;auto c=s.learner.data().config;c.slope_c_min=NAN;assert(!s.learner.configure(c));c=s.learner.data().config;c.settle_s=0;assert(!s.learner.configure(c));++tests;}
  {Simulation s;s.flat(360);s.rise();auto config=s.learner.data().config;s.learner.reset();assert(s.learner.data().accepted==0 && s.learner.data().count==0 && s.learner.data().config.rise_c==config.rise_c);++tests;}
  // A repeated Budapest DST hour maps to the same slot; monotonic dedup rejects repeated samples.
  {setenv("TZ","CET-1CEST,M3.5.0,M10.5.0/3",1);tzset();time_t first=1792888200,second=first+3600;struct tm a{},b{};localtime_r(&first,&a);localtime_r(&second,&b);assert(a.tm_hour==b.tm_hour && a.tm_isdst!=b.tm_isdst);
    Simulation s;s.flat(360);s.rise();s.time.utc-=3600;s.flat(120);s.rise();assert(s.learner.data().accepted==1);++tests;}
  // Repeated cached conversions never become a rising trend.
  {SupplyLearning s;CalendarTime t{true,1795000000,10};Temperatures temp{{25,302000,1,SensorError::None},{}};s.tick(0,temp,false,false,t);s.tick(302000,temp,false,false,t);for(uint64_t n=304000;n<320000;n+=2000){temp.supply.c+=2;s.tick(n,temp,false,false,t);}assert(!s.data().count);++tests;}
  {Simulation s;s.flat(360);s.rise();std::vector<uint8_t> b(SupplyLearning::kStorageSize);auto n=s.learner.encode(b.data(),b.size());SupplyLearning reboot;assert(reboot.restore(b.data(),n));
    Simulation r;r.learner=reboot;r.time=s.time;r.flat(360);r.rise();assert(r.learner.data().accepted==1 && r.learner.data().merged==1);++tests;}
  {Simulation s;s.flat(360);for(uint16_t i=0;i<672;++i){s.time.week_slot=i;s.flat(1900);s.rise();}
    assert(s.learner.data().accepted==672 && s.learner.data().count==32);
    std::vector<uint8_t>b(SupplyLearning::kStorageSize);auto n=s.learner.encode(b.data(),b.size());assert(n>13000 && n<=b.size());
    SupplyLearning restored;assert(restored.restore(b.data(),n));for(const auto& slot:restored.data().slots)assert(slot.events==1);++tests;}
  std::printf("PASS: %u learning simulations\n",tests);
}
