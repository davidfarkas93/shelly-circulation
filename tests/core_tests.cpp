#include "ControllerCore.h"
#include "ControllerPersistence.h"
#include "LocalButton.h"
#include "MqttFaultAck.h"
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>

using namespace circulation;
#define CHECK(condition) do { if (!(condition)) throw std::runtime_error(std::string(__func__)+":"+std::to_string(__LINE__)+" " #condition); } while (false)
struct Rig {
  CirculationController controller;
  Inputs input;
  uint64_t now = 0;
  float supply = 50, returned = 25;
  bool fresh = true;
  Rig() { input.hardware_commissioned=true; step(0); }
  const Snapshot& step(uint64_t time) {
    now=time;
    if (fresh) {
      input.temperatures={{supply,now,1,SensorError::None},{returned,now,1,SensorError::None}};
      input.diagnostic_temperatures=input.temperatures;
    }
    const auto& result=controller.tick(now,input);
    input.request={};
    return result;
  }
  const Snapshot& request(uint64_t time, DemandSource source=DemandSource::Manual) {
    input.request={source,time,time+5000,time+1}; return step(time);
  }
  const Snapshot& start() { return request(30000); }
};
void normal_cycle_without_network() {
  Rig r; CHECK(!r.controller.snapshot().pump_running); CHECK(r.start().pump_running);
  r.returned=45; CHECK(r.step(35000).pump_running); CHECK(r.step(44999).pump_running);
  auto result=r.step(45000); CHECK(!result.pump_running); CHECK(result.state==State::Ready);
  CHECK(result.last_stop==Reason::TargetReached); CHECK(result.last_cycle_ms==15000);
  CHECK(result.average_warmup_ms==15000); CHECK(result.counters.successful_cycles==1);
  CHECK(result.counters.runtime_total_ms==15000);
}
void stability_and_minimum_run() {
  Rig r; r.start(); r.returned=45; r.step(31000); r.returned=25; r.step(39000);
  r.returned=45; CHECK(r.step(40000).pump_running); CHECK(r.step(49999).pump_running);
  CHECK(!r.step(50000).pump_running);
}
void timeout_is_latched_and_does_not_train_warmup() {
  Rig r; r.start(); CHECK(r.step(209999).pump_running);
  auto s=r.step(210000); CHECK(!s.pump_running); CHECK(s.fault==Reason::MaxRuntime);
  CHECK(s.counters.timeout_cycles==1); CHECK(s.counters.warmup_count==0);
  CHECK(!r.request(240000).pump_running); CHECK(r.controller.acknowledge(240000));
  CHECK(r.request(240001).pump_running);
}
void mqtt_ack_only_clears_an_eligible_runtime_latch() {
  Rig runtime;
  CHECK(!runtime.controller.acknowledgeMaxRuntime(30000));
  CHECK(runtime.start().pump_running);
  CHECK(!runtime.controller.acknowledgeMaxRuntime(31000));
  CHECK(runtime.step(210000).fault==Reason::MaxRuntime);
  CHECK(!runtime.controller.acknowledgeMaxRuntime(239999));
  CHECK(runtime.controller.acknowledgeMaxRuntime(240000));
  CHECK(runtime.controller.snapshot().fault==Reason::NoDemand);
  CHECK(!runtime.controller.snapshot().pump_running);
  CHECK(!runtime.controller.acknowledgeMaxRuntime(240001));

  Rig hot;
  hot.start();
  hot.supply=85;
  CHECK(hot.step(31000).fault==Reason::OverTemperature);
  CHECK(!hot.controller.acknowledgeMaxRuntime(61000));
  CHECK(hot.controller.snapshot().fault==Reason::OverTemperature);

  constexpr int64_t now=1798040000;
  CHECK(freshFaultAck(now-10,true,now));
  CHECK(!freshFaultAck(now-11,true,now));
  CHECK(freshFaultAck(now+2,true,now));
  CHECK(!freshFaultAck(now+3,true,now));
  CHECK(!freshFaultAck(now,false,now));
}
void max_limit_beats_min_run_and_target() {
  Rig r; Config config; config.min_run_ms=15000; config.max_run_ms=15000; CHECK(r.controller.configure(config));
  r.start(); r.returned=45; r.step(35000); auto s=r.step(45000);
  CHECK(s.last_stop==Reason::MaxRuntime); CHECK(s.counters.successful_cycles==0);
}
void sensor_loss_stops_before_minimum_run() {
  Rig r; r.start(); r.fresh=false; r.input.temperatures.returned.error=SensorError::Crc;
  auto s=r.step(31000); CHECK(!s.pump_running); CHECK(s.state==State::Fault); CHECK(s.last_stop==Reason::Sensors);
  r.fresh=true; CHECK(r.step(32000).state==State::Fault); CHECK(r.step(41999).state==State::Fault);
  CHECK(r.step(42000).state==State::Cooldown);
}
void stale_and_nan_temperatures() {
  Rig r; r.start(); r.fresh=false; CHECK(r.step(60000).pump_running);
  CHECK(!r.step(60001).pump_running);
  Rig bad; bad.supply=std::numeric_limits<float>::quiet_NaN(); CHECK(!bad.request(30000).pump_running);
}
void sensor_validation_and_frozen_conversion() {
  TemperatureService service;
  service.submit(true,50,1,100,true,true,false);
  service.submit(false,40,1,100,true,true,false);
  CHECK(service.snapshot(100,30000).supply.valid(100,30000));
  service.submit(true,50,1,30000,true,true,false);  // same cached conversion
  CHECK(service.snapshot(30101,30000).supply.error==SensorError::Stale);
  service.submit(true,50,2,31000,false,true,false); CHECK(service.snapshot(31000,30000).supply.error==SensorError::Crc);
  service.submit(true,85,3,32000,true,true,true); CHECK(service.snapshot(32000,30000).supply.error==SensorError::PowerOn);
  service.submit(true,85,4,33000,true,true,false); CHECK(service.snapshot(33000,30000).supply.error==SensorError::None);
  service.submit(true,-127,5,34000,true,true,false); CHECK(service.snapshot(34000,30000).supply.error==SensorError::Range);
  service.submit(true,50,6,35000,true,false,false); CHECK(service.snapshot(35000,30000).supply.error==SensorError::Conversion);
}
void warm_loop_blocks_manual_and_external() {
  Rig r; r.returned=45; CHECK(!r.request(30000).pump_running);
  CHECK(r.controller.snapshot().reason==Reason::WarmLoop);
  CHECK(!r.request(40000,DemandSource::ExternalImmediate).pump_running);
  CHECK(r.controller.snapshot().counters.blocked_ready==2);
}
void cooldown_manual_override_and_technical_floor() {
  Rig r; r.start(); r.returned=45; r.step(35000); r.step(45000); r.returned=25;
  CHECK(!r.request(50000).pump_running); CHECK(r.controller.snapshot().reason==Reason::TechnicalInterval);
  CHECK(!r.request(75000,DemandSource::ExternalImmediate).pump_running);
  CHECK(r.controller.snapshot().reason==Reason::Cooldown); CHECK(r.request(75001).pump_running);
}
void ready_hysteresis_has_bounded_memory() {
  Rig r; r.start(); r.returned=45; r.step(35000); r.step(45000);
  r.supply=43; r.returned=37; CHECK(!r.request(100000).pump_running);
  CHECK(r.controller.snapshot().reason==Reason::WarmLoop);
  CHECK(r.request(645001).pump_running);  // memory expires; 37 C fails strict readiness
}
void cold_supply_and_explicit_manual_exception() {
  Rig r; r.supply=30; CHECK(r.request(30000).pump_running); CHECK(r.controller.snapshot().priming);
  Rig external; external.supply=30; CHECK(external.request(30000,DemandSource::ExternalImmediate).priming);
  Rig legacy; legacy.supply=30; Config c; c.manual_allow_cold=true;
  CHECK(legacy.controller.configure(c)); CHECK(legacy.request(30000).pump_running);
  CHECK(!legacy.controller.snapshot().priming);
}
void hard_inhibit_expires_and_overrides_manual() {
  Rig r; r.input.context.hard_inhibit=true; r.input.context.expires_ms=40000;
  CHECK(!r.request(30000).pump_running); CHECK(r.request(40000).pump_running);
  r.input.context.expires_ms=50000; CHECK(!r.step(40001).pump_running); CHECK(r.controller.snapshot().last_stop==Reason::HardInhibit);
}
void soft_context_does_not_block_local_manual() {
  for (auto mode:{Mode::Normal,Mode::Sleep,Mode::Vacation}) {
    Rig r; r.input.context={Occupancy::Away,mode,false,100000};
    CHECK(!r.request(30000,DemandSource::ExternalImmediate).pump_running);
    CHECK(r.controller.snapshot().reason==Reason::SoftInhibit); CHECK(r.request(30001).pump_running);
  }
}
void degraded_modes_are_opt_in_and_bounded() {
  Rig r; r.fresh=false; r.input.temperatures={}; CHECK(!r.request(30000).pump_running);
  Config c; c.allow_no_sensor_manual=true; CHECK(r.controller.configure(c)); CHECK(r.request(31000).pump_running);
  CHECK(r.controller.snapshot().degraded); CHECK(!r.step(61000).pump_running);
  Rig one; one.fresh=false; one.input.temperatures.supply={50,30000,1,SensorError::None};
  c={}; c.allow_single_sensor_manual=true; CHECK(one.controller.configure(c)); CHECK(one.request(30000).pump_running);
  Rig automatic; automatic.fresh=false; automatic.input.temperatures={}; c.allow_no_sensor_manual=true;
  automatic.controller.configure(c); CHECK(!automatic.request(30000,DemandSource::ExternalImmediate).pump_running);
}
void over_temperature_latches_immediately() {
  Rig r; r.start(); r.supply=76; auto s=r.step(30001);
  CHECK(!s.pump_running); CHECK(s.fault==Reason::OverTemperature);
  r.supply=50; CHECK(!r.request(90000).pump_running);
}
void new_request_cannot_silently_degrade_an_active_normal_cycle() {
  Rig r; Config c; c.allow_single_sensor_manual=true; CHECK(r.controller.configure(c));
  r.start(); r.fresh=false; r.input.temperatures.returned.error=SensorError::Crc;
  CHECK(!r.request(31000).pump_running);
  CHECK(r.controller.snapshot().last_stop==Reason::Sensors);
}
void config_and_automation_switches_do_not_bypass_safety() {
  Rig r; Config c; c.automatic_enabled=false; CHECK(r.controller.configure(c));
  CHECK(!r.request(30000,DemandSource::ExternalImmediate).pump_running);
  CHECK(r.request(30001).pump_running); CHECK(!r.controller.configure(Config{}));
  Rig expired; expired.input.request={DemandSource::Manual,10000,20000,1}; CHECK(!expired.step(30000).pump_running);
  Config bad; bad.target_delta_c=std::numeric_limits<float>::quiet_NaN();
  CirculationController invalid(bad); Inputs input; input.hardware_commissioned=true;
  CHECK(invalid.tick(0,input).fault==Reason::ConfigInvalid);
}
void boot_hardware_and_maintenance_guards() {
  Rig r; r.input.hardware_commissioned=false; CHECK(!r.request(30000).pump_running);
  CHECK(r.controller.snapshot().reason==Reason::HardwareUncommissioned);
  r.input.hardware_commissioned=true; r.input.maintenance=true; CHECK(!r.request(31000).pump_running);
  r.input.maintenance=false; CHECK(r.request(32000).pump_running); r.input.maintenance=true;
  CHECK(!r.step(32001).pump_running);
}
void monotonic_64_bit_clock_and_backwards_fault() {
  Rig r; CHECK(r.request((uint64_t(1)<<32)+30000).pump_running);
  CHECK(!r.step((uint64_t(1)<<32)+210000).pump_running);
  Rig back; back.start(); CHECK(!back.step(100).pump_running);
  CHECK(back.controller.snapshot().fault==Reason::ClockFault); CHECK(!back.controller.acknowledge(100000));
}
void demand_dedup_retained_ttl_and_spam() {
  DemandInputs d;
  CHECK(d.submit(DemandSource::Manual,1,5000,0,true)==SubmitResult::Invalid);
  CHECK(d.submit(DemandSource::Manual,1,5000,0)==SubmitResult::Accepted);
  CHECK(d.submit(DemandSource::Manual,1,5000,1)==SubmitResult::Duplicate);
  CHECK(d.take(5000).source==DemandSource::None);
  CHECK(d.submit(DemandSource::Manual,1,5000,10000)==SubmitResult::Duplicate);
  for(uint64_t id=2;id<=32;++id) { CHECK(d.submit(DemandSource::Manual,id,5000,10000)==SubmitResult::Accepted); d.take(10000); }
  CHECK(d.submit(DemandSource::Manual,1000,5000,10000)==SubmitResult::Busy);
  CHECK(d.submit(DemandSource::Manual,1,5000,600000)==SubmitResult::Accepted);
  CHECK(d.take(600000).live(600000)); CHECK(!d.take(600000).live(600000));
}
void prediction_cannot_self_train_or_start_in_v1() {
  Rig r; CHECK(!r.request(30000,DemandSource::Predicted).pump_running);
  CHECK(r.controller.snapshot().reason==Reason::PredictionDisabled);
  CHECK(r.controller.snapshot().counters.warmup_count==0);
  CHECK(!r.request(31000,DemandSource::Hint).pump_running);
}
void configuration_and_record_integrity() {
  Config c; CHECK(validConfig(c)); c.max_run_ms=kHardMaxRunMs+1; CHECK(!validConfig(c)); c={};
  auto record=encodeConfig(c); Config restored; restored.target_delta_c=12;
  CHECK(record.size==96); CHECK(decodeConfig(record.bytes.data(),record.size,restored)); CHECK(restored.target_delta_c==6);
  for(size_t i=0;i<record.size;++i) {
    auto corrupt=record; corrupt.bytes[i]^=0x01;
    CHECK(!decodeConfig(corrupt.bytes.data(),corrupt.size,restored));
  }
  for(size_t size=0;size<record.size;++size) CHECK(!decodeConfig(record.bytes.data(),size,restored));
  Counters counters; counters.runtime_total_ms=uint64_t(1)<<40; counters.warmup_ms[0]=12345; counters.warmup_count=1; counters.warmup_cursor=1;
  record=encodeCounters(counters); Counters loaded; CHECK(record.size==188);
  CHECK(decodeCounters(record.bytes.data(),record.size,loaded)); CHECK(loaded.runtime_total_ms==counters.runtime_total_ms);
  CirculationController controller; controller.restoreCounters(loaded); CHECK(controller.snapshot().average_warmup_ms==12345);
  record.bytes[4]=4; CHECK(!decodeCounters(record.bytes.data(),record.size,loaded));
}
void flash_wear_rate_limit() {
  WriteLimiter limiter(300000); unsigned writes=0;
  for(uint64_t time=0;time<86400000;time+=100) if(limiter.due(time,true)) { limiter.committed(time); ++writes; }
  CHECK(writes==288); CHECK(!limiter.due(86400000,false));
}
void randomized_safety_invariants() {
  std::mt19937 generator(12345);
  Rig r; uint64_t now=0;
  for(int i=0;i<100000;++i) {
    now+=generator()%2000;
    r.supply=30+float(generator()%400)/10; r.returned=20+float(generator()%400)/10;
    r.input.maintenance=generator()%100==0;
    r.input.hardware_commissioned=generator()%100!=0;
    r.input.context={Occupancy::Home,Mode::Normal,generator()%50==0,now+10000};
    if(generator()%10==0) r.input.request={DemandSource::Manual,now,now+1000,now+1};
    auto s=r.step(now);
    CHECK(!s.pump_running || s.state==State::Circulating);
    CHECK(!s.pump_running || (r.input.hardware_commissioned && !r.input.maintenance && !r.input.context.hard_inhibit));
    CHECK(s.counters.warmup_count<=20);
    if(s.fault==Reason::MaxRuntime) r.controller.acknowledge(now);
  }
}
void diagnostic_test_is_bounded_and_does_not_train() {
  Rig r; r.input.hardware_commissioned=false; r.returned=45;
  CHECK(r.request(30000,DemandSource::DiagnosticTest).pump_running);
  CHECK(r.controller.snapshot().diagnostic_running);
  CHECK(r.request(50000,DemandSource::DiagnosticTest).pump_running);  // Must not extend deadline.
  auto s=r.step(60000); CHECK(!s.pump_running); CHECK(!s.diagnostic_running);
  CHECK(s.last_stop==Reason::DiagnosticComplete); CHECK(s.counters.timeout_cycles==0);
  CHECK(s.counters.warmup_count==0); CHECK(!r.step(90000).pump_running);
  CHECK(!r.request(90001).pump_running);  // Normal commissioning gate remains closed.
}
void diagnostic_test_respects_sensors_inhibit_and_immediate_stop() {
  Rig bad; bad.input.hardware_commissioned=false; bad.fresh=false; bad.input.diagnostic_temperatures={};
  CHECK(!bad.request(30000,DemandSource::DiagnosticTest).pump_running);
  Rig inhibited; inhibited.input.hardware_commissioned=false;
  inhibited.input.context={Occupancy::Home,Mode::Normal,true,100000};
  CHECK(!inhibited.request(30000,DemandSource::DiagnosticTest).pump_running);
  Rig stopped; stopped.input.hardware_commissioned=false; stopped.request(30000,DemandSource::DiagnosticTest);
  stopped.input.diagnostic_stop=true; CHECK(!stopped.step(30001).pump_running);
  CHECK(stopped.controller.snapshot().last_stop==Reason::DiagnosticStopped);
  Rig hot; hot.supply=76; CHECK(!hot.request(30000,DemandSource::DiagnosticTest).pump_running);
}
void operation_disable_and_operator_stop_override_minimum_run() {
  Rig disabled; disabled.start(); disabled.input.operation_enabled=false;
  CHECK(!disabled.step(30001).pump_running);
  CHECK(disabled.controller.snapshot().reason==Reason::ControllerDisabled);
  CHECK(disabled.controller.snapshot().fault==Reason::NoDemand);
  CHECK(!disabled.request(100000).pump_running);
  disabled.input.operation_enabled=true; CHECK(disabled.request(100001).pump_running);
  Rig stopped; stopped.start(); stopped.input.operator_stop=true;
  CHECK(!stopped.step(30001).pump_running); CHECK(stopped.controller.snapshot().last_stop==Reason::ManualStop);
  CHECK(stopped.controller.snapshot().counters.warmup_count==0);
}
void enable_record_is_versioned_and_crc_protected() {
  for(bool enabled:{false,true}) {
    auto record=encodeEnabled(enabled); bool loaded=!enabled;
    CHECK(record.size==16); CHECK(decodeEnabled(record.bytes.data(),record.size,loaded)); CHECK(loaded==enabled);
    for(size_t i=0;i<record.size;++i) { auto bad=record; bad.bytes[i]^=1; CHECK(!decodeEnabled(bad.bytes.data(),bad.size,loaded)); }
    for(size_t size=0;size<record.size;++size) CHECK(!decodeEnabled(record.bytes.data(),size,loaded));
  }
}
void local_button_does_not_request_on_boot_or_bounce() {
  LocalButton held;
  CHECK(held.update(true,0)==ButtonEvent::None);
  CHECK(held.update(true,4000)==ButtonEvent::None);
  CHECK(held.update(false,4100)==ButtonEvent::None); CHECK(held.update(false,4150)==ButtonEvent::None);
  CHECK(held.update(true,5000)==ButtonEvent::None); CHECK(held.update(true,5050)==ButtonEvent::None);
  CHECK(held.update(false,5200)==ButtonEvent::None); CHECK(held.update(false,5250)==ButtonEvent::Request);
  CHECK(held.update(false,6000)==ButtonEvent::None);
  LocalButton bounce; bounce.update(false,0); bounce.update(false,50);
  bounce.update(true,100); bounce.update(false,120);
  CHECK(bounce.update(false,200)==ButtonEvent::None);
}
void local_button_long_hold_stops_once_and_does_not_request() {
  LocalButton button; button.update(false,0); button.update(false,50);
  button.update(true,100); button.update(true,150);
  CHECK(button.update(true,3149)==ButtonEvent::None);
  CHECK(button.update(true,3150)==ButtonEvent::Stop);
  CHECK(button.update(true,5000)==ButtonEvent::None);
  button.update(false,6000); CHECK(button.update(false,6050)==ButtonEvent::None);
}
void local_button_can_drive_a_complete_cycle_without_network() {
  Rig r; LocalButton button; button.update(false,0); button.update(false,50);
  button.update(true,30000); button.update(true,30050); button.update(false,30200);
  CHECK(button.update(false,30250)==ButtonEvent::Request);
  CHECK(r.request(30250).pump_running); r.returned=45; r.step(35000);
  CHECK(!r.step(45250).pump_running); CHECK(r.controller.snapshot().last_stop==Reason::TargetReached);
}
void calibrated_longer_cycle_still_has_an_absolute_limit() {
  Rig r; Config config; config.max_run_ms=360000; CHECK(r.controller.configure(config));
  r.start(); CHECK(r.step(389999).pump_running);
  CHECK(!r.step(390000).pump_running); CHECK(r.controller.snapshot().last_stop==Reason::MaxRuntime);
  CHECK(r.controller.snapshot().last_cycle_ms==360000);
  Counters counters; counters.warmup_ms[0]=300000; counters.warmup_count=1; counters.warmup_cursor=1;
  auto record=encodeCounters(counters); Counters restored;
  CHECK(decodeCounters(record.bytes.data(),record.size,restored)); CHECK(restored.warmup_ms[0]==300000);
}
void readiness_reports_real_timers_without_starting_pump() {
  Rig r;
  auto initial=r.controller.readiness(0,r.input);CHECK(initial.technical_remaining_ms==30000);CHECK(initial.manual_block==Reason::TechnicalInterval);
  CHECK(!r.controller.snapshot().pump_running);CHECK(r.controller.snapshot().counters.starts_total==0);
  r.step(30000);CHECK(r.controller.readiness(r.now,r.input).manual_block==Reason::NoDemand);
  r.supply=32;r.step(31000);CHECK(r.controller.readiness(r.now,r.input).manual_block==Reason::NoDemand);
  CHECK(r.controller.readiness(r.now,r.input).start_source==StartSource::Priming);
  r.supply=50;r.returned=45;r.step(32000);CHECK(r.controller.readiness(r.now,r.input).manual_block==Reason::WarmLoop);
  CHECK(r.controller.readiness(r.now,r.input).warm_loop);
}
void readiness_distinguishes_manual_and_automatic_cooldown() {
  Rig r;r.start();auto running=r.controller.readiness(r.now,r.input);
  CHECK(running.manual_block==Reason::Busy);CHECK(running.cycle_elapsed_ms==0);CHECK(running.run_remaining_ms==180000);
  r.returned=45;r.step(35000);r.step(45000);r.returned=25;r.step(50000);
  auto cooling=r.controller.readiness(r.now,r.input);CHECK(cooling.technical_remaining_ms==25000);CHECK(cooling.automatic_remaining_ms==595000);CHECK(cooling.manual_block==Reason::TechnicalInterval);
  r.step(75000);auto ready=r.controller.readiness(r.now,r.input);
  CHECK(ready.manual_block==Reason::NoDemand);CHECK(ready.technical_remaining_ms==0);CHECK(ready.automatic_remaining_ms==570000);
  CHECK(!r.controller.snapshot().pump_running);CHECK(r.request(75001).pump_running);
}
void readiness_fault_and_recovery_have_no_scheduled_start() {
  Rig r;r.start();r.fresh=false;r.input.temperatures.returned.error=SensorError::Crc;r.step(31000);
  CHECK(r.controller.readiness(r.now,r.input).manual_block==Reason::Sensors);
  r.fresh=true;r.step(32000);CHECK(r.controller.readiness(r.now,r.input).recovery_remaining_ms==10000);
  r.step(42000);CHECK(r.controller.readiness(r.now,r.input).manual_block==Reason::TechnicalInterval);
  Rig timeout;timeout.start();timeout.step(210000);auto fault=timeout.controller.readiness(timeout.now,timeout.input);
  CHECK(fault.manual_block==Reason::MaxRuntime);CHECK(fault.fault_latched);
  Rig disabled;disabled.input.operation_enabled=false;disabled.step(30000);
  CHECK(disabled.controller.readiness(disabled.now,disabled.input).manual_block==Reason::ControllerDisabled);
}

