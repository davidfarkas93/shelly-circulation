#include "ComfortPreview.h"
#include <iostream>
#include <random>
#include <stdexcept>
using namespace circulation;
#define CHECK(c) do{if(!(c))throw std::runtime_error(std::string(__func__)+":"+std::to_string(__LINE__)+" " #c);}while(false)
void empty_and_single(){
 LearningData d;ComfortPreview empty(d);CHECK(empty.windowCount()==0);CHECK(empty.coveredSlots()==0);CHECK(empty.observedSlots()==0);
 CHECK(!empty.covers(672));CHECK(!empty.startsAt(672));CHECK(empty.windowAt(672).slot_count==0);
 d.slots[28].events=1;ComfortPreview p(d);CHECK(p.windowCount()==1);CHECK(p.observedSlots()==1);CHECK(p.coveredSlots()==2);
 CHECK(p.startsAt(27));CHECK(p.windowAt(27).slot_count==2);CHECK(!p.covers(26));CHECK(!p.covers(29));
}
void merging_and_gaps(){
 LearningData d;d.slots[28].events=d.slots[29].events=1;ComfortPreview adjacent(d);
 CHECK(adjacent.windowCount()==1);CHECK(adjacent.windowAt(27).slot_count==3);
 d.slots[29].events=0;d.slots[30].events=1;ComfortPreview touching(d);
 CHECK(touching.windowCount()==1);CHECK(touching.windowAt(27).slot_count==4);
 d.slots[30].events=0;d.slots[31].events=1;ComfortPreview separated(d);
 CHECK(separated.windowCount()==2);CHECK(!separated.covers(29));CHECK(separated.startsAt(30));
}
void midnight_and_week_boundary(){
 LearningData d;d.slots[96].events=1;ComfortPreview midnight(d);
 CHECK(midnight.startsAt(95));CHECK(midnight.covers(96));CHECK(midnight.windowAt(95).slot_count==2);
 d={};d.slots[0].events=1;ComfortPreview sunday(d);
 CHECK(sunday.windowCount()==1);CHECK(sunday.startsAt(671));CHECK(!sunday.startsAt(0));CHECK(sunday.windowAt(671).slot_count==2);
 d.slots[671].events=1;ComfortPreview merged(d);
 CHECK(merged.windowCount()==1);CHECK(merged.startsAt(670));CHECK(merged.windowAt(670).slot_count==3);
}
void full_week_and_read_only_history(){
 LearningData d;d.accepted=672;d.revision=9;for(auto& s:d.slots){s.events=1;s.weight=.001f;s.last_day=1;}
 ComfortPreview p(d);CHECK(p.windowCount()==1);CHECK(p.windowAt(0).slot_count==672);CHECK(p.coveredSlots()==672);
 CHECK(d.accepted==672&&d.revision==9);CHECK(d.slots[0].weight==.001f&&d.slots[0].events==1);
 // Preview deliberately includes weak/old evidence; it neither promotes it nor acts on it.
}
void randomized_union_and_nonoverlap(){
 std::mt19937 random(47);
 for(int trial=0;trial<1000;++trial){
  LearningData d;std::bitset<672> expected;
  for(unsigned i=0;i<672;++i)if(random()%9==0){d.slots[i].events=1;expected.set(i);expected.set((i+671)%672);}
  ComfortPreview p(d);std::bitset<672> actual;unsigned count=0;
  for(unsigned i=0;i<672;++i){CHECK(p.covers(i)==expected[i]);if(!p.startsAt(i))continue;++count;
   auto w=p.windowAt(i);CHECK(w.slot_count>0&&w.slot_count<=672);
   for(unsigned q=0;q<w.slot_count;++q){auto index=(i+q)%672;CHECK(!actual[index]);actual.set(index);}
  }
  CHECK(actual==expected);CHECK(p.windowCount()==count);CHECK(p.coveredSlots()==expected.count());
 }
}
int main(){try{empty_and_single();merging_and_gaps();midnight_and_week_boundary();full_week_and_read_only_history();randomized_union_and_nonoverlap();std::cout<<"PASS 5 comfort preview scenarios, including 1000 random weekly maps\n";}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
