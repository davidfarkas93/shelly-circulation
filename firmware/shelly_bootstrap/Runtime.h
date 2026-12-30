#pragma once
#include "ControllerCore.h"
#include "ControllerPersistence.h"
#include "AddonTransport.h"
#include "LocalButton.h"
#include <Arduino.h>
#include <Preferences.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

namespace circulation {
struct Transition {
  uint64_t at_ms = 0;
  State state = State::Idle;
  Reason reason = Reason::Boot;
  float supply_c = 0, return_c = 0;
  bool temperatures_valid = false;
};
struct RuntimeStatus {
  Snapshot controller{};
  StartReadiness start_readiness{};
  Config config{};
  Temperatures temperatures{};
  std::array<Transition, 32> log{};
  uint32_t log_cursor = 0, log_count = 0;
  bool task_running = false, persistence_ok = false, storage_fallback = false;
  bool maintenance_acknowledged = false;
  bool sensor_task_running = false,sensor_maintenance_acknowledged = false;
  uint32_t control_maintenance_epoch = 0,sensor_maintenance_epoch = 0;
  BusSnapshot sensor_bus{};
  SensorRoles sensor_roles{};
  bool operation_enabled = false,hardware_commissioned = false,button_pressed = false;
  uint64_t local_requests = 0,local_stops = 0;
  Context context{};
  bool comfort_window_open=false,review_mode=false;
  TankTemperature tank{};
  bool dhw_heating=false;uint64_t heating_expires_ms=0;
};
class Runtime {
 public:
  void earlyBootOff();
  bool begin();
  bool beginSensors();
  RuntimeStatus status();
  SubmitResult request(uint64_t id);
  SubmitResult pumpTest(uint64_t id);
  void stopPumpTest();
  void stop();
  bool setEnabled(bool enabled);
  bool acknowledge();
  bool acknowledgeMaxRuntime();
  bool configure(const Config& config);
  void updateTankTemperature(const TankTemperature& tank);
  void updateContext(const Context& context);
  void updateComfortWindow(bool open,uint64_t expires_ms,bool review=false);
  void updateHygiene(uint64_t session,uint64_t until);
  void updateDhwHeating(bool active,uint64_t expires_ms);
  bool configureSensorRoles(const SensorRoles& roles);
  bool maintenance(bool enabled, bool requireIdle = false);
  void persistIfDue();  // Called by web/Arduino task, never by control task.
  static uint64_t nowMs();
 private:
  static constexpr uint8_t kRelayPin = 5;  // Preserved from the installed 0.1.0 source.
  static constexpr uint8_t kButtonPin = 4;  // Gen4 stock GPIO evidence: docs/V1_ELESITES.md.
  SemaphoreHandle_t mutex_ = nullptr;
  Preferences storage_;
  CirculationController controller_{};
  TemperatureService temperatures_{};
  AddonTransport addon_{};
  SensorBus sensor_bus_{addon_};
  SensorRoles roles_{};
  DemandInputs demand_{};
  TankTemperature tank_{};
  uint64_t hygiene_session_=0,hygiene_until_=0;
  Context context_{};
  bool review_mode_=false,dhw_heating_=false;uint64_t heating_expires_=0;
  bool comfort_window_open_=false;uint64_t comfort_expires_=0,last_auto_attempt_=0;
  RuntimeStatus published_{};
  WriteLimiter config_limiter_{10000}, counters_limiter_{300000};
  WriteLimiter sensor_roles_limiter_{10000};
  WriteLimiter enable_limiter_{10000};
  bool maintenance_ = false;
  uint32_t maintenance_epoch_ = 0;
  bool stop_test_requested_ = false;
  bool stop_requested_ = false,operation_enabled_ = false;
  LocalButton button_{};
  uint64_t button_request_id_ = 0x8000000000000000ULL;
  StoredRecord last_saved_counters_{};
  static void taskEntry(void* self);
  static void sensorTaskEntry(void* self);
  void run();
  void runSensors();
};
}