void tank_context_removes_cold_pipe_dependency_but_never_creates_demand() {
  Rig r;r.supply=30;r.input.tank={53,30000,330000};
  CHECK(!r.step(30000).pump_running);
  CHECK(r.controller.readiness(r.now,r.input).start_source==StartSource::Tank);
  CHECK(r.request(30001).pump_running);CHECK(!r.controller.snapshot().priming);
  r.input.tank={}; // MQTT loss during a bounded normal cycle is not a stop command.
  CHECK(r.step(31000).pump_running);r.supply=49;r.returned=44;r.step(40000);
  CHECK(!r.step(50000).pump_running);CHECK(r.controller.snapshot().last_stop==Reason::TargetReached);
  Rig cold;cold.input.tank={35,30000,330000};
  CHECK(!cold.request(30000).pump_running);CHECK(cold.controller.snapshot().reason==Reason::TankCold);
  CHECK(cold.controller.readiness(cold.now,cold.input).manual_block==Reason::TankCold);
  CHECK(!cold.request(31000,DemandSource::ExternalImmediate).pump_running);
}
void tank_never_reduces_normal_comfort() {
  Rig r;
  r.input.tank={40,0,120000};
  r.supply=40;
  r.returned=34;
  CHECK(r.start().pump_running);
  CHECK(r.controller.readiness(r.now,r.input).effective_return_min_c==38);
  CHECK(r.step(55000).pump_running);
  r.returned=38;
  r.supply=44;
  r.step(56000);
  CHECK(r.step(65999).pump_running);
  CHECK(r.step(66000).last_stop==Reason::TargetReached);
  r.returned=36;
  CHECK(r.step(67000).state==State::Ready);
  r.returned=35;
  CHECK(r.step(68000).state==State::Cooldown);
}

