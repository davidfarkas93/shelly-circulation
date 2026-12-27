#include "ComfortReview.h"
#include "ComfortModel.h"
#include <iostream>
#include <stdexcept>
using namespace circulation;
#define CHECK(x) do{if(!(x))throw std::runtime_error(std::string(__func__)+":"+std::to_string(__LINE__)+" " #x);}while(false)
int32_t nextSelected(int32_t day,bool weekend=false){while(!ComfortReview::selectedDay(day)||(((day+3)%7>=5)!=weekend))++day;return day;}
struct Rig {
 ComfortReview review;ReviewInput in;std::bitset<96> covered,sources;
 Rig(){covered.set(27);covered.set(28);sources.set(28);in.time_valid=in.enabled=in.home=in.heating_clear=in.hot_tank=in.healthy=true;in.supply=in.returned=30;in.tank=53;}
 void at(int32_t day,unsigned q,unsigned seconds=0){in.local_day=day;in.slot=uint16_t(((day+3)%7)*96+q);in.utc=int64_t(day)*86400+q*900+seconds;in.now=uint64_t(in.utc)*1000;review.tick(in,covered,sources);}
 void initialize(int32_t day){at(day-1,27);}
 void full(int32_t day,bool proxy=false){for(unsigned q=27;q<=28;++q)for(unsigned second=0;second<900;++second){in.use_proxy=proxy&&q==28&&second==500;at(day,q,second);}in.use_proxy=false;at(day,29);}
};
void weekday_weekend_rotation_and_civil_dates(){
 CHECK(civilDay(1970,1,1)==0);CHECK(civilDay(2026,11,26)==20783);
 for(int32_t monday=20780;monday<20780+70;monday+=7){unsigned weekday=0,weekend=0;for(unsigned d=0;d<7;++d)if(ComfortReview::selectedDay(monday+d)){if(d<5)++weekday;else ++weekend;}CHECK(weekday==1&&weekend==1);}
 for(int32_t monday=20780;monday<20780+28;monday+=7){int a=-1,b=-1;for(int d=0;d<5;++d){if(ComfortReview::selectedDay(monday+d))a=d;if(ComfortReview::selectedDay(monday+7+d))b=d;}CHECK(a!=b);}
 CHECK(civilDay(2026,3,30)-civilDay(2026,3,29)==1);CHECK(civilDay(2026,10,26)-civilDay(2026,10,25)==1);
}
void deploy_day_is_never_a_partial_negative_test(){
 Rig r;auto day=nextSelected(20783);r.at(day,28);CHECK(!r.review.reviewDay());CHECK(r.review.data().not_before_day==day+1);
 r.at(day,29);CHECK(r.review.data().count==0);
}
void misses_decay_slowly_and_confirmed_proxy_restores(){
 Rig r;auto day=nextSelected(20784);r.initialize(day);
 for(unsigned i=1;i<=6;++i){r.full(day);CHECK(r.review.data().misses[28]==i);CHECK(r.review.data().negative_checks[28]==i);CHECK(r.review.data().records[(r.review.data().cursor+15)%16].outcome==ReviewOutcome::Missed);if(i<=2)CHECK(ComfortReview::multiplier(uint8_t(i))==1);day=nextSelected(day+1);}
 LearningData d;uint32_t utcday=uint32_t(day);d.slots[28]={.35f,utcday,1,1};d.slots[124]={.35f,utcday-1,1,1};ComfortModel m;
 m.rebuild(d,int64_t(day)*86400);CHECK(m.windowCount()>0);m.rebuild(d,int64_t(day)*86400,&r.review.data().misses);CHECK(m.windowCount()==0);
 // Even after a window disappears, a normal-day natural use restores its discount.
 day=day+1;while(ComfortReview::selectedDay(day)||((day+3)%7>=5))++day;
 r.at(day,28);r.in.use_proxy=true;r.at(day,28,1);r.in.use_proxy=false;
 CHECK(r.review.data().misses[28]==0);CHECK(r.review.data().confirmations[28]==1);
 day=nextSelected(day+1);
 r.full(day,true);CHECK(r.review.data().misses[28]==0);CHECK(r.review.data().confirmations[28]==2);CHECK(r.review.data().positive_day[28]==day);
 m.rebuild(d,int64_t(day)*86400,&r.review.data().misses);CHECK(m.windowCount()>0);
}
void absence_warm_pipe_heating_failure_and_partial_data_never_weaken(){
 auto day=nextSelected(20784);
 for(unsigned mode=0;mode<8;++mode){Rig r;r.initialize(day);
  if(mode==0)r.in.home=false;if(mode==1)r.in.heating_clear=false;if(mode==2)r.in.healthy=false;if(mode==3)r.in.supply=40;if(mode==4)r.in.hot_tank=false;if(mode==5)r.in.settle_remaining_s=300;if(mode==6)r.in.maintenance=true;if(mode==7)r.in.enabled=false;
  r.full(day);CHECK(r.review.data().misses[28]==0);CHECK(r.review.data().negative_checks[28]==0);
 }
 Rig partial;partial.initialize(day);partial.at(day,28);partial.at(day,28,899);partial.at(day,29);CHECK(partial.review.data().misses[28]==0);
}
void reduced_target_remains_available_for_the_full_comfort_window(){
 Rig r;auto day=nextSelected(20784);r.initialize(day);r.at(day,27);CHECK(r.review.canStart());
 r.in.pump=true;r.in.automatic_cycle=false;r.at(day,27,1);CHECK(r.review.canStart());
 r.in.automatic_cycle=true;r.at(day,27,2);CHECK(r.review.canStart());
 r.in.pump=false;r.in.automatic_cycle=false;r.at(day,27,3);CHECK(r.review.canStart());r.at(day,28);CHECK(r.review.canStart());
 r.in.pump=true;r.in.automatic_cycle=true;r.at(day,28,1);CHECK(r.review.canStart());
 r.in.pump=false;r.in.automatic_cycle=false;r.at(day,29);CHECK(!r.review.canStart());
 r.covered.set(35);r.sources.set(35);day=nextSelected(day+1);r.at(day,35);CHECK(r.review.canStart());
 r.review.configure(false);r.at(day,35,1);CHECK(!r.review.active());CHECK(!r.review.canStart());
 r.review.configure(true);r.at(day,35,2);CHECK(r.review.active());
 r.in.time_valid=false;r.at(day,35,3);CHECK(!r.review.active());
}
void persistence_crc_schema_replay_and_disable(){
 Rig r;auto day=nextSelected(20784);r.initialize(day);r.full(day);std::array<uint8_t,ComfortReview::kStorageSize> bytes{};
 auto n=r.review.encode(bytes.data(),bytes.size());CHECK(n>0);ComfortReview restored;CHECK(restored.restore(bytes.data(),n));CHECK(restored.data().misses[28]==1);CHECK(restored.data().negative_checks[28]==1);
 r.review=restored;r.full(day);CHECK(r.review.data().misses[28]==1); // same local date cannot be counted twice after reboot/DST
 bytes[100]^=1;CHECK(!restored.restore(bytes.data(),n));CHECK(!restored.restore(bytes.data(),n-1));
 r.review.configure(false);day=nextSelected(day+1);r.full(day);CHECK(r.review.data().misses[28]==1);CHECK(!r.review.active());
}
int main(){try{weekday_weekend_rotation_and_civil_dates();deploy_day_is_never_a_partial_negative_test();misses_decay_slowly_and_confirmed_proxy_restores();absence_warm_pipe_heating_failure_and_partial_data_never_weaken();reduced_target_remains_available_for_the_full_comfort_window();persistence_crc_schema_replay_and_disable();std::cout<<"PASS 6 review scenarios: rotating days, reduced-target availability, observation quality, conservative penalties, confirmation, restart and CRC\n";}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
