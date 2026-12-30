#include "ControllerCore.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace circulation {
bool TankTemperature::valid(uint64_t now) const {
  return std::isfinite(c) && c >= 0 && c <= 90 && now >= observed_ms && now < valid_until_ms;
}
StartSource CirculationController::startSource(uint64_t now, const Inputs& in) const {
  if(in.tank.valid(now)) return in.tank.c >= config_.supply_min_c ? StartSource::Tank : StartSource::TankCold;
  if(in.temperatures.supply.valid(now,config_.sensor_max_age_ms) && in.temperatures.supply.c>=config_.supply_min_c)
    return StartSource::LocalSupply;
  return StartSource::Priming;
}
bool validConfig(const Config& c) {
  return c.min_run_ms >= 1000 && c.max_run_ms >= c.min_run_ms && c.max_run_ms <= kHardMaxRunMs &&
    c.technical_restart_ms >= 10000 && c.technical_restart_ms <= 600000 &&
    c.min_restart_ms >= c.technical_restart_ms && c.min_restart_ms <= 86400000 &&
    c.stable_ms >= 1000 && c.stable_ms <= c.max_run_ms &&
    c.sensor_max_age_ms >= 1000 && c.sensor_max_age_ms <= 30000 &&
    c.ready_max_ms >= 1000 && c.ready_max_ms <= 3600000 &&
    c.recovery_ms >= 1000 && c.recovery_ms <= 60000 &&
    c.degraded_manual_max_ms >= 1000 && c.degraded_manual_max_ms <= 30000 &&
    c.priming_max_ms >= 15000 && c.priming_max_ms <= 120000 &&
    std::isfinite(c.supply_min_c) && c.supply_min_c >= 20 && c.supply_min_c <= 65 &&
    std::isfinite(c.target_delta_c) && c.target_delta_c >= 1 && c.target_delta_c <= 20 &&
    std::isfinite(c.ready_return_min_c) && c.ready_return_min_c >= 20 && c.ready_return_min_c <= 60 &&
    std::isfinite(c.ready_hysteresis_c) && c.ready_hysteresis_c >= 0.5f && c.ready_hysteresis_c <= 10 &&
    std::isfinite(c.over_temperature_c) && c.over_temperature_c >= 65 && c.over_temperature_c <= 85;
}
CirculationController::CirculationController(const Config& config) : config_(config), config_valid_(validConfig(config)) {}
bool CirculationController::configure(const Config& config) {
  if (!validConfig(config) || out_.pump_running) return false;
  config_ = config;
  config_valid_ = true;
  ready_memory_ = false;
  return true;
}
void CirculationController::restoreCounters(const Counters& counters) {
  if (out_.pump_running || counters.warmup_count > 20 || counters.warmup_cursor >= 20) return;
  out_.counters = counters;
  if (counters.warmup_count) {
    auto sorted = counters.warmup_ms;
    std::sort(sorted.begin(), sorted.begin() + counters.warmup_count);
    out_.average_warmup_ms = sorted[(counters.warmup_count - 1) / 2];
  }
}
bool CirculationController::acknowledge(uint64_t now) {
  if (out_.pump_running || clock_fault_ || !initialized_ || now < last_tick_ ||
      (stopped_once_ && now - stopped_ms_ < config_.technical_restart_ms)) return false;
  latched_ = false;
  automatic_timeouts_ = 0;
  latched_reason_ = Reason::NoDemand;
  out_.fault = Reason::NoDemand;
  state(State::Idle, Reason::Acknowledged);
  return true;
}
bool CirculationController::acknowledgeMaxRuntime(uint64_t now) {
  return latched_ && latched_reason_ == Reason::MaxRuntime &&
         out_.fault == Reason::MaxRuntime && acknowledge(now);
}
void CirculationController::state(State state, Reason reason) {
  if (state != out_.state || reason != out_.reason) ++out_.transitions;
  out_.state = state;
  out_.reason = reason;
}
void CirculationController::setFault(Reason reason, bool latch) {
  out_.fault = out_.last_fault = reason;
  latched_ |= latch;
  if (latch) latched_reason_ = reason;
  state(State::Fault, reason);
}
void CirculationController::stop(uint64_t now, Reason reason, bool fault) {
  if (out_.pump_running) {
    out_.last_cycle_ms = uint32_t(std::min<uint64_t>(now - run_started_, UINT32_MAX));
    out_.pump_running = false;
    if(out_.hygiene_running) hygiene_blocked_session_=hygiene_session_;
    out_.hygiene_running=false;
    out_.diagnostic_running = false;
    out_.priming = false;
    out_.last_stop = reason;
    stopped_ms_ = now;
    stopped_once_ = true;
    if (reason == Reason::TargetReached) {
      ++out_.counters.successful_cycles;
      automatic_timeouts_ = 0;
      if(!out_.review_cycle) {
      auto& c = out_.counters;
      c.warmup_ms[c.warmup_cursor] = out_.last_cycle_ms;
      c.warmup_cursor = (c.warmup_cursor + 1) % c.warmup_ms.size();
      if (c.warmup_count < c.warmup_ms.size()) ++c.warmup_count;
      ready_memory_ = true;
      ready_since_ = now;
      auto sorted = c.warmup_ms;
      std::sort(sorted.begin(), sorted.begin() + c.warmup_count);
      out_.average_warmup_ms = sorted[(c.warmup_count - 1) / 2];  // Robust lower median.
      }
    } else {
      ready_memory_ = false;
    }
    if (reason == Reason::ThermalLimitReached) {
      ++out_.counters.thermal_cycles;
      automatic_timeouts_ = 0;
      if (out_.thermal_streak < UINT32_MAX) ++out_.thermal_streak;
    } else if (thermal_cycle_) {
      out_.thermal_streak = 0;
    }
    thermal_cycle_ = false;
    if (reason == Reason::MaxRuntime) ++out_.counters.timeout_cycles;
  }
  out_.review_cycle=false;
  target_tracking_ = false;
  priming_tracking_ = false;
  if(reason==Reason::PrimingTimeout) { priming_retry_=true; priming_retry_since_=now; }
  if (fault) setFault(reason, reason == Reason::MaxRuntime || reason == Reason::ClockFault || reason == Reason::OverTemperature);
  else state(reason == Reason::TargetReached ? State::Ready : State::Cooldown, reason);
}
static constexpr float kReducedTargetC = 34.0f;