struct ThermalRig : Rig {
  explicit ThermalRig(bool active=true, uint32_t limit=600000) {
    Config cfg;
    cfg.thermal_control=active;
    cfg.predictive_enabled=true;
    cfg.max_run_ms=limit;
    CHECK(controller.configure(cfg));
    input.comfort_window_open=true;
    supply=40;
  }
  uint64_t start_ms=0;
  void begin(DemandSource source=DemandSource::Predicted,float initial=33) {
    start_ms=now ? now+600000 : 30000;
    input.tank={40,start_ms,start_ms+300000};
    returned=initial;
    CHECK(request(start_ms,source).pump_running);
  }
  const Snapshot& sample(unsigned seconds,float temp=35) {
    returned=temp;
    if(seconds==300)input.tank={40,start_ms+300000,start_ms+600000};
    return step(start_ms+seconds*1000);
  }
  void through(unsigned seconds,float temp=35) {
    for(unsigned t=10;t<=seconds;t+=10)CHECK(sample(t,temp).pump_running);
  }
};

void thermal_upgrade_defaults_to_observation() {
  // Synthetic v3 configuration with predictive starts already enabled.
  const uint8_t legacy[]={67,82,73,67,3,0,0,0,152,58,0,0,192,39,9,0,192,39,9,0,48,117,0,0,16,39,0,0,48,117,0,0,192,39,9,0,16,39,0,0,48,117,0,0,0,0,32,66,0,0,192,64,0,0,24,66,0,0,0,64,0,0,150,66,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,96,234,0,0,1,0,0,0,124,255,141,234};
  Config cfg;
  cfg.thermal_control=true;
  CHECK(decodeConfig(legacy,sizeof(legacy),cfg));
  CHECK(cfg.predictive_enabled && cfg.max_run_ms==600000 && !cfg.thermal_control);
  CHECK(!Config{}.thermal_control);
}

