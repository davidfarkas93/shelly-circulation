#include "ComfortModel.h"
#include "AwayInput.h"
#include <iostream>
#include <stdexcept>
using namespace circulation;
#define CHECK(c) do{if(!(c))throw std::runtime_error(std::string(__func__)+":"+std::to_string(__LINE__)+" " #c);}while(false)
constexpr int64_t utc=1795608000,day=utc/86400;
void observation(LearningData& d,unsigned at,unsigned age=0,float weight=.35f,unsigned days=1){d.slots[at]={weight,uint32_t(day-age),uint16_t(days),uint16_t(days)};}
void pooling_respects_day_types_and_jitter(){
 LearningData d;ComfortModel m;observation(d,28,2);m.rebuild(d,utc);CHECK(m.windowCount()==0);
 observation(d,96+29,1);m.rebuild(d,utc);CHECK(m.windowCount()==5);
 for(unsigned weekday=0;weekday<5;++weekday){CHECK(m.covers(weekday*96+27));CHECK(m.covers(weekday*96+29));CHECK(!m.covers(weekday*96+30));}
 CHECK(!m.covers(5*96+28));CHECK(!m.covers(6*96+28));
 d={};observation(d,5*96+28,2);observation(d,6*96+30,1);m.rebuild(d,utc);CHECK(m.windowCount()==2);
 CHECK(m.covers(5*96+27)&&m.covers(6*96+30));CHECK(!m.covers(28));
}
void one_day_spam_is_not_two_days_and_stale_evidence_expires(){
 LearningData d;ComfortModel m;observation(d,28);observation(d,29);m.rebuild(d,utc);CHECK(m.windowCount()==0);
 d={};observation(d,28,43,100,20);observation(d,96+28,44,100,20);m.rebuild(d,utc);CHECK(m.windowCount()==0);
 d={};observation(d,28,0,.1);observation(d,96+28,1,.1);m.rebuild(d,utc);CHECK(m.windowCount()==0);
 d={};observation(d,28,0,1,3);m.rebuild(d,utc);CHECK(m.dailyOverride(28));CHECK(d.slots[28].events==3);CHECK(m.windowCount()==1);CHECK(!m.covers(96+28));
 m.rebuild(d,0);CHECK(m.windowCount()==0);
}
void exact_tolerance_week_wrap_and_readonly(){
 LearningData d;ComfortModel m;observation(d,0,1);observation(d,96,2);m.rebuild(d,utc);
 CHECK(m.startsAt(671));CHECK(m.windowAt(671).slot_count==2);
 d={};observation(d,28,1);observation(d,96+31,2);m.rebuild(d,utc);CHECK(m.windowCount()==0);
 d={};observation(d,28,1);observation(d,96+30,2);d.revision=9;m.rebuild(d,utc);
 CHECK(m.windowAt(27).slot_count==4);CHECK(d.revision==9&&d.accepted==0);
}
void away_ttl_replay_clock_and_reconnect(){
 AwayInput a;using R=AwayInput::Result;
 CHECK(a.receive(1,utc,1000,1000,false,utc)==R::NoTime);CHECK(!a.fresh(1000));
 CHECK(a.receive(1,utc+1,1000,1000,true,utc)==R::Invalid);
 CHECK(a.receive(1,utc-120,1000,1000,true,utc)==R::Stale);
 CHECK(a.receive(2,utc,1000,1000,true,utc)==R::Invalid);
 CHECK(a.receive(1,utc-30,1000,1000,true,utc)==R::Accepted);
 CHECK(a.context(1000).occupancy==Occupancy::Away);CHECK(a.context(90999).occupancy==Occupancy::Away);
 CHECK(a.context(91000).occupancy==Occupancy::Unknown);
 CHECK(a.receive(1,utc-30,2000,2000,true,utc)==R::Duplicate);
 CHECK(a.receive(0,utc,2000,2000,true,utc)==R::Accepted);CHECK(a.context(2000).occupancy==Occupancy::Home);
 a.invalidate();CHECK(!a.fresh(2000));CHECK(a.receive(1,utc,3000,3000,true,utc)==R::Duplicate);
 CHECK(a.receive(1,utc+1,3000,3000,true,utc+1)==R::Accepted);
 CHECK(!a.fresh(123000)); // no poll or UI read can extend validity
}
void away_never_trains_or_renews_old_evidence(){
 SupplyLearning learner;
 for(uint64_t now=0;now<600000;now+=1000){float temp=20+float(now%200000)/10000;
  Temperatures t{{temp,now,uint32_t(now/1000+1),SensorError::None},{20,now,uint32_t(now/1000+1),SensorError::None}};
  learner.tick(now,t,false,false,{true,utc+int64_t(now/1000),28},true);
 }
 CHECK(learner.data().accepted==0&&learner.data().revision==0);CHECK(std::string(learner.status())=="AWAY_NO_LEARNING");
}
int main(){try{away_never_trains_or_renews_old_evidence();pooling_respects_day_types_and_jitter();one_day_spam_is_not_two_days_and_stale_evidence_expires();exact_tolerance_week_wrap_and_readonly();away_ttl_replay_clock_and_reconnect();std::cout<<"PASS 5 adaptive scenarios: grouped evidence, expiry, midnight and external away\n";}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