bool CirculationController::warm(uint64_t now, const Inputs& in, bool hysteresis, bool reduced) const {
  const auto& t = in.temperatures;
  if (!t.supply.valid(now, config_.sensor_max_age_ms) || !t.returned.valid(now, config_.sensor_max_age_ms)) return false;
  if (reduced) return t.returned.c >= kReducedTargetC && t.supply.c >= kReducedTargetC;
  float tolerance = hysteresis ? config_.ready_hysteresis_c : 0;
  return t.returned.c >= config_.ready_return_min_c - tolerance &&
         t.supply.c - t.returned.c <= config_.target_delta_c + tolerance;
}
const Snapshot& CirculationController::tick(uint64_t now, const Inputs& in) {
  if (!initialized_) { initialized_ = true; last_tick_ = boot_ms_ = now; }
  if (now < last_tick_) {
    // Never subtract a backwards time from run_started_; force OFF immediately.
    out_.pump_running = false;
    if(out_.hygiene_running) hygiene_blocked_session_=hygiene_session_;
    out_.hygiene_running=false;
    out_.diagnostic_running = false;
    out_.priming = false;
    out_.last_stop = Reason::ClockFault;
    clock_fault_ = true;
    setFault(Reason::ClockFault, true);
    return out_;
  }
  if (out_.pump_running) out_.counters.runtime_total_ms += now - last_tick_;
  last_tick_ = now;
  out_.effective_demand_score = 0;
  bool request = in.request.live(now);
  bool diagnostic_request=request && in.request.source==DemandSource::DiagnosticTest;
  bool diagnostic=out_.diagnostic_running || (diagnostic_request && !out_.pump_running);
  const auto& temps=diagnostic ? in.diagnostic_temperatures : in.temperatures;
  bool supply_ok = temps.supply.valid(now, config_.sensor_max_age_ms);
  bool return_ok = temps.returned.valid(now, config_.sensor_max_age_ms);
  bool both = supply_ok && return_ok;
  bool ctx_live = now < in.context.expires_ms;
  bool hard_inhibit = ctx_live && in.context.hard_inhibit;
  bool manual = request && (in.request.source == DemandSource::Manual || diagnostic_request);
  bool degraded_allowed = manual && !diagnostic && ((supply_ok != return_ok && config_.allow_single_sensor_manual) ||
                                     (!supply_ok && !return_ok && config_.allow_no_sensor_manual));
  bool over_temp = (supply_ok && temps.supply.c >= config_.over_temperature_c) ||
                   (return_ok && temps.returned.c >= config_.over_temperature_c);
  // Absolute run limit has precedence over minimum run and all other stop guards.
  if(out_.hygiene_running && (!in.hygiene_session || in.hygiene_session!=hygiene_session_ || now>=in.hygiene_until_ms || now-run_started_>=2700000)) {
    stop(now,Reason::HygieneEnded);return out_;
  }
  if (out_.pump_running && now - run_started_ >= run_limit_ms_) {
    // A single automatic timeout is a bounded failed attempt, not a day-long lockout.
    // Three consecutive failures require inspection; manual/degraded limits retain their latch.
    const bool diagnostic_limit=out_.diagnostic_running;
    const bool automatic_limit=out_.last_start==Reason::ComfortWindow;
    if(automatic_limit && automatic_timeouts_<3) ++automatic_timeouts_;
    stop(now, diagnostic_limit ? Reason::DiagnosticComplete : Reason::MaxRuntime,
         !diagnostic_limit && (!automatic_limit || automatic_timeouts_>=3));
    return out_;
  }
  if(out_.diagnostic_running && in.diagnostic_stop) { stop(now,Reason::DiagnosticStopped); return out_; }
  if(in.operator_stop) {
    if(in.hygiene_session)hygiene_blocked_session_=in.hygiene_session;
    if(out_.pump_running) stop(now,Reason::ManualStop);
    else state(State::Idle,Reason::ManualStop);
    return out_;
  }
  Reason hard = Reason::NoDemand;
  if (!config_valid_) hard = Reason::ConfigInvalid;
  else if (clock_fault_) hard = Reason::ClockFault;
  else if (over_temp) hard = Reason::OverTemperature;
  else if (latched_) hard = latched_reason_;
  else if (in.maintenance) hard = Reason::Maintenance;
  else if (hard_inhibit) hard = Reason::HardInhibit;
  else if (!in.hardware_commissioned && !diagnostic) hard = Reason::HardwareUncommissioned;
  else if (!in.operation_enabled && !diagnostic) hard = Reason::ControllerDisabled;
  if (hard != Reason::NoDemand) {
    if(in.hygiene_session)hygiene_blocked_session_=in.hygiene_session;
    if (out_.pump_running) stop(now, hard, hard != Reason::Maintenance && hard != Reason::HardInhibit && hard != Reason::ControllerDisabled);
    if (hard == Reason::HardInhibit || hard == Reason::Maintenance || hard == Reason::ControllerDisabled) state(State::Idle, hard);
    else setFault(hard, hard == Reason::ClockFault || hard == Reason::OverTemperature);
    recovery_tracking_ = false;
    return out_;
  }
  if (!both && ((out_.pump_running && !out_.degraded) || (!out_.pump_running && !degraded_allowed))) {
    if(in.hygiene_session)hygiene_blocked_session_=in.hygiene_session;
    if (out_.pump_running) stop(now, Reason::Sensors, true);
    setFault(Reason::Sensors, false);
    ready_memory_ = recovery_tracking_ = false;
    return out_;
  }
  if (both && out_.fault == Reason::Sensors) {
    if (!recovery_tracking_) { healthy_since_ = now; recovery_tracking_ = true; }
    if (now - healthy_since_ < config_.recovery_ms) { state(State::Fault, Reason::Sensors); return out_; }
  }
  out_.fault = Reason::NoDemand;
  recovery_tracking_ = false;
  if(out_.hygiene_running) return out_; // All hard guards above still apply; normal comfort target does not.
  const bool hygiene=in.hygiene_session && now<in.hygiene_until_ms && in.hygiene_session!=hygiene_blocked_session_;
  if(hygiene && !out_.pump_running) {
    const uint64_t since=stopped_once_ ? now-stopped_ms_ : now-boot_ms_;
    if(since<config_.technical_restart_ms){state(State::Cooldown,Reason::TechnicalInterval);return out_;}
    if(!both || startSource(now,in)==StartSource::TankCold){state(State::Idle,Reason::TankCold);return out_;}
    run_started_=now;run_limit_ms_=2700000;
    hygiene_session_=in.hygiene_session;out_.hygiene_running=true;
    out_.pump_running=true;out_.degraded=false;out_.review_cycle=false;out_.priming=false;
    out_.last_start=Reason::HygieneCycle;++out_.counters.starts_total;++out_.counters.external_starts;
    out_.thermal_proposal_ms = 0;
    out_.return_trend_c = NAN;
    ready_memory_=target_tracking_=false;state(State::Circulating,Reason::HygieneCycle);return out_;
  }
  if (out_.pump_running) {
    if(out_.last_start==Reason::ComfortWindow && (!in.comfort_window_open || !config_.predictive_enabled || !config_.automatic_enabled || (ctx_live && (in.context.occupancy==Occupancy::Away || in.context.mode!=Mode::Normal)))) {
      stop(now,ctx_live && in.context.occupancy==Occupancy::Away ? Reason::SoftInhibit : Reason::ComfortWindowEnded);return out_;
    }
    if(out_.diagnostic_running) return out_;  // Bounded test does not infer roles or learn warmup.
    if(out_.priming) {
      // Confirm hot water using measurements actually taken after relay-on.
      // Tank updates and repeated requests cannot extend or skip this probe.
      bool hot=supply_ok && temps.supply.measured_ms>run_started_ && temps.supply.c>=config_.supply_min_c;
      if(hot) {
        if(!priming_tracking_) { priming_tracking_=true; priming_hot_since_=now; }
      } else priming_tracking_=false;
      uint32_t limit=std::min(config_.priming_max_ms,run_limit_ms_);
      if(now-run_started_>=limit) { stop(now,Reason::PrimingTimeout); return out_; }
      if(!priming_tracking_ || now-priming_hot_since_<config_.stable_ms) return out_;
      out_.priming=false;
      state(State::Circulating,out_.last_start);
      // run_started_ is deliberately unchanged: priming counts toward max runtime.
    }
    // A normal cycle never silently changes into a degraded cycle on sensor loss.
    if (both && warm(now, in, false,out_.review_cycle)) {
      if (!target_tracking_) { target_since_ = now; target_tracking_ = true; }
      if (now - run_started_ >= config_.min_run_ms && now - target_since_ >= config_.stable_ms) {
        stop(now, Reason::TargetReached);
        return out_;
      }
    } else target_tracking_ = false;
    // Collect evidence before minute eight. The normal target and all
    // preceding guards take priority, including during its stability timer.
    if (thermal_cycle_ && temps.returned.measured_ms > run_started_) {
      const auto elapsed = uint32_t(now - run_started_);
      const bool plateau = thermal_.update(uint32_t(temps.returned.measured_ms - run_started_),
          temps.supply.c, temps.returned.c, in.tank.valid(now) && in.tank.c >= 40,
          target_tracking_, out_.return_trend_c);
      if (plateau && elapsed >= config_.min_run_ms) {
        if (config_.thermal_control) {
          stop(now, Reason::ThermalLimitReached);
        } else if (!out_.thermal_proposal_ms) {
          out_.thermal_proposal_ms = elapsed;
          ++out_.counters.thermal_proposals;
        }
      }
    }
    // Soft context changes do not abruptly interrupt a bounded active cycle.
    return out_;
  }
  out_.degraded = false;
  bool memorized_warm = ready_memory_ && now - ready_since_ < config_.ready_max_ms && warm(now, in, true);
  if (!memorized_warm) ready_memory_ = false;
  bool is_warm = memorized_warm || warm(now, in, false);
  bool cooldown = stopped_once_ && now - stopped_ms_ < config_.min_restart_ms;
  if (!request) {
    state(is_warm ? State::Ready : cooldown ? State::Cooldown : State::Idle, Reason::NoDemand);
    return out_;
  }
  if (in.request.source == DemandSource::Predicted && !config_.predictive_enabled) {
    state(State::Idle, Reason::PredictionDisabled); return out_;
  }
  if(in.request.source==DemandSource::Predicted && !in.comfort_window_open){state(State::Idle,Reason::NoDemand);return out_;}
  if (in.request.source == DemandSource::Hint) { state(State::Idle, Reason::NoDemand); return out_; }
  out_.effective_demand_score = manual ? 1.0f : 0.9f;
  if ((is_warm || (in.request.source==DemandSource::Predicted && in.review_mode && warm(now,in,false,true))) && !diagnostic_request) {
    ++out_.counters.blocked_ready;
    state(State::Ready, Reason::WarmLoop); return out_;
  }
  uint64_t since_stop = stopped_once_ ? now - stopped_ms_ : now - boot_ms_;
  if (since_stop < config_.technical_restart_ms) {
    state(State::Cooldown, Reason::TechnicalInterval); return out_;
  }
  if (automatic_timeouts_ && out_.last_stop==Reason::MaxRuntime && since_stop<std::max(config_.min_restart_ms,uint32_t(600000))) {
    state(State::Cooldown,Reason::Cooldown); return out_;
  }
  if (!manual && cooldown) {
    ++out_.counters.blocked_cooldown;
    state(State::Cooldown, Reason::Cooldown); return out_;
  }
  if (!manual && !config_.automatic_enabled) { state(State::Idle, Reason::AutomationDisabled); return out_; }
  if (!manual && ctx_live && (in.context.occupancy == Occupancy::Away || in.context.mode != Mode::Normal)) {
    state(State::Idle, Reason::SoftInhibit); return out_;
  }
  if(!diagnostic_request && priming_retry_ && now-priming_retry_since_<std::max(config_.min_restart_ms,uint32_t(600000))) {
    state(State::Cooldown,Reason::PrimingCooldown); return out_;
  }
  auto source=startSource(now,in);
  if(!diagnostic_request && source==StartSource::TankCold) {
    state(State::Idle,Reason::TankCold); return out_;
  }
  run_started_ = now;
  run_limit_ms_ = both ? config_.max_run_ms : std::min(config_.max_run_ms, config_.degraded_manual_max_ms);
  if(diagnostic_request) run_limit_ms_=std::min(config_.max_run_ms,uint32_t(30000));
  out_.degraded = !both;
  out_.diagnostic_running = diagnostic_request;
  out_.review_cycle = in.request.source==DemandSource::Predicted && in.review_mode;
  out_.priming = !diagnostic_request && both && source==StartSource::Priming && !(manual && config_.manual_allow_cold);
  priming_tracking_=false;
  out_.pump_running = true;
  out_.last_start = diagnostic_request ? Reason::DiagnosticTest : manual ? Reason::Manual : in.request.source==DemandSource::Predicted ? Reason::ComfortWindow : Reason::ExternalImmediate;
  thermal_cycle_ = out_.last_start == Reason::ComfortWindow && !out_.review_cycle &&
                   run_limit_ms_ == kHardMaxRunMs;
  out_.thermal_proposal_ms = 0;
  out_.return_trend_c = NAN;
  if (thermal_cycle_) thermal_.begin(temps.returned.c);
  ++out_.counters.starts_total;
  if (manual) ++out_.counters.manual_starts; else if(in.request.source==DemandSource::Predicted)++out_.counters.predictive_starts;else ++out_.counters.external_starts;
  state(State::Circulating, out_.priming ? Reason::SupplyPriming : out_.last_start);
  target_tracking_ = false;
  return out_;
}
StartReadiness CirculationController::readiness(uint64_t now,const Inputs& in) const {
  StartReadiness r;
  r.start_source=startSource(now,in);
  r.effective_return_min_c = out_.review_cycle ? kReducedTargetC : config_.ready_return_min_c;
  r.fault_latched=latched_ || clock_fault_;
  auto remaining=[now](uint64_t since,uint32_t limit) {
    return now<since ? limit : now-since>=limit ? uint32_t(0) : uint32_t(limit-(now-since));
  };
  if(initialized_) {
    r.technical_remaining_ms=remaining(stopped_once_ ? stopped_ms_ : boot_ms_,config_.technical_restart_ms);
    r.automatic_remaining_ms=stopped_once_ ? remaining(stopped_ms_,config_.min_restart_ms) : 0;
  }
  if(automatic_timeouts_ && stopped_once_ && out_.last_stop==Reason::MaxRuntime) {
    auto retry=remaining(stopped_ms_,std::max(config_.min_restart_ms,uint32_t(600000)));
    r.technical_remaining_ms=std::max(r.technical_remaining_ms,retry);
    r.automatic_remaining_ms=std::max(r.automatic_remaining_ms,retry);
  }
  if(priming_retry_)r.priming_retry_remaining_ms=remaining(priming_retry_since_,std::max(config_.min_restart_ms,uint32_t(600000)));
  if(out_.pump_running) {
    r.cycle_elapsed_ms=now>=run_started_ ? uint32_t(std::min(now-run_started_,uint64_t(UINT32_MAX))) : 0;
    r.run_remaining_ms=remaining(run_started_,run_limit_ms_);
    if(out_.priming)r.priming_remaining_ms=remaining(run_started_,std::min(config_.priming_max_ms,run_limit_ms_));
    r.manual_block=Reason::Busy;return r;
  }
  if(recovery_tracking_)r.recovery_remaining_ms=remaining(healthy_since_,config_.recovery_ms);
  bool supply=in.temperatures.supply.valid(now,config_.sensor_max_age_ms);
  bool returned=in.temperatures.returned.valid(now,config_.sensor_max_age_ms);
  bool degraded=(supply!=returned && config_.allow_single_sensor_manual) || (!supply && !returned && config_.allow_no_sensor_manual);
  bool over=(supply && in.temperatures.supply.c>=config_.over_temperature_c) ||
            (returned && in.temperatures.returned.c>=config_.over_temperature_c);
  bool ctx_live=now<in.context.expires_ms;
  r.warm_loop=(ready_memory_ && now>=ready_since_ && now-ready_since_<config_.ready_max_ms && warm(now,in,true)) || warm(now,in,false);
  // Same normal-manual guard order as tick(); this describes a NEW request now,
  // not a scheduled start. No request is kept waiting when a guard rejects it.
  if(!initialized_)r.manual_block=Reason::Boot;
  else if(!config_valid_)r.manual_block=Reason::ConfigInvalid;
  else if(clock_fault_ || now<last_tick_)r.manual_block=Reason::ClockFault;
  else if(over)r.manual_block=Reason::OverTemperature;
  else if(latched_)r.manual_block=latched_reason_;
  else if(in.maintenance)r.manual_block=Reason::Maintenance;
  else if(ctx_live && in.context.hard_inhibit)r.manual_block=Reason::HardInhibit;
  else if(!in.hardware_commissioned)r.manual_block=Reason::HardwareUncommissioned;
  else if(!in.operation_enabled)r.manual_block=Reason::ControllerDisabled;
  else if((!supply || !returned) && !degraded)r.manual_block=Reason::Sensors;
  else if(supply && returned && out_.fault==Reason::Sensors)r.manual_block=Reason::Sensors;
  else if(r.warm_loop)r.manual_block=Reason::WarmLoop;
  else if(r.technical_remaining_ms)r.manual_block=Reason::TechnicalInterval;
  else if(r.priming_retry_remaining_ms)r.manual_block=Reason::PrimingCooldown;
  else if(r.start_source==StartSource::TankCold)r.manual_block=Reason::TankCold;
  else r.manual_block=Reason::NoDemand; // A new manual request is admissible now.
  return r;
}
const char* name(State s) {
  switch(s) { case State::Idle: return "IDLE"; case State::Circulating: return "CIRCULATING";
    case State::Ready: return "READY"; case State::Cooldown: return "COOLDOWN"; case State::Fault: return "FAULT"; }
  return "UNKNOWN";
}
const char* name(Reason r) {
  switch(r) {
#define REASON(value, label) case Reason::value: return label;
    REASON(Boot, "BOOT") REASON(NoDemand, "NO_DEMAND") REASON(Manual, "MANUAL")
    REASON(ExternalImmediate, "EXTERNAL_IMMEDIATE") REASON(TargetReached, "TARGET_REACHED")
    REASON(ThermalLimitReached, "THERMAL_LIMIT_REACHED")
    REASON(MaxRuntime, "MAX_RUNTIME") REASON(Sensors, "SENSOR_FAULT") REASON(OverTemperature, "OVER_TEMPERATURE")
    REASON(HardInhibit, "HARD_INHIBIT") REASON(SoftInhibit, "SOFT_INHIBIT") REASON(WarmLoop, "WARM_LOOP")
    REASON(Cooldown, "COOLDOWN") REASON(TechnicalInterval, "TECHNICAL_INTERVAL") REASON(SupplyCold, "SUPPLY_COLD")
    REASON(AutomationDisabled, "AUTOMATION_DISABLED") REASON(PredictionDisabled, "PREDICTION_DISABLED")
    REASON(HardwareUncommissioned, "HARDWARE_NOT_COMMISSIONED") REASON(Maintenance, "MAINTENANCE")
    REASON(ClockFault, "CLOCK_FAULT") REASON(ConfigInvalid, "CONFIG_INVALID") REASON(Acknowledged, "ACKNOWLEDGED")
    REASON(RequestExpired, "REQUEST_EXPIRED") REASON(Busy, "BUSY")
    REASON(DiagnosticTest,"DIAGNOSTIC_TEST") REASON(DiagnosticComplete,"DIAGNOSTIC_COMPLETE") REASON(DiagnosticStopped,"DIAGNOSTIC_STOPPED")
    REASON(ManualStop,"MANUAL_STOP")
    REASON(HygieneCycle,"HYGIENE_CYCLE") REASON(HygieneEnded,"HYGIENE_ENDED")
    REASON(ControllerDisabled,"CONTROLLER_DISABLED")
    REASON(ComfortWindow,"COMFORT_WINDOW") REASON(ComfortWindowEnded,"COMFORT_WINDOW_ENDED")
    REASON(TankCold,"TANK_COLD") REASON(SupplyPriming,"SUPPLY_PRIMING")
    REASON(PrimingTimeout,"PRIMING_TIMEOUT") REASON(PrimingCooldown,"PRIMING_COOLDOWN")
#undef REASON
  }
  return "UNKNOWN";
}
const char* name(StartSource s) {
  switch(s) { case StartSource::LocalSupply:return "LOCAL_SUPPLY"; case StartSource::Tank:return "TANK";
    case StartSource::Priming:return "PRIMING"; case StartSource::TankCold:return "TANK_COLD"; }
  return "UNKNOWN";
}
}