void thermal_minute_and_stability_boundaries() {
  ThermalLimit detector;
  float trend=0;
  detector.begin(33);
  for(unsigned ms=2000;ms<450000;ms+=2000)
    CHECK(!detector.update(ms,38,35,true,false,trend));
  CHECK(!detector.update(450000,38,35.5f,true,false,trend));
  CHECK(trend==0.5f);
  CHECK(!detector.update(479999,38,35.5f,true,false,trend));
  CHECK(detector.update(480000,38,35.5f,true,false,trend));
  CHECK(!detector.update(480001,37,35.5f,true,false,trend));
  CHECK(!detector.update(490000,38,35.5f,true,false,trend));
  CHECK(!detector.update(510000,38,35,true,false,trend));
  CHECK(trend==-0.5f);
  CHECK(detector.update(520000,38,35,true,false,trend));
  CHECK(!detector.update(560000,38,35,true,false,trend));
  CHECK(std::isnan(trend));

  detector.begin(33);
  for(unsigned ms=10000;ms<=400000;ms+=10000)
    CHECK(!detector.update(ms,38,35,true,false,trend));
  CHECK(!detector.update(420000,38,36,true,false,trend));
  CHECK(!detector.update(440000,38,36,true,false,trend));
  CHECK(!detector.update(470000,38,36,true,false,trend));
  CHECK(trend==0.5f); // Interpolated baseline at 410 s.
  CHECK(!detector.update(480000,38,36,true,false,trend));
  CHECK(!detector.update(490000,38,36,false,false,trend));
  CHECK(!detector.update(500000,38,36,true,false,trend));
  CHECK(!detector.update(520000,38,36,true,false,trend));
  CHECK(detector.update(530000,38,36,true,false,trend));
}

