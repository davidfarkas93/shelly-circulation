#pragma once
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
namespace circulation {
enum class CoolingSource:uint8_t { Live=0, HistoricalUserLabel=1 };
struct CoolingSegment {
 int64_t start_utc=0,end_utc=0;
 uint32_t duration_s=0,pump_s=0,starts=0;
 float first_c=0,last_c=0,mean_c=0,resolution_c=1;
 uint32_t samples=0;
 CoolingSource source=CoolingSource::Live;
 bool verified=false;
};
inline bool validSegment(const CoolingSegment& s){
 return s.start_utc>=1735689600 && s.end_utc>s.start_utc && s.end_utc<4102444800LL && s.duration_s>=3600 && s.duration_s<=21600 &&
  std::abs(double(s.end_utc-s.start_utc)-s.duration_s)<=3 && s.pump_s<=s.duration_s && s.starts<=100 && s.samples>=3 && s.samples<=100000 &&
  unsigned(s.source)<=1 && std::isfinite(s.first_c)&&std::isfinite(s.last_c)&&std::isfinite(s.mean_c)&&std::isfinite(s.resolution_c)&&s.resolution_c>=.01&&s.resolution_c<=2&&
  s.first_c>=30&&s.first_c<=70&&s.last_c>=30&&s.last_c<=70&&s.mean_c>=30&&s.mean_c<=70 &&
  s.first_c-s.last_c>=s.resolution_c*.99 && (s.first_c-s.last_c)*3600/s.duration_s<=5;
}
inline double coolingWeight(const CoolingSegment& s,int64_t utc){
 const double h=s.duration_s/3600.0;
 // Unobserved draws can masquerade as circulation losses. Live windows without
 // a complete usage context carry less influence than labelled quiet references.
 const double trust=s.verified||s.source==CoolingSource::HistoricalUserLabel?1.0:.2;
 return trust*std::exp2(-double(utc-s.end_utc)/(30*86400))/(s.resolution_c*s.resolution_c/6.0+.02*h*h);
}
struct CoolingFit {
 const char* reason="LONG_SEGMENTS_REQUIRED";
 bool available=false,provisional=true;
 uint32_t count=0,historical=0,days=0;
 uint64_t exposure_s=0,pump_s=0;
 double baseline_c_h=0,extra_c_h=0,se_extra_c_h=0,se_baseline_c_h=0;
 double min_fraction=1,max_fraction=0,reference_c=0,quality=0;
};
inline CoolingFit fitCooling(const std::array<CoolingSegment,64>& segments,int64_t utc,double current_c,uint32_t minimum){
 CoolingFit f;double a=0,b=0,c=0,d=0,e=0;bool all_verified=true;uint64_t days=0;double temp_sum=0,weight_sum=0;
 for(const auto& s:segments){
  if(!validSegment(s)||s.end_utc>utc||utc-s.end_utc>60*86400||std::abs(s.mean_c-current_c)>5)continue;
  const double h=s.duration_s/3600.0,p=s.pump_s/3600.0,y=s.first_c-s.last_c;
  const double w=coolingWeight(s,utc);
  a+=w*h*h;b+=w*h*p;c+=w*p*p;d+=w*h*y;e+=w*p*y;
  temp_sum+=w*s.mean_c;weight_sum+=w;
  ++f.count;f.historical+=s.source!=CoolingSource::Live;f.exposure_s+=s.duration_s;f.pump_s+=s.pump_s;
  const double fraction=p/h;f.min_fraction=std::min(f.min_fraction,fraction);f.max_fraction=std::max(f.max_fraction,fraction);
  const int64_t age=utc/86400-s.end_utc/86400;if(age>=0&&age<=60)days|=uint64_t(1)<<age;
  all_verified &= s.verified;
 }
 for(auto bits=days;bits;bits&=bits-1)++f.days;
 if(weight_sum)f.reference_c=temp_sum/weight_sum;
 f.provisional=!all_verified||f.historical||f.max_fraction<.5;
 if(f.count<minimum||f.exposure_s<21600)return f;
 if(f.days<2){f.reason="INDEPENDENT_DAYS_REQUIRED";return f;}
 double determinant=a*c-b*b;
 if(f.max_fraction-f.min_fraction<.15||determinant<=1e-8*std::max(1.0,a*c)){f.reason="PUMP_EXPOSURE_VARIATION_REQUIRED";return f;}
 f.baseline_c_h=(d*c-e*b)/determinant;f.extra_c_h=(a*e-b*d)/determinant;
 double residual=0;
 for(const auto& s:segments){if(!validSegment(s)||s.end_utc>utc||utc-s.end_utc>60*86400||std::abs(s.mean_c-current_c)>5)continue;
  double h=s.duration_s/3600.0,p=s.pump_s/3600.0;
  double w=coolingWeight(s,utc);
  double error=(s.first_c-s.last_c)-f.baseline_c_h*h-f.extra_c_h*p;residual+=w*error*error;
 }
 const double variance=std::max(1.0,residual/std::max(1.0,double(f.count)-2));
 f.se_baseline_c_h=std::sqrt(variance*c/determinant);f.se_extra_c_h=std::sqrt(variance*a/determinant);
 if(f.baseline_c_h<0||f.baseline_c_h>5||f.extra_c_h<=0||f.extra_c_h>10||f.extra_c_h<=1.96*f.se_extra_c_h){f.reason="LOSS_DIFFERENCE_UNRESOLVED";return f;}
 f.available=true;f.reason=f.provisional?"LONG_MODEL_PROVISIONAL":"LONG_MODEL_CALIBRATED";
 f.quality=std::min(1.0,f.count/12.0)*std::min(1.0,(f.max_fraction-f.min_fraction)/.5)*(f.provisional?.35:.7);
 return f;
}
}
