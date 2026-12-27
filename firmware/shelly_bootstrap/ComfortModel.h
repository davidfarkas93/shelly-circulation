#pragma once
#include "ComfortPreview.h"
#include <algorithm>
#include <cmath>
namespace circulation {
struct ComfortEvidence { float weight=0;uint32_t latest_day=0;uint16_t support_days=0;bool qualified=false,daily=false; };
class ComfortModel {
 public:
  static constexpr uint16_t kSlots=672,kLeadSlots=1,kToleranceSlots=2,kMaxAgeDays=42;
  static constexpr float kMinimumWeight=.5f;
  void rebuild(const LearningData& data,int64_t utc,const std::array<uint8_t,192>* misses=nullptr) {
    covered_.reset();daily_.reset();
    if(utc<1735689600||utc>=4102444800LL){groups_={};return;}
    const int64_t day=utc/86400;
    for(unsigned group=0;group<2;++group)for(unsigned q=0;q<96;++q){
      auto& e=groups_[group*96+q];e={};uint64_t dates=0;unsigned max_days=0;uint8_t weekdays=0;bool direct=false;
      for(unsigned d=0;d<7;++d)if((d>=5)==bool(group))for(int offset=-int(kToleranceSlots);offset<=int(kToleranceSlots);++offset){
        int at=int(q)+offset;if(at<0||at>=96)continue;
        const auto& s=data.slots[d*96+unsigned(at)];float w=SupplyLearning::weight(s,utc);
        if(!s.events||!std::isfinite(w)||s.last_day>day||day-s.last_day>kMaxAgeDays||w<.05f)continue;
        weekdays|=uint8_t(1u<<d);e.weight+=w;e.latest_day=std::max(e.latest_day,s.last_day);dates|=uint64_t(1)<<(day-s.last_day);max_days=std::max(max_days,unsigned(s.days));
        direct|=offset==0;
      }
      unsigned count=0;for(auto bits=dates;bits;bits&=bits-1)++count;
      // Stored per-slot day counts do not retain a full observation calendar;
      // this is a conservative support indicator, not a usage probability.
      e.support_days=uint16_t(std::max(count,std::min(max_days,42u)));
      unsigned weekday_count=0;for(auto bits=weekdays;bits;bits=uint8_t(bits&(bits-1)))++weekday_count;
      if(misses)e.weight*=std::pow(.85f,float((*misses)[group*96+q]>2?(*misses)[group*96+q]-2:0));
      e.qualified=direct&&weekday_count>=2&&e.support_days>=2&&e.weight>=kMinimumWeight;
    }
    for(unsigned d=0;d<7;++d)for(unsigned q=0;q<96;++q){
      const auto& source=data.slots[d*96+q];
      bool specific=source.events&&source.days>=3&&source.last_day<=day&&day-source.last_day<=7&&SupplyLearning::weight(source,utc)*(misses?std::pow(.85f,float((*misses)[(d>=5?96:0)+q]>2?(*misses)[(d>=5?96:0)+q]-2:0)):1.0f)>=.75f;
      if(specific)daily_.set(d*96+q);
      if(groups_[(d>=5?96:0)+q].qualified||specific)for(unsigned lead=0;lead<=kLeadSlots;++lead)covered_.set((d*96+q+kSlots-lead)%kSlots);
    }
  }
  bool covers(uint16_t i)const{return i<kSlots&&covered_[i];}
  bool startsAt(uint16_t i)const{return i<kSlots&&(covered_.all()?i==0:covers(i)&&!covers((i+kSlots-1)%kSlots));}
  ComfortWindow windowAt(uint16_t i)const{ComfortWindow w{i,0};if(startsAt(i))while(w.slot_count<kSlots&&covers((i+w.slot_count)%kSlots))++w.slot_count;return w;}
  uint16_t windowCount()const{uint16_t n=0;for(unsigned i=0;i<kSlots;++i)n+=startsAt(i);return n;}
  uint16_t coveredSlots()const{return uint16_t(covered_.count());}
  const ComfortEvidence& evidence(unsigned day,unsigned quarter)const{return groups_[(day>=5?96:0)+(quarter%96)];}
  bool dailyOverride(uint16_t i)const{return i<kSlots&&daily_[i];}
 private:
  std::array<ComfortEvidence,192> groups_{};
  std::bitset<672> covered_{},daily_{};
};
}