void thermal_synthetic_replay() {
  // Synthetic 10 s traces matching the three reported decision times.
  for(bool active:{false,true}) {
    ThermalRig r(active);
    for(unsigned expected:{480,480,520}) {
      r.begin();
      for(unsigned t=10;t<expected;t+=10) {
        const auto& s=r.sample(t,expected==520 && t<430 ? 34 : 35);
        CHECK(s.pump_running && !s.thermal_proposal_ms);
      }
      auto decision=r.sample(expected);
      CHECK(decision.return_trend_c==0);
      if(active) {
        CHECK(decision.last_stop==Reason::ThermalLimitReached);
        CHECK(decision.state==State::Cooldown && !decision.pump_running);
        CHECK(decision.last_cycle_ms==expected*1000 && !decision.thermal_proposal_ms);
        CHECK(decision.counters.timeout_cycles==0 && decision.fault==Reason::NoDemand);
        CHECK(decision.thermalWarning()==(expected==520));
      } else {
        CHECK(decision.pump_running && decision.thermal_proposal_ms==expected*1000);
        for(unsigned t=expected+10;t<600;t+=10)CHECK(r.sample(t).thermal_proposal_ms==expected*1000);
        auto end=r.sample(600);
        CHECK(end.last_stop==Reason::MaxRuntime && end.thermal_proposal_ms==expected*1000);
        CHECK((end.fault==Reason::MaxRuntime)==(expected==520));
        CHECK(!end.thermalWarning());
      }
    }
    auto counts=r.controller.snapshot().counters;
    CHECK(!counts.successful_cycles && !counts.warmup_count);
    CHECK(counts.thermal_cycles==(active?3:0) && counts.thermal_proposals==(active?0:3));
    if(active) {
      r.begin();
      r.sample(10,38);
      auto success=r.sample(20,38);
      CHECK(success.last_stop==Reason::TargetReached && !success.thermal_streak);
    }
  }
}

