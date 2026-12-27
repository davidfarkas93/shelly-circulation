#include "EnergyModel.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
namespace circulation {
namespace {
constexpr double kKwhPerLitreK=4.186/3600.0; // water density approximated as 1 kg/litre
int band(double c){return c>=30&&c<=70?std::min(7,int((c-30)/5)):-1;}
void add(EnergyAggregate& a,const EnergyAggregate& b){a.saved_kwh+=b.saved_kwh;a.saved_low_kwh+=b.saved_low_kwh;a.saved_high_kwh+=b.saved_high_kwh;a.gas_m3+=b.gas_m3;a.circulation_kwh+=b.circulation_kwh;a.covered_s+=b.covered_s;a.runtime_ms+=b.runtime_ms;a.starts+=b.starts;}
template<size_t N> EnergyAggregate& bucket(std::array<EnergyPeriod,N>& array,uint32_t key){
  for(auto& p:array)if(p.key==key)return p.values;
  auto oldest=std::min_element(array.begin(),array.end(),[](const EnergyPeriod& a,const EnergyPeriod& b){return a.key<b.key;});
  *oldest={key,{}};return oldest->values;
}
}
bool validEnergyConfig(const EnergyConfig& c){return std::isfinite(c.tank_litres)&&c.tank_litres>=10&&c.tank_litres<=2000&&std::isfinite(c.efficiency)&&c.efficiency>=0.5&&c.efficiency<=1.1&&std::isfinite(c.gas_kwh_m3)&&c.gas_kwh_m3>=5&&c.gas_kwh_m3<=15&&std::isfinite(c.sensor_resolution_c)&&c.sensor_resolution_c>=0.01f&&c.sensor_resolution_c<=2&&c.ttl_s>=30&&c.ttl_s<=3600&&c.settle_s>=60&&c.settle_s<=1800&&c.off_window_s>=300&&c.off_window_s<=3600&&c.on_window_s>=60&&c.on_window_s<=600&&c.min_windows>=3&&c.min_windows<=30&&c.long_window_s>=3600&&c.long_window_s<=21600&&c.max_window_s>=c.long_window_s&&c.max_window_s<=21600;}
bool EnergyModel::configure(EnergyConfig c){if(!validEnergyConfig(c))return false;if(c.tank_litres!=data_.config.tank_litres){data_.cooling={};data_.segments={};data_.segment_count=data_.segment_cursor=0;}data_.config=c;window_={};previous_eligible_=false;++data_.revision;return true;}
bool EnergyModel::fresh(EnergyInput kind,uint64_t now,EnergyClock clock)const{
 const auto& v=input(kind);return clock.valid&&v.seen&&now>=v.received_ms&&now-v.received_ms<=uint64_t(data_.config.ttl_s)*1000&&clock.utc>=v.utc&&clock.utc-v.utc<=data_.config.ttl_s;
}
EnergyInputResult EnergyModel::receive(EnergyInput kind,double value,int64_t timestamp,uint64_t now,EnergyClock clock){
 if(size_t(kind)>=inputs_.size())return EnergyInputResult::Invalid;
 if(!clock.valid)return EnergyInputResult::NoClock;
 if(!std::isfinite(value)||timestamp<1735689600||timestamp>=4102444800LL||(kind==EnergyInput::Tank?(value<0||value>90):(value!=0&&value!=1)))return EnergyInputResult::Invalid;
 if(timestamp>clock.utc)return EnergyInputResult::Future;
 if(clock.utc-timestamp>data_.config.ttl_s)return EnergyInputResult::Expired;
 auto& v=inputs_[size_t(kind)];if(v.seen&&timestamp<=v.utc)return EnergyInputResult::Duplicate;
 v={value,timestamp,now,true};return EnergyInputResult::Accepted;
}
void EnergyModel::invalidateInputs(){for(auto& v:inputs_)v.seen=false;window_={};last_sample_utc_=0;previous_eligible_=false;connected_=false;heating_known_=false;observed_heating_start_=0;}
uint32_t EnergyModel::settleRemaining(uint64_t now)const{return now<quiet_until_?uint32_t((quiet_until_-now+999)/1000):0;}
const char* EnergyModel::gate(uint64_t now,EnergyClock clock)const{
 if(!data_.config.enabled)return "DISABLED";
 if(!clock.valid)return "TIME_INVALID";
 if(!connected_)return "MQTT_OFFLINE";
 if(!fresh(EnergyInput::Tank,now,clock))return input(EnergyInput::Tank).seen?"TANK_STALE":"NO_TANK_DATA";
 for(auto k:{EnergyInput::Heating,EnergyInput::Demand}){
  const auto& v=input(k);
  if(v.seen&&!fresh(k,now,clock))return k==EnergyInput::Heating?"HEATING_STALE":"DEMAND_STALE";
  if(v.seen&&v.value!=0)return k==EnergyInput::Heating?"DHW_HEATING":"DHW_DEMAND";
  if(!v.seen&&!data_.config.allow_unverified)return "CONTEXT_MISSING";
 }
 if(now<quiet_until_)return "SETTLING";
 if(band(input(EnergyInput::Tank).value)<0)return "TEMPERATURE_OUTSIDE_MODEL";
 return nullptr;
}
EnergyEstimate EnergyModel::estimate(uint64_t now,EnergyClock clock)const{
 EnergyEstimate e;
 if(clock.valid&&input(EnergyInput::Tank).seen)e.fit=fitCooling(data_.segments,clock.utc,input(EnergyInput::Tank).value,data_.config.min_windows);
 const char* blocked=gate(now,clock);if(blocked){e.state="PAUSED";e.reason=blocked;return e;}
 e.band=int((input(EnergyInput::Tank).value-30)/10);
 const auto& fit=e.fit;e.provisional=fit.provisional||!fresh(EnergyInput::Demand,now,clock)||!fresh(EnergyInput::Heating,now,clock);
 if(!fit.available){e.state=fit.count<data_.config.min_windows?"LEARNING":"INSUFFICIENT_DATA";e.reason=fit.reason;return e;}
 const double capacity=data_.config.tank_litres*kKwhPerLitreK;
 e.available=true;e.state=e.provisional?"ACTIVE_PROVISIONAL":"ACTIVE";e.reason=e.provisional?"LONG_MODEL_PROVISIONAL":"LONG_MODEL_CALIBRATED";
 e.natural_kw=fit.baseline_c_h*capacity;e.extra_kw=fit.extra_c_h*capacity;
 // Quantized endpoint noise, observed residual scatter, and an explicit allowance
 // for stratification / unobserved draws / pulsed circulation. Not a metered saving.
 e.uncertainty_kw=(1.96*fit.se_extra_c_h+fit.extra_c_h*(e.provisional?.75:.35))*capacity;
 e.quality=fit.quality;return e;
}
bool EnergyModel::addSegment(const CoolingSegment& segment){
 if(!validSegment(segment))return false;
 for(const auto& prior:data_.segments)if(prior.start_utc==segment.start_utc&&prior.end_utc==segment.end_utc){
  return prior.duration_s==segment.duration_s&&prior.pump_s==segment.pump_s&&prior.first_c==segment.first_c&&prior.last_c==segment.last_c&&prior.source==segment.source;
 }
 data_.segments[data_.segment_cursor]=segment;data_.segment_cursor=(data_.segment_cursor+1)%data_.segments.size();data_.segment_count=std::min(data_.segment_count+1,uint32_t(data_.segments.size()));
 ++data_.accepted_windows;++data_.revision;return true;
}
bool EnergyModel::importReference(const CoolingSegment& segment,int64_t utc){
 if(segment.source!=CoolingSource::HistoricalUserLabel||segment.end_utc>utc||utc-segment.end_utc>60*86400)return false;
 return addSegment(segment);
}
void EnergyModel::usageProxy(int64_t utc,uint64_t now){
 if(utc<=last_proxy_utc_)return;last_proxy_utc_=utc;
 if(window_.active){++data_.rejected_windows;++data_.revision;}
 window_={};previous_eligible_=false;quiet_until_=std::max(quiet_until_,now+uint64_t(data_.config.settle_s)*1000);collection_status_="USAGE_PROXY";
}
void EnergyModel::finishWindow(){
 if(!window_.active)return;
 const auto w=window_;window_={};
 if(w.last_utc<=w.first_utc||w.last_runtime<w.first_runtime||w.last_starts<w.first_starts)return;
 CoolingSegment segment;
 segment.start_utc=w.first_utc;segment.end_utc=w.last_utc;segment.duration_s=uint32_t(w.last_utc-w.first_utc);
 segment.pump_s=uint32_t((w.last_runtime-w.first_runtime)/1000);segment.starts=uint32_t(w.last_starts-w.first_starts);
 segment.first_c=float(w.first_c);segment.last_c=float(w.last_c);segment.mean_c=float(w.sum_c/w.n);segment.resolution_c=data_.config.sensor_resolution_c;segment.samples=w.n;segment.verified=w.confirmed;
 if(validSegment(segment)&&!segment.verified){
  auto prior=fitCooling(data_.segments,segment.end_utc,segment.mean_c,data_.config.min_windows);
  if(prior.available&&prior.historical>=3){
   double hours=segment.duration_s/3600.0,fraction=double(segment.pump_s)/segment.duration_s;
   double predicted=hours*(prior.baseline_c_h+fraction*prior.extra_c_h);
   double tolerance=std::max(2.0*segment.resolution_c,2*hours*(prior.se_baseline_c_h+fraction*prior.se_extra_c_h));
   if(std::abs((segment.first_c-segment.last_c)-predicted)>tolerance){++data_.rejected_windows;++data_.revision;collection_status_="UNOBSERVED_USE_OR_MODEL_MISMATCH";return;}
  }
 }
 if(!addSegment(segment)){if(segment.duration_s>=3600){++data_.rejected_windows;++data_.revision;collection_status_="QUANTIZATION_OR_DISTURBANCE";}}
 else collection_status_="SEGMENT_ACCEPTED";
}
void EnergyModel::addSample(EnergyClock clock,uint64_t runtime,uint64_t starts){
 const auto& sample=input(EnergyInput::Tank);if(sample.utc==last_sample_utc_||sample.received_ms<quiet_until_)return;
 last_sample_utc_=sample.utc;
 bool confirmed=fresh(EnergyInput::Heating,last_ms_,clock)&&fresh(EnergyInput::Demand,last_ms_,clock);
 if(window_.active && (runtime<window_.last_runtime||starts<window_.last_starts||sample.utc<=window_.last_utc||sample.utc-window_.last_utc>int64_t(data_.config.ttl_s))){window_={};collection_status_="DATA_GAP";}
 if(window_.active){
  const double change=sample.value-window_.last_c;
  const double plausible=std::max(1.5*double(data_.config.sensor_resolution_c),5.0*double(sample.utc-window_.last_utc)/3600);
  // One quantization step is normal, even over 30 s. Several steps at once
  // or a sustained upward excursion indicate a draw/reheat, not passive cooling.
  if(change>std::max(.5,1.5*double(data_.config.sensor_resolution_c)) || -change>plausible || sample.value>window_.first_c+data_.config.sensor_resolution_c){
   ++data_.rejected_windows;++data_.revision;window_={};quiet_until_=last_ms_+uint64_t(data_.config.settle_s)*1000;previous_eligible_=false;collection_status_="THERMAL_DISTURBANCE";return;
  }
 }
 if(!window_.active){window_.active=true;window_.first_utc=sample.utc;window_.first_c=sample.value;window_.first_runtime=runtime;window_.first_starts=starts;}
 auto& w=window_;w.confirmed &= confirmed;w.last_utc=sample.utc;w.last_c=sample.value;w.last_runtime=runtime;w.last_starts=starts;w.sum_c+=sample.value;++w.n;
 collection_status_="COLLECTING_LONG_SEGMENT";
 auto duration=sample.utc-w.first_utc;
 if((duration>=data_.config.long_window_s&&w.first_c-w.last_c>=data_.config.sensor_resolution_c)||duration>=data_.config.max_window_s)finishWindow();
}
void EnergyModel::addTotals(EnergyClock clock,const EnergyAggregate& delta){
 add(data_.total,delta);
 if(clock.valid&&clock.day&&clock.month){add(bucket(data_.days,clock.day),delta);add(bucket(data_.months,clock.month),delta);}
 if(delta.runtime_ms||delta.starts||delta.covered_s)++data_.revision;
}
void EnergyModel::tick(uint64_t now,EnergyClock clock,bool connected,bool pump,uint64_t runtime,uint64_t starts){
 if(!initialized_){initialized_=true;last_ms_=now;last_owner_runtime_=runtime;last_owner_starts_=starts;previous_pump_=pump;quiet_until_=now+30000;last_wall_=clock.valid?clock.utc:0;}
 uint64_t elapsed=now>=last_ms_?now-last_ms_:0;
 EnergyAggregate delta;
 bool owner_valid=runtime>=last_owner_runtime_&&starts>=last_owner_starts_;
 if(owner_valid){delta.runtime_ms=runtime-last_owner_runtime_;delta.starts=starts-last_owner_starts_;}
 last_owner_runtime_=runtime;last_owner_starts_=starts;
 bool clock_jump=now<last_ms_||(clock.valid&&last_wall_&&(clock.utc<last_wall_||std::abs(double(clock.utc-last_wall_)-elapsed/1000.0)>3));
 if(clock_jump||elapsed>5000||!owner_valid){window_={};previous_eligible_=false;quiet_until_=now+30000;collection_status_="CLOCK_OR_DATA_GAP";}
 if(connected_&&!connected)invalidateInputs();connected_=connected;
 bool heating_fresh=fresh(EnergyInput::Heating,now,clock);
 if(heating_fresh){
  bool heating=input(EnergyInput::Heating).value!=0;
  if(heating_known_&&heating&&!heating_active_){
   finishWindow();++data_.heating_starts;
   data_.last_heating_interval_s=observed_heating_start_&&clock.utc>observed_heating_start_?uint32_t(clock.utc-observed_heating_start_):0;
   data_.last_heating_start_utc=clock.utc;observed_heating_start_=clock.utc;++data_.revision;
  }
  heating_known_=true;heating_active_=heating;
 }else {heating_known_=false;observed_heating_start_=0;}
 for(auto k:{EnergyInput::Heating,EnergyInput::Demand})if(fresh(k,now,clock)&&input(k).value!=0){
  if(k==EnergyInput::Demand&&window_.active){++data_.rejected_windows;++data_.revision;}
  quiet_until_=now+uint64_t(data_.config.settle_s)*1000;window_={};previous_eligible_=false;
 }
 last_ms_=now;last_wall_=clock.valid?clock.utc:0;
 const char* blocked=gate(now,clock);
 if(blocked){window_={};previous_eligible_=false;collection_status_=blocked;}
 else addSample(clock,runtime,starts);
 auto e=estimate(now,clock);
 if(e.available&&previous_eligible_&&elapsed<=5000&&!clock_jump&&owner_valid&&delta.runtime_ms<=elapsed){
  const double off_hours=(elapsed-delta.runtime_ms)/3600000.0,on_hours=delta.runtime_ms/3600000.0;
  delta.circulation_kwh=e.extra_kw*on_hours;
  delta.saved_kwh=e.extra_kw*off_hours;delta.saved_low_kwh=std::max(0.0,e.extra_kw-e.uncertainty_kw)*off_hours;delta.saved_high_kwh=(e.extra_kw+e.uncertainty_kw)*off_hours;delta.gas_m3=delta.saved_kwh/(data_.config.efficiency*data_.config.gas_kwh_m3);
  delta.covered_s=(elapsed+coverage_remainder_ms_)/1000;coverage_remainder_ms_=uint32_t((elapsed+coverage_remainder_ms_)%1000);
 }
 previous_eligible_=e.available;previous_band_=e.band;previous_pump_=pump;
 addTotals(clock,delta);
}

namespace {
uint32_t crc(const uint8_t* p,size_t n){uint32_t c=~0u;for(size_t i=0;i<n;++i){c^=p[i];for(int j=0;j<8;++j)c=(c>>1)^(0xedb88320u&(0u-(c&1)));}return ~c;}
struct Codec{uint8_t* out;const uint8_t* in;size_t pos=0;
 uint32_t u32(uint32_t v=0){if(out){for(unsigned i=0;i<4;i++)out[pos+i]=uint8_t(v>>(8*i));}else{v=0;for(unsigned i=0;i<4;i++)v|=uint32_t(in[pos+i])<<(8*i);}pos+=4;return v;}
 uint64_t u64(uint64_t v=0){auto lo=u32(uint32_t(v)),hi=u32(uint32_t(v>>32));return uint64_t(lo)|(uint64_t(hi)<<32);}
 double f64(double v=0){uint64_t bits=0;if(out)std::memcpy(&bits,&v,8);bits=u64(bits);std::memcpy(&v,&bits,8);return v;}
};
bool aggregate(Codec& c,EnergyAggregate& a){a.saved_kwh=c.f64(a.saved_kwh);a.saved_low_kwh=c.f64(a.saved_low_kwh);a.saved_high_kwh=c.f64(a.saved_high_kwh);a.gas_m3=c.f64(a.gas_m3);a.circulation_kwh=c.f64(a.circulation_kwh);a.covered_s=c.u64(a.covered_s);a.runtime_ms=c.u64(a.runtime_ms);a.starts=c.u64(a.starts);return std::isfinite(a.saved_kwh)&&std::isfinite(a.saved_low_kwh)&&std::isfinite(a.saved_high_kwh)&&std::isfinite(a.gas_m3)&&std::isfinite(a.circulation_kwh)&&a.saved_low_kwh>=0&&a.saved_kwh>=a.saved_low_kwh&&a.saved_high_kwh>=a.saved_kwh&&a.gas_m3>=0&&a.circulation_kwh>=0;}
}
size_t EnergyModel::encode(uint8_t* bytes,size_t cap)const{
 // Actual record size is fixed. 86 periods have 4-byte keys; total has no key.
 constexpr size_t size=8+56+16*48+86*68+64+8+36+64*72+4;
 static_assert(size<kStorageSize,"energy record buffer");if(cap<size)return 0;
 Codec c{bytes,nullptr};c.u32(0x454e5231);c.u32(2);
 auto config=data_.config;c.f64(config.tank_litres);c.f64(config.efficiency);c.f64(config.gas_kwh_m3);c.u32(config.ttl_s);c.u32(config.settle_s);c.u32(config.off_window_s);c.u32(config.on_window_s);c.u32(config.min_windows);c.u32(config.enabled);c.u32(config.allow_unverified);c.u32(uint32_t(std::round(config.sensor_resolution_c*1000)));
 for(const auto& bins:data_.cooling)for(const auto& s:bins){c.u32(s.n);c.u32(s.confirmed);c.f64(s.mean);c.f64(s.m2);c.u64(s.exposure_s);c.u64(uint64_t(s.last_utc));c.u64(0);}
 for(auto p:data_.days){c.u32(p.key);aggregate(c,p.values);}for(auto p:data_.months){c.u32(p.key);aggregate(c,p.values);}auto total=data_.total;aggregate(c,total);c.u32(data_.accepted_windows);c.u32(data_.rejected_windows);
 c.u32(config.long_window_s);c.u32(config.max_window_s);c.u32(data_.segment_cursor);c.u32(data_.segment_count);c.u32(data_.legacy_windows);c.u32(data_.heating_starts);c.u64(uint64_t(data_.last_heating_start_utc));c.u32(data_.last_heating_interval_s);
 for(auto segment:data_.segments){c.u64(uint64_t(segment.start_utc));c.u64(uint64_t(segment.end_utc));c.u32(segment.duration_s);c.u32(segment.pump_s);c.u32(segment.starts);c.f64(segment.first_c);c.f64(segment.last_c);c.f64(segment.mean_c);c.f64(segment.resolution_c);c.u32(segment.samples);c.u32(unsigned(segment.source));c.u32(segment.verified);}
 c.u32(crc(bytes,c.pos));return c.pos;
}
bool EnergyModel::restore(const uint8_t* bytes,size_t size){
 constexpr size_t expected=8+56+16*48+86*68+64+8+4;
 if(size!=expected&&size!=expected+36+64*72)return false;Codec tail{nullptr,bytes,size-4};if(tail.u32()!=crc(bytes,size-4))return false;
 Codec c{nullptr,bytes};if(c.u32()!=0x454e5231)return false;auto schema=c.u32();if((schema!=1&&schema!=2)||(schema==1&&size!=expected)||(schema==2&&size!=expected+36+64*72))return false;
 auto fail=[this](){data_=EnergyData{};return false;};auto& cfg=data_.config;
 cfg.tank_litres=float(c.f64());cfg.efficiency=float(c.f64());cfg.gas_kwh_m3=float(c.f64());cfg.ttl_s=c.u32();cfg.settle_s=c.u32();cfg.off_window_s=c.u32();cfg.on_window_s=c.u32();cfg.min_windows=c.u32();auto enabled=c.u32(),unverified=c.u32();cfg.enabled=enabled==1;cfg.allow_unverified=unverified==1;cfg.sensor_resolution_c=c.u32()/1000.0f;if(enabled>1||unverified>1||!validEnergyConfig(cfg))return fail();
 for(auto& bins:data_.cooling)for(auto& s:bins){s.n=c.u32();s.confirmed=c.u32();s.mean=c.f64();s.m2=c.f64();s.exposure_s=c.u64();s.last_utc=int64_t(c.u64());if(c.u64()!=0||s.n>100||s.confirmed>s.n||!std::isfinite(s.mean)||s.mean<0||s.mean>40||!std::isfinite(s.m2)||s.m2<0||s.last_utc<0)return fail();}
 for(auto& p:data_.days){p.key=c.u32();if(!aggregate(c,p.values))return fail();}for(auto& p:data_.months){p.key=c.u32();if(!aggregate(c,p.values))return fail();}if(!aggregate(c,data_.total))return fail();data_.accepted_windows=c.u32();data_.rejected_windows=c.u32();if(schema==1){
  data_.legacy_windows=data_.accepted_windows;data_.accepted_windows=data_.rejected_windows=0;data_.cooling={};data_.segments={};data_.segment_count=data_.segment_cursor=0;data_.revision=1;return true;
 }
 cfg.long_window_s=c.u32();cfg.max_window_s=c.u32();data_.segment_cursor=c.u32();data_.segment_count=c.u32();data_.legacy_windows=c.u32();data_.heating_starts=c.u32();data_.last_heating_start_utc=int64_t(c.u64());data_.last_heating_interval_s=c.u32();
 if(!validEnergyConfig(cfg)||data_.segment_cursor>=64||data_.segment_count>64||data_.last_heating_start_utc<0||data_.last_heating_start_utc>=4102444800LL)return fail();
 unsigned count=0;
 for(auto& segment:data_.segments){segment.start_utc=int64_t(c.u64());segment.end_utc=int64_t(c.u64());segment.duration_s=c.u32();segment.pump_s=c.u32();segment.starts=c.u32();segment.first_c=float(c.f64());segment.last_c=float(c.f64());segment.mean_c=float(c.f64());segment.resolution_c=float(c.f64());segment.samples=c.u32();auto source=c.u32(),verified=c.u32();segment.source=CoolingSource(source);segment.verified=verified==1;
  if(source>1||verified>1)return fail();if(segment.end_utc){if(!validSegment(segment))return fail();++count;}else if(segment.start_utc||segment.duration_s||segment.pump_s||segment.starts||segment.samples)return fail();
 }
 if(count!=data_.segment_count||c.pos!=size-4)return fail();
 data_.revision=0;window_={};return true;
}
}
