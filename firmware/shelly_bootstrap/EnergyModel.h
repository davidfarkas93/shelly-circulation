#pragma once
#include <array>
#include "LongCooling.h"
#include <cstdint>
#include <cstddef>
namespace circulation {
enum class EnergyInput : uint8_t { Tank, Heating, Demand };
enum class EnergyInputResult : uint8_t { Accepted, NoClock, Invalid, Future, Expired, Duplicate };
struct EnergyClock { bool valid=false; int64_t utc=0; uint32_t day=0,month=0; };
struct EnergyConfig {
  float tank_litres=200,efficiency=0.9f,gas_kwh_m3=9.5f,sensor_resolution_c=1.0f;
  uint32_t ttl_s=300,settle_s=300,off_window_s=600,on_window_s=120,min_windows=3;
  bool enabled=true,allow_unverified=true;
  uint32_t long_window_s=10800,max_window_s=21600;
};
bool validEnergyConfig(const EnergyConfig& c);
struct ExternalEnergyValue { double value=0; int64_t utc=0; uint64_t received_ms=0; bool seen=false; };
struct CoolingStats {
  uint32_t n=0,confirmed=0; double mean=0,m2=0; uint64_t exposure_s=0; int64_t last_utc=0;
};
struct EnergyAggregate {
  double saved_kwh=0,saved_low_kwh=0,saved_high_kwh=0,gas_m3=0,circulation_kwh=0;
  uint64_t covered_s=0,runtime_ms=0,starts=0;
};
struct EnergyPeriod { uint32_t key=0; EnergyAggregate values{}; };
struct EnergyData {
  EnergyConfig config{};
  std::array<CoolingSegment,64> segments{};
  uint32_t segment_cursor=0,segment_count=0,legacy_windows=0,heating_starts=0;
  int64_t last_heating_start_utc=0;
  uint32_t last_heating_interval_s=0;
  std::array<std::array<CoolingStats,2>,8> cooling{};
  std::array<EnergyPeriod,62> days{};
  std::array<EnergyPeriod,24> months{};
  EnergyAggregate total{};
  uint32_t accepted_windows=0,rejected_windows=0,revision=0;
};
struct EnergyEstimate {
  const char* state="INSUFFICIENT_DATA";
  const char* reason="NO_TANK_DATA";
  int band=-1; bool available=false,provisional=true;
  double natural_kw=0,extra_kw=0,uncertainty_kw=0,quality=0;
  CoolingFit fit{};
};
class EnergyModel {
 public:
  EnergyInputResult receive(EnergyInput kind,double value,int64_t timestamp,uint64_t now,EnergyClock clock);
  void invalidateInputs();
  bool importReference(const CoolingSegment& segment,int64_t utc);
  void usageProxy(int64_t utc,uint64_t now);
  uint32_t windowDurationS()const{return window_.active&&window_.last_utc>=window_.first_utc?uint32_t(window_.last_utc-window_.first_utc):0;}
  uint32_t windowPumpS()const{return window_.active?uint32_t((window_.last_runtime-window_.first_runtime)/1000):0;}
  const char* collectionStatus()const{return collection_status_;}
  void tick(uint64_t now,EnergyClock clock,bool mqtt_connected,bool pump,uint64_t owner_runtime_ms,uint64_t owner_starts);
  EnergyEstimate estimate(uint64_t now,EnergyClock clock) const;
  bool configure(EnergyConfig config);
  const EnergyData& data() const{return data_;}
  const ExternalEnergyValue& input(EnergyInput k)const{return inputs_[size_t(k)];}
  bool fresh(EnergyInput k,uint64_t now,EnergyClock clock)const;
  uint32_t settleRemaining(uint64_t now)const;
  bool restore(const uint8_t* bytes,size_t size);
  size_t encode(uint8_t* bytes,size_t capacity)const;
  static constexpr size_t kStorageSize=16384;
 private:
  struct Window {
    bool active=false,confirmed=true;
    int64_t first_utc=0,last_utc=0;uint32_t n=0;
    double first_c=0,last_c=0,sum_c=0;
    uint64_t first_runtime=0,last_runtime=0,first_starts=0,last_starts=0;
  } window_{};
  EnergyData data_{};
  std::array<ExternalEnergyValue,3> inputs_{};
  bool initialized_=false,connected_=false,previous_pump_=false,previous_eligible_=false;
  int previous_band_=-1;
  uint64_t last_ms_=0,quiet_until_=0,last_owner_runtime_=0,last_owner_starts_=0;
  uint32_t coverage_remainder_ms_=0;
  int64_t last_wall_=0,last_sample_utc_=0,last_proxy_utc_=0,observed_heating_start_=0;
  bool heating_known_=false,heating_active_=false;
  const char* collection_status_="WAITING_FOR_INPUT";
  const char* gate(uint64_t now,EnergyClock clock)const;
  bool addSegment(const CoolingSegment& segment);
  void finishWindow();
  void addSample(EnergyClock clock,uint64_t runtime,uint64_t starts);
  void addTotals(EnergyClock clock,const EnergyAggregate& delta);
};
}