void thermal_guards_and_priority() {
  for(auto source:{DemandSource::Manual,DemandSource::ExternalImmediate}) {
    ThermalRig r;
    r.begin(source);
    r.through(590);
    CHECK(r.sample(600).last_stop==Reason::MaxRuntime);
  }
  ThermalRig short_run(true,540000);
  short_run.begin();
  short_run.through(530);
  CHECK(short_run.sample(540).last_stop==Reason::MaxRuntime);
  for(unsigned test=0;test<9;++test) {
    ThermalRig r;
    r.begin(DemandSource::Predicted,test==0?33.1f:33);
    r.through(470);
    float temp=35;
    switch(test) {
      case 0: break; // less than 2 C rise
      case 1: r.supply=37.9f;break;
      case 2: r.supply=40.1f;break;
      case 3: temp=34.9f;r.supply=39;break;
      case 4: r.input.tank.c=39.9f;break;
      case 5: r.input.tank.valid_until_ms=r.start_ms+480000;break;
      case 6: temp=35.6f;break;
      case 7: r.input.operator_stop=true;break;
      case 8: r.fresh=false;r.input.temperatures.returned.error=SensorError::Crc;break;
    }
    auto s=r.sample(480,temp);
    if(test==7)CHECK(s.last_stop==Reason::ManualStop);
    else if(test==8)CHECK(s.last_stop==Reason::Sensors);
    else CHECK(s.pump_running);
    CHECK(!s.counters.thermal_cycles);
  }
  ThermalRig rising;
  rising.begin();
  rising.through(440,37.5f);
  for(unsigned t=450;t<=480;t+=10)CHECK(rising.sample(t,37.75f).pump_running);
  CHECK(rising.sample(490,38).pump_running);
  CHECK(rising.sample(500,38).last_stop==Reason::TargetReached);

  ThermalRig cached;
  cached.begin();
  cached.through(470);
  cached.fresh=false;
  CHECK(cached.sample(480).pump_running);
  cached.fresh=true;
  CHECK(cached.sample(490).last_stop==Reason::ThermalLimitReached);

  ThermalRig observe(false);
  observe.begin();
  observe.through(480);
  CHECK(observe.sample(490,38).pump_running);
  auto success=observe.sample(500,38);
  CHECK(success.last_stop==Reason::TargetReached && success.thermal_proposal_ms==480000);
  CHECK(success.counters.successful_cycles==1 && success.counters.thermal_proposals==1);
}
void unusable_tank_context_falls_back_without_renewing_expiry() {
  for(auto t:{TankTemperature{53,0,30000},TankTemperature{53,30001,330000},
              TankTemperature{std::numeric_limits<float>::quiet_NaN(),0,330000},TankTemperature{91,0,330000},TankTemperature{}}) {
    Rig r;r.supply=30;r.input.tank=t;CHECK(r.request(30000).priming);
  }
  Rig r;r.supply=30;r.input.tank={53,10000,31000};r.step(30000);
  CHECK(r.controller.readiness(r.now,r.input).start_source==StartSource::Tank);
  r.step(31000);CHECK(r.controller.readiness(r.now,r.input).start_source==StartSource::Priming);
  CHECK(!r.controller.snapshot().pump_running);
}
void priming_success_stability_and_original_absolute_deadline() {
  Rig r;r.supply=30;CHECK(r.start().priming);r.supply=42;
  r.step(40000);r.supply=39;r.step(45000);r.supply=42;
  CHECK(r.step(50000).priming);CHECK(r.step(59999).priming);
  CHECK(!r.step(60000).priming);CHECK(r.controller.snapshot().pump_running);
  CHECK(r.controller.snapshot().last_start==Reason::Manual);
  CHECK(r.controller.readiness(r.now,r.input).run_remaining_ms==150000);
  CHECK(r.step(209999).pump_running);CHECK(!r.step(210000).pump_running);
  CHECK(r.controller.snapshot().last_stop==Reason::MaxRuntime);
}
void priming_can_complete_a_local_cycle_and_only_then_train_warmup() {
  Rig r;r.supply=30;CHECK(r.start().priming);r.supply=48;r.returned=43;
  CHECK(r.step(40000).priming);CHECK(r.step(50000).pump_running);
  CHECK(!r.controller.snapshot().priming);CHECK(r.controller.snapshot().counters.successful_cycles==0);
  CHECK(r.step(59999).pump_running);CHECK(!r.step(60000).pump_running);
  CHECK(r.controller.snapshot().last_stop==Reason::TargetReached);
  CHECK(r.controller.snapshot().average_warmup_ms==30000);
  CHECK(r.controller.snapshot().counters.successful_cycles==1);
  CHECK(r.controller.snapshot().counters.runtime_total_ms==30000);
  Rig local;local.input.tank={30,0,30000};CHECK(local.start().pump_running);
  CHECK(!local.controller.snapshot().priming); // Expired cold tank is not an indefinite inhibit.
}
void priming_timeout_blocks_manual_spam_without_fault_or_learning() {
  Rig r;r.supply=30;CHECK(r.start().priming);
  CHECK(r.request(89999).priming); // New requests do not move the probe deadline.
  CHECK(!r.step(90000).pump_running);CHECK(!r.controller.snapshot().priming);
  CHECK(r.controller.snapshot().last_stop==Reason::PrimingTimeout);
  CHECK(r.controller.snapshot().fault==Reason::NoDemand);
  CHECK(r.controller.snapshot().counters.warmup_count==0);
  CHECK(r.controller.snapshot().counters.timeout_cycles==0);
  r.supply=50;r.step(120000);auto ready=r.controller.readiness(r.now,r.input);
  CHECK(ready.manual_block==Reason::PrimingCooldown);CHECK(ready.priming_retry_remaining_ms==570000);
  CHECK(!r.request(120001).pump_running);CHECK(!r.request(689999).pump_running);
  CHECK(!r.step(690000).pump_running);CHECK(r.request(690001).pump_running);
}
void priming_requires_new_local_measurement_and_ignores_later_tank_updates() {
  Rig r;r.supply=30;r.start();r.fresh=false;
  // A cached pre-start sample cannot confirm priming, even if it claims to be hot.
  r.input.temperatures.supply={50,30000,1,SensorError::None};
  r.input.temperatures.returned={25,30000,1,SensorError::None};
  CHECK(r.step(40000).priming);CHECK(r.step(50000).priming);
  r.fresh=true;r.supply=30;r.input.tank={53,50001,350000};
  CHECK(r.step(50001).priming);CHECK(!r.step(90000).pump_running);
  CHECK(r.controller.snapshot().last_stop==Reason::PrimingTimeout);
}
void priming_safety_and_max_runtime_take_precedence() {
  Rig sensor;sensor.supply=30;sensor.start();sensor.fresh=false;
  sensor.input.temperatures.returned.error=SensorError::Crc;
  CHECK(!sensor.step(30001).pump_running);CHECK(sensor.controller.snapshot().last_stop==Reason::Sensors);
  Rig inhibit;inhibit.supply=30;inhibit.start();inhibit.input.context={Occupancy::Home,Mode::Normal,true,100000};
  CHECK(!inhibit.step(30001).pump_running);CHECK(inhibit.controller.snapshot().last_stop==Reason::HardInhibit);
  Rig hot;hot.supply=30;hot.start();hot.supply=76;
  CHECK(!hot.step(30001).pump_running);CHECK(hot.controller.snapshot().last_stop==Reason::OverTemperature);
  Rig stopped;stopped.supply=30;stopped.start();stopped.input.operator_stop=true;
  CHECK(!stopped.step(30001).pump_running);CHECK(stopped.controller.snapshot().last_stop==Reason::ManualStop);
  Rig shortRun;Config c;c.max_run_ms=15000;CHECK(shortRun.controller.configure(c));shortRun.supply=30;shortRun.start();
  CHECK(!shortRun.step(45000).pump_running);CHECK(shortRun.controller.snapshot().last_stop==Reason::MaxRuntime);
  Rig disabled;disabled.supply=30;disabled.start();disabled.input.operation_enabled=false;
  CHECK(!disabled.step(30001).pump_running);CHECK(disabled.controller.snapshot().last_stop==Reason::ControllerDisabled);
}
void priming_readiness_agrees_with_tick_and_retry_floor() {
  Rig r;r.supply=30;r.step(30000);auto ready=r.controller.readiness(r.now,r.input);
  CHECK(ready.manual_block==Reason::NoDemand);CHECK(ready.start_source==StartSource::Priming);
  CHECK(r.request(30001).priming);auto running=r.controller.readiness(r.now,r.input);
  CHECK(running.priming_remaining_ms==60000);CHECK(running.run_remaining_ms==180000);
  r.step(90001);Config c;c.min_restart_ms=30000;CHECK(r.controller.configure(c));
  r.step(120001);CHECK(r.controller.readiness(r.now,r.input).priming_retry_remaining_ms==570000);
  CHECK(!r.request(120002).pump_running);
}
void old_config_migrates_without_losing_calibration() {
  const uint8_t old[]={67,82,73,67,1,0,0,0,152,58,0,0,64,126,5,0,192,39,9,0,48,117,0,0,16,39,0,0,48,117,0,0,192,39,9,0,16,39,0,0,48,117,0,0,0,0,32,66,0,0,240,64,0,0,24,66,0,0,0,64,0,0,150,66,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,155,67,215,250};
  Config c;CHECK(decodeConfig(old,sizeof(old),c));CHECK(c.max_run_ms==360000);
  CHECK(c.target_delta_c==7.5f);CHECK(c.priming_max_ms==60000);
  c.priming_max_ms=45000;auto record=encodeConfig(c);Config restored;
  CHECK(decodeConfig(record.bytes.data(),record.size,restored));CHECK(restored.priming_max_ms==45000);
  CHECK(restored.max_run_ms==360000);CHECK(restored.target_delta_c==7.5f);
  c.priming_max_ms=0;CHECK(!validConfig(c));c.priming_max_ms=120001;CHECK(!validConfig(c));
}


