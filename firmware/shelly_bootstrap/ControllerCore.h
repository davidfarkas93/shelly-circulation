#pragma once
#include "DemandInputs.h"
#include "ThermalLimit.h"
#include "TemperatureService.h"
#include <array>
#include <cstdint>

namespace circulation {
constexpr uint32_t kHardMaxRunMs = 600000;  // Configurable cycle ceiling, never an unlimited run.
enum class State : uint8_t { Idle, Circulating, Ready, Cooldown, Fault };
enum class Reason : uint8_t {
  Boot, NoDemand, Manual, ExternalImmediate, TargetReached, MaxRuntime,
  Sensors, OverTemperature, HardInhibit, SoftInhibit, WarmLoop, Cooldown,
  TechnicalInterval, SupplyCold, AutomationDisabled, PredictionDisabled,
  HardwareUncommissioned, Maintenance, ClockFault, ConfigInvalid, Acknowledged,
  RequestExpired, Busy, DiagnosticTest, DiagnosticComplete, DiagnosticStopped, ManualStop, ControllerDisabled,
  TankCold, SupplyPriming, PrimingTimeout, PrimingCooldown, ComfortWindow, ComfortWindowEnded, HygieneCycle, HygieneEnded, ThermalLimitReached
};
enum class Occupancy : uint8_t { Unknown, Home, Away };
enum class Mode : uint8_t { Normal, Sleep, Vacation };
struct Context {
  Occupancy occupancy = Occupancy::Unknown;
  Mode mode = Mode::Normal;
  bool hard_inhibit = false;
  uint64_t expires_ms = 0;
};
struct Config {
  uint32_t min_run_ms = 15000;
  uint32_t max_run_ms = 180000;
  uint32_t min_restart_ms = 600000;
  uint32_t technical_restart_ms = 30000;
  uint32_t stable_ms = 10000;
  uint32_t sensor_max_age_ms = 30000;
  uint32_t ready_max_ms = 600000;
  uint32_t recovery_ms = 10000;
  uint32_t degraded_manual_max_ms = 30000;
  uint32_t priming_max_ms = 60000;
  float supply_min_c = 40;
  float target_delta_c = 6;
  float ready_return_min_c = 38;
  float ready_hysteresis_c = 2;
  float over_temperature_c = 75;
  bool automatic_enabled = true;
  bool thermal_control = false;  // Observe until explicitly enabled.
  bool predictive_enabled = false;
  bool manual_allow_cold = false;
  bool allow_single_sensor_manual = false;
  bool allow_no_sensor_manual = false;
};
bool validConfig(const Config& config);

struct Counters {
  uint64_t starts_total = 0, runtime_total_ms = 0;
  uint64_t manual_starts = 0, external_starts = 0, predictive_starts = 0;
  uint64_t successful_cycles = 0, timeout_cycles = 0;
  uint64_t thermal_cycles = 0, thermal_proposals = 0;
  uint64_t blocked_ready = 0, blocked_cooldown = 0;
  std::array<uint32_t, 20> warmup_ms{};
  uint8_t warmup_count = 0, warmup_cursor = 0;
};
struct Snapshot {
  State state = State::Idle;
  bool pump_running = false;
  Reason reason = Reason::Boot;
  Reason last_start = Reason::Boot, last_stop = Reason::Boot;
  Reason fault = Reason::NoDemand, last_fault = Reason::NoDemand;
  uint32_t last_cycle_ms = 0, average_warmup_ms = 0;
  float effective_demand_score = 0;
  bool degraded = false;
  bool review_cycle = false;
  bool diagnostic_running = false;
  bool hygiene_running = false;
  bool priming = false;
  float return_trend_c = NAN;
  uint32_t thermal_proposal_ms = 0, thermal_streak = 0;
  bool thermalWarning() const { return thermal_streak >= 3; }
  uint64_t transitions = 0;
  Counters counters{};
};
enum class StartSource : uint8_t { LocalSupply, Tank, Priming, TankCold };
struct TankTemperature {
  float c = 0;
  uint64_t observed_ms = 0, valid_until_ms = 0;
  bool valid(uint64_t now) const;
};
struct Inputs {
  Temperatures temperatures{};
  TankTemperature tank{};  // Validated external observation; never a demand or relay command.
  Request request{};
  Context context{};
  bool hardware_commissioned = false;
  bool maintenance = false;
  Temperatures diagnostic_temperatures{};  // Raw verified probes; no inferred supply/return roles.
  bool diagnostic_stop = false;
  bool operator_stop = false;
  bool operation_enabled = true;
  bool comfort_window_open = false;
  bool review_mode = false;
  uint64_t hygiene_session = 0, hygiene_until_ms = 0;
};

struct StartReadiness {
  Reason manual_block = Reason::Boot;
  uint32_t technical_remaining_ms = 0, automatic_remaining_ms = 0;
  uint32_t recovery_remaining_ms = 0, cycle_elapsed_ms = 0, run_remaining_ms = 0;
  uint32_t priming_remaining_ms = 0, priming_retry_remaining_ms = 0;
  float effective_return_min_c = 0;
  StartSource start_source = StartSource::LocalSupply;
  bool warm_loop = false, fault_latched = false;
};
class CirculationController {
 public:
  explicit CirculationController(const Config& config = {});
  const Snapshot& tick(uint64_t now, const Inputs& inputs);
  bool configure(const Config& config);
  bool acknowledge(uint64_t now);  // Cannot clear a backwards-clock fault.
  bool acknowledgeMaxRuntime(uint64_t now);
  void restoreCounters(const Counters& counters);
  const Config& config() const { return config_; }
  const Snapshot& snapshot() const { return out_; }
  StartReadiness readiness(uint64_t now, const Inputs& inputs) const; // Read-only diagnostics; never queues a request.
 private:
  Config config_{};
  Snapshot out_{};
  bool config_valid_ = true, initialized_ = false, stopped_once_ = false;
  bool target_tracking_ = false, recovery_tracking_ = false, ready_memory_ = false;
  bool latched_ = false, clock_fault_ = false;
  bool priming_tracking_ = false, priming_retry_ = false;
  Reason latched_reason_ = Reason::NoDemand;
  uint64_t last_tick_ = 0, boot_ms_ = 0, run_started_ = 0, stopped_ms_ = 0;
  uint64_t target_since_ = 0, healthy_since_ = 0, ready_since_ = 0;
  uint64_t priming_hot_since_ = 0, priming_retry_since_ = 0;
  uint64_t hygiene_session_ = 0, hygiene_blocked_session_ = 0;
  uint32_t run_limit_ms_ = 0;
  uint8_t automatic_timeouts_ = 0;
  void state(State state, Reason reason);
  void stop(uint64_t now, Reason reason, bool fault = false);
  void setFault(Reason reason, bool latch);
  ThermalLimit thermal_;
  bool thermal_cycle_ = false;
  bool warm(uint64_t now, const Inputs& in, bool hysteresis, bool reduced = false) const;
  StartSource startSource(uint64_t now, const Inputs& inputs) const;
};
const char* name(State state);
const char* name(Reason reason);
const char* name(StartSource source);
}