void predictive_cycle_is_opt_in_and_obeys_window_and_temperature(){
 Rig r;Config c;c.predictive_enabled=true;CHECK(r.controller.configure(c));
 CHECK(!r.request(30000,DemandSource::Predicted).pump_running);
 r.input.comfort_window_open=true;CHECK(r.request(30001,DemandSource::Predicted).pump_running);
 CHECK(r.controller.snapshot().last_start==Reason::ComfortWindow);CHECK(r.controller.snapshot().counters.predictive_starts==1);
 CHECK(r.controller.snapshot().counters.manual_starts==0&&r.controller.snapshot().counters.external_starts==0);
 r.returned=45;r.step(35000);CHECK(r.step(45000).pump_running);CHECK(!r.step(45001).pump_running);
 CHECK(r.controller.snapshot().last_stop==Reason::TargetReached);
 r.returned=25;CHECK(!r.request(75001,DemandSource::Predicted).pump_running);CHECK(r.controller.snapshot().reason==Reason::Cooldown);
 CHECK(r.request(645001,DemandSource::Predicted).pump_running);r.input.comfort_window_open=false;
 CHECK(!r.step(645002).pump_running);CHECK(r.controller.snapshot().last_stop==Reason::ComfortWindowEnded);
}
void away_stops_only_automatic_cycles_and_expires(){
 Rig r;Config c;c.predictive_enabled=true;r.controller.configure(c);r.input.comfort_window_open=true;
 r.input.context={Occupancy::Away,Mode::Normal,false,100000};CHECK(!r.request(30000,DemandSource::Predicted).pump_running);
 CHECK(r.controller.snapshot().reason==Reason::SoftInhibit);CHECK(r.request(30001).pump_running);
 CHECK(r.step(31000).pump_running);CHECK(r.controller.snapshot().last_start==Reason::Manual);
 Rig automatic;automatic.controller.configure(c);automatic.input.comfort_window_open=true;
 automatic.request(30000,DemandSource::Predicted);automatic.input.context={Occupancy::Away,Mode::Normal,false,100000};
 CHECK(!automatic.step(30001).pump_running);CHECK(automatic.controller.snapshot().last_stop==Reason::SoftInhibit);
 Rig expired;expired.controller.configure(c);expired.input.comfort_window_open=true;
 expired.input.context={Occupancy::Away,Mode::Normal,false,30000};CHECK(expired.request(30000,DemandSource::Predicted).pump_running);
}
void predictive_clock_sensor_fault_and_absolute_limit_remain_enforced(){
 Config c;c.predictive_enabled=true;
 Rig r;r.controller.configure(c);r.input.comfort_window_open=true;r.request(30000,DemandSource::Predicted);
 CHECK(!r.step(210000).pump_running);CHECK(r.controller.snapshot().fault==Reason::NoDemand);CHECK(r.controller.snapshot().last_stop==Reason::MaxRuntime);
 Rig sensor;sensor.controller.configure(c);sensor.input.comfort_window_open=true;sensor.request(30000,DemandSource::Predicted);
 sensor.fresh=false;sensor.input.temperatures.returned.error=SensorError::Crc;CHECK(!sensor.step(30001).pump_running);
 Rig window;window.controller.configure(c);window.input.comfort_window_open=true;window.request(30000,DemandSource::Predicted);
 window.input.comfort_window_open=false;CHECK(!window.step(30001).pump_running);
 CHECK(window.controller.snapshot().last_stop==Reason::ComfortWindowEnded);
}
void deployed_config_and_counters_migrate_without_enabling_prediction(){
 const uint8_t config[]={67,82,73,67,2,0,0,0,152,58,0,0,64,126,5,0,192,39,9,0,48,117,0,0,16,39,0,0,48,117,0,0,192,39,9,0,16,39,0,0,48,117,0,0,0,0,32,66,0,0,192,64,0,0,24,66,0,0,0,64,0,0,150,66,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,200,175,0,0,148,156,167,129};Config cfg;
 CHECK(decodeConfig(config,sizeof(config),cfg));CHECK(cfg.max_run_ms==360000&&cfg.priming_max_ms==45000);CHECK(!cfg.predictive_enabled);
 CHECK(!cfg.thermal_control);cfg.thermal_control=true;cfg.predictive_enabled=true;auto record=encodeConfig(cfg);Config restored;
 CHECK(decodeConfig(record.bytes.data(),record.size,restored));CHECK(restored.thermal_control&&restored.predictive_enabled&&restored.priming_max_ms==45000);
 const uint8_t counters[]={84,65,84,83,1,0,0,0,5,0,0,0,0,0,0,0,48,182,10,0,0,0,0,0,5,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,2,0,0,0,0,0,0,0,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,235,52,33,154};Counters values;
 CHECK(decodeCounters(counters,sizeof(counters),values));CHECK(values.starts_total==5&&values.runtime_total_ms==702000&&values.predictive_starts==0);
 values.thermal_cycles=3;values.thermal_proposals=5;values.predictive_starts=7;record=encodeCounters(values);Counters loaded;CHECK(decodeCounters(record.bytes.data(),record.size,loaded));CHECK(loaded.thermal_cycles==3&&loaded.thermal_proposals==5&&loaded.predictive_starts==7&&loaded.starts_total==5);
}

void automatic_timeout_retries_are_bounded_and_success_resets_streak(){
 Rig r;Config c;c.predictive_enabled=true;r.controller.configure(c);r.input.comfort_window_open=true;
 for(unsigned attempt=0;attempt<3;++attempt){
  uint64_t start=30000+attempt*780000;
  CHECK(r.request(start,DemandSource::Predicted).pump_running);
  auto stop=r.step(start+180000);CHECK(!stop.pump_running);CHECK(stop.last_stop==Reason::MaxRuntime);
  CHECK(stop.counters.warmup_count==0);CHECK(stop.counters.timeout_cycles==attempt+1);
  if(attempt<2){
   CHECK(stop.fault==Reason::NoDemand);CHECK(!r.controller.readiness(r.now,r.input).fault_latched);
   CHECK(!r.request(start+210000).pump_running);
   CHECK(!r.request(start+779999,DemandSource::Predicted).pump_running);
  }else{CHECK(stop.fault==Reason::MaxRuntime);CHECK(r.controller.readiness(r.now,r.input).fault_latched);}
 }
 CHECK(!r.request(2400000,DemandSource::Predicted).pump_running);
 CHECK(r.controller.acknowledge(2400000));CHECK(r.request(2400001,DemandSource::Predicted).pump_running);
 r.returned=45;r.step(2405001);CHECK(r.step(2415001).last_stop==Reason::TargetReached);
 r.returned=25;
 for(unsigned attempt=0;attempt<2;++attempt){uint64_t start=3015001+attempt*780000;
  CHECK(r.request(start,DemandSource::Predicted).pump_running);CHECK(!r.step(start+180000).pump_running);
  CHECK(r.controller.snapshot().fault==Reason::NoDemand);
 }
 Rig reset;reset.controller.configure(c);reset.input.comfort_window_open=true;
 reset.request(30000,DemandSource::Predicted);reset.step(210000);
 reset.request(810000,DemandSource::Predicted);reset.returned=45;reset.step(815000);
 CHECK(reset.step(825000).last_stop==Reason::TargetReached);reset.returned=25;
 for(unsigned i=0;i<2;++i){uint64_t start=1425000+i*780000;
  CHECK(reset.request(start,DemandSource::Predicted).pump_running);reset.step(start+180000);
  CHECK(reset.controller.snapshot().fault==Reason::NoDemand);
 }
 // Manual and diagnostic requests cannot bypass the post-timeout retry floor.
 CHECK(!r.request(r.now+30000,DemandSource::DiagnosticTest).pump_running);
}

void review_cycle_has_reduced_target_without_changing_manual_or_training(){
 Config c;c.predictive_enabled=true;
 Rig reduced;reduced.controller.configure(c);reduced.input.comfort_window_open=true;reduced.input.review_mode=true;
 reduced.supply=48;CHECK(reduced.request(30000,DemandSource::Predicted).review_cycle);
 reduced.returned=34;reduced.step(31000);auto stop=reduced.step(45000);
 CHECK(!stop.pump_running&&stop.last_stop==Reason::TargetReached);CHECK(stop.counters.warmup_count==0);CHECK(stop.counters.successful_cycles==1);
 Rig manual;manual.controller.configure(c);manual.input.review_mode=true;manual.input.comfort_window_open=true;
 CHECK(manual.request(30000).pump_running);CHECK(!manual.controller.snapshot().review_cycle);
 manual.returned=34;manual.step(31000);CHECK(manual.step(45000).pump_running);
 Rig sensor;sensor.controller.configure(c);sensor.input.review_mode=true;sensor.input.comfort_window_open=true;sensor.request(30000,DemandSource::Predicted);
 sensor.fresh=false;sensor.input.temperatures.returned.error=SensorError::Crc;CHECK(!sensor.step(30001).pump_running);CHECK(sensor.controller.snapshot().last_stop==Reason::Sensors);
}

int main() {
  const std::pair<const char*,std::function<void()>> tests[]={
#define TEST(fn) {#fn,fn}
    TEST(tank_context_removes_cold_pipe_dependency_but_never_creates_demand),
    TEST(tank_never_reduces_normal_comfort),TEST(thermal_upgrade_defaults_to_observation),
    TEST(thermal_minute_and_stability_boundaries),TEST(thermal_synthetic_replay),TEST(thermal_guards_and_priority),
    TEST(unusable_tank_context_falls_back_without_renewing_expiry),TEST(priming_success_stability_and_original_absolute_deadline),
    TEST(priming_can_complete_a_local_cycle_and_only_then_train_warmup),
    TEST(priming_timeout_blocks_manual_spam_without_fault_or_learning),TEST(priming_requires_new_local_measurement_and_ignores_later_tank_updates),
    TEST(priming_safety_and_max_runtime_take_precedence),TEST(priming_readiness_agrees_with_tick_and_retry_floor),
    TEST(old_config_migrates_without_losing_calibration),
    TEST(predictive_cycle_is_opt_in_and_obeys_window_and_temperature),TEST(away_stops_only_automatic_cycles_and_expires),
    TEST(predictive_clock_sensor_fault_and_absolute_limit_remain_enforced),
    TEST(deployed_config_and_counters_migrate_without_enabling_prediction),
    TEST(mqtt_ack_only_clears_an_eligible_runtime_latch),TEST(automatic_timeout_retries_are_bounded_and_success_resets_streak),TEST(review_cycle_has_reduced_target_without_changing_manual_or_training),TEST(normal_cycle_without_network),TEST(stability_and_minimum_run),TEST(timeout_is_latched_and_does_not_train_warmup),
    TEST(max_limit_beats_min_run_and_target),TEST(sensor_loss_stops_before_minimum_run),TEST(stale_and_nan_temperatures),
    TEST(sensor_validation_and_frozen_conversion),TEST(warm_loop_blocks_manual_and_external),
    TEST(cooldown_manual_override_and_technical_floor),TEST(ready_hysteresis_has_bounded_memory),
    TEST(cold_supply_and_explicit_manual_exception),TEST(hard_inhibit_expires_and_overrides_manual),
    TEST(soft_context_does_not_block_local_manual),TEST(degraded_modes_are_opt_in_and_bounded),
    TEST(over_temperature_latches_immediately),TEST(new_request_cannot_silently_degrade_an_active_normal_cycle),
    TEST(config_and_automation_switches_do_not_bypass_safety),TEST(boot_hardware_and_maintenance_guards),
    TEST(monotonic_64_bit_clock_and_backwards_fault),TEST(demand_dedup_retained_ttl_and_spam),
    TEST(prediction_cannot_self_train_or_start_in_v1),TEST(configuration_and_record_integrity),TEST(flash_wear_rate_limit),
    TEST(randomized_safety_invariants),TEST(diagnostic_test_is_bounded_and_does_not_train),
    TEST(diagnostic_test_respects_sensors_inhibit_and_immediate_stop),
    TEST(operation_disable_and_operator_stop_override_minimum_run),TEST(enable_record_is_versioned_and_crc_protected),
    TEST(local_button_does_not_request_on_boot_or_bounce),TEST(local_button_long_hold_stops_once_and_does_not_request),
    TEST(local_button_can_drive_a_complete_cycle_without_network),TEST(calibrated_longer_cycle_still_has_an_absolute_limit),
    TEST(readiness_reports_real_timers_without_starting_pump),TEST(readiness_distinguishes_manual_and_automatic_cooldown),
    TEST(readiness_fault_and_recovery_have_no_scheduled_start)
#undef TEST
  };
  unsigned passed=0;
  for(const auto& test:tests) {
    try { test.second(); ++passed; std::cout<<"PASS "<<test.first<<'\n'; }
    catch(const std::exception& error) { std::cerr<<"FAIL "<<test.first<<": "<<error.what()<<'\n'; return EXIT_FAILURE; }
  }
  std::cout<<passed<<" scenarios passed (including 100000 randomized control ticks).\n";
}
