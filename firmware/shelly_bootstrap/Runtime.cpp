#include "UpdatePolicy.h"
#include "Runtime.h"
#include <esp_timer.h>
#include <cstring>

namespace circulation {
uint64_t Runtime::nowMs() { return uint64_t(esp_timer_get_time()) / 1000; }
void Runtime::earlyBootOff() {
  digitalWrite(kRelayPin, LOW);
  pinMode(kButtonPin,INPUT_PULLUP);
  pinMode(kRelayPin, OUTPUT);
  digitalWrite(kRelayPin, LOW);
}
bool Runtime::begin() {
  mutex_ = xSemaphoreCreateMutex();
  if (!mutex_) return false;
  bool store_ok = storage_.begin("circ-v1", false);
  published_.persistence_ok = store_ok;
  if (store_ok) {
    uint8_t buffer[384];
    size_t config_size = storage_.getBytesLength("config");
    if (config_size) {
      Config loaded;
      if (config_size > sizeof(buffer) || storage_.getBytes("config",buffer,config_size) != config_size ||
          !decodeConfig(buffer,config_size,loaded)) published_.storage_fallback = true;
      else controller_.configure(loaded);
    }
    size_t counter_size = storage_.getBytesLength("counters");
    if (counter_size) {
      Counters loaded;
      if (counter_size > sizeof(buffer) || storage_.getBytes("counters",buffer,counter_size) != counter_size ||
          !decodeCounters(buffer,counter_size,loaded)) published_.storage_fallback = true;
      else controller_.restoreCounters(loaded);
    }
    size_t roles_size=storage_.getBytesLength("sensors");
    if(roles_size && (roles_size>sizeof(buffer) || storage_.getBytes("sensors",buffer,roles_size)!=roles_size ||
                     !decodeRoles(buffer,roles_size,roles_))) published_.storage_fallback=true;
    size_t enabled_size=storage_.getBytesLength("enabled");
    if(enabled_size && (enabled_size>sizeof(buffer) || storage_.getBytes("enabled",buffer,enabled_size)!=enabled_size ||
                        !decodeEnabled(buffer,enabled_size,operation_enabled_))) {
      operation_enabled_=false;
      published_.storage_fallback=true;
    }
    if(!validRoles(roles_)) operation_enabled_=false;
  }
  published_.sensor_roles=roles_;
  published_.operation_enabled=operation_enabled_;
  published_.hardware_commissioned=validRoles(roles_);
  last_saved_counters_ = encodeCounters(controller_.snapshot().counters);
  published_.config = controller_.config();
  published_.controller = controller_.snapshot();
  TaskHandle_t task = nullptr;
  auto result = xTaskCreate(taskEntry,"circ-control",4096,this,3,&task);
  published_.task_running = result == pdPASS;
  return published_.task_running;
}
bool Runtime::beginSensors() {
  if(!mutex_ || !published_.task_running) return false;
  addon_.begin();  // Serial.end() before taking over UART0 TX / GPIO16 as RX.
  TaskHandle_t task=nullptr;
  auto result=xTaskCreate(sensorTaskEntry,"circ-sensors",4096,this,1,&task);
  xSemaphoreTake(mutex_,portMAX_DELAY);
  published_.sensor_task_running=result==pdPASS;
  xSemaphoreGive(mutex_);
  return result==pdPASS;
}
void Runtime::sensorTaskEntry(void* self) { static_cast<Runtime*>(self)->runSensors(); }
void Runtime::runSensors() {
  for(;;) {
    xSemaphoreTake(mutex_,portMAX_DELAY);
    bool paused=maintenance_;
    uint32_t epoch=maintenance_epoch_;
    xSemaphoreGive(mutex_);
    uint64_t now=nowMs();
    if(paused) sensor_bus_.cancel(now); else sensor_bus_.tick(now);
    auto bus=sensor_bus_.snapshot(now);
    xSemaphoreTake(mutex_,portMAX_DELAY);
    published_.sensor_maintenance_acknowledged=paused;
    published_.sensor_maintenance_epoch=epoch;
    published_.sensor_bus=bus;
    published_.sensor_roles=roles_;
    for(bool supply:{true,false}) {
      const auto& rom=supply ? roles_.supply : roles_.returned;
      bool found=false;
      if(!validRom(rom)) { temperatures_.unavailable(supply,SensorError::Unassigned); continue; }
      for(size_t i=0;i<bus.count;++i) if(bus.devices[i].rom==rom) {
        found=true;
        const auto& reading=bus.devices[i];
        if(reading.error!=SensorError::None) temperatures_.unavailable(supply,reading.error);
        else temperatures_.submit(supply,reading.c,reading.conversion_id,reading.measured_ms,true,true,false);
      }
      if(!found) temperatures_.unavailable(supply,SensorError::Missing);
    }
    xSemaphoreGive(mutex_);
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
void Runtime::taskEntry(void* self) { static_cast<Runtime*>(self)->run(); }
void Runtime::run() {
  TickType_t wake = xTaskGetTickCount();
  uint64_t logged_transition = UINT64_MAX;
  for (;;) {
    xSemaphoreTake(mutex_,portMAX_DELAY);
    uint64_t now = nowMs();
    bool pressed=digitalRead(kButtonPin)==LOW;
    auto button_event=button_.update(pressed,now);
    published_.button_pressed=pressed;
    if(button_event==ButtonEvent::Request) {
      ++published_.local_requests;
      demand_.submit(DemandSource::Manual,++button_request_id_,5000,now);
    } else if(button_event==ButtonEvent::Stop) {
      ++published_.local_stops;
      demand_.clear(); stop_requested_=true;
    }
    Inputs input;
    input.temperatures = temperatures_.snapshot(now,controller_.config().sensor_max_age_ms);
    input.tank = tank_;
    input.context=context_;
    input.hygiene_session=hygiene_session_;input.hygiene_until_ms=hygiene_until_;
    input.comfort_window_open=comfort_window_open_ && now<comfort_expires_;
    input.review_mode=review_mode_ && now<comfort_expires_;
    input.request = demand_.take(now);
    if(published_.sensor_bus.count==2) {
      const auto& a=published_.sensor_bus.devices[0];
      const auto& b=published_.sensor_bus.devices[1];
      input.diagnostic_temperatures={{a.c,a.measured_ms,a.conversion_id,a.error},{b.c,b.measured_ms,b.conversion_id,b.error}};
    }
    input.diagnostic_stop=stop_test_requested_;
    stop_test_requested_=false;
    input.hardware_commissioned = validRoles(roles_);
    input.operation_enabled=operation_enabled_;
    input.operator_stop=stop_requested_;
    stop_requested_=false;
    input.maintenance = maintenance_;
    if(input.request.source==DemandSource::None && !controller_.snapshot().pump_running && input.comfort_window_open &&
       controller_.config().predictive_enabled && controller_.config().automatic_enabled && now-last_auto_attempt_>=1000 &&
       !(now<context_.expires_ms && context_.occupancy==Occupancy::Away)) {
      const auto ready=controller_.readiness(now,input);
      if(ready.manual_block==Reason::NoDemand && !ready.automatic_remaining_ms && !(input.review_mode && input.temperatures.supply.c>=34 && input.temperatures.returned.c>=34)) {
        input.request={DemandSource::Predicted,now,now+1000,now+1};last_auto_attempt_=now;
      }
    }
    const auto& snapshot = controller_.tick(now,input);
    // This is the sole runtime owner of the physical relay GPIO.
    digitalWrite(kRelayPin,snapshot.pump_running ? HIGH : LOW);
    published_.maintenance_acknowledged = maintenance_;
    published_.control_maintenance_epoch=maintenance_epoch_;
    published_.controller = snapshot;
    published_.tank=tank_;published_.dhw_heating=dhw_heating_;published_.heating_expires_ms=heating_expires_;published_.review_mode=input.review_mode;
    published_.context=input.context;published_.comfort_window_open=input.comfort_window_open;
    published_.start_readiness=controller_.readiness(now,input);
    published_.config = controller_.config();
    published_.temperatures = input.temperatures;
    published_.hardware_commissioned=input.hardware_commissioned;
    published_.operation_enabled=operation_enabled_;
    bool log = logged_transition != snapshot.transitions;
    if (log) {
      logged_transition = snapshot.transitions;
      auto& event = published_.log[published_.log_cursor];
      event = {now,snapshot.state,snapshot.reason,input.temperatures.supply.c,input.temperatures.returned.c,
               input.temperatures.supply.valid(now,controller_.config().sensor_max_age_ms) &&
               input.temperatures.returned.valid(now,controller_.config().sensor_max_age_ms)};
      published_.log_cursor = (published_.log_cursor + 1) % published_.log.size();
      if (published_.log_count < published_.log.size()) ++published_.log_count;
    }
    // Serial can itself block: the actual safety loop must never write to it.
    xSemaphoreGive(mutex_);
    vTaskDelayUntil(&wake,pdMS_TO_TICKS(20));
  }
}
RuntimeStatus Runtime::status() {
  if (!mutex_) return published_;
  xSemaphoreTake(mutex_,portMAX_DELAY);
  auto result = published_;
  xSemaphoreGive(mutex_);
  return result;
}
void Runtime::updateContext(const Context& context) {
  if(!mutex_)return;xSemaphoreTake(mutex_,portMAX_DELAY);context_=context;xSemaphoreGive(mutex_);
}
void Runtime::updateComfortWindow(bool open,uint64_t expires_ms,bool review) {
  if(!mutex_)return;xSemaphoreTake(mutex_,portMAX_DELAY);comfort_window_open_=open;comfort_expires_=expires_ms;review_mode_=review;xSemaphoreGive(mutex_);
}
void Runtime::updateDhwHeating(bool active,uint64_t expires_ms) {
 if(!mutex_)return;xSemaphoreTake(mutex_,portMAX_DELAY);dhw_heating_=active;heating_expires_=expires_ms;xSemaphoreGive(mutex_);
}
void Runtime::updateTankTemperature(const TankTemperature& tank) {
  if(!mutex_)return;
  xSemaphoreTake(mutex_,portMAX_DELAY);
  tank_=tank;
  xSemaphoreGive(mutex_);
}
SubmitResult Runtime::request(uint64_t id) {
  if (!mutex_) return SubmitResult::Busy;
  xSemaphoreTake(mutex_,portMAX_DELAY);
  auto result = demand_.submit(DemandSource::Manual,id,5000,nowMs());
  xSemaphoreGive(mutex_);
  return result;
}
SubmitResult Runtime::pumpTest(uint64_t id) {
  if(!mutex_) return SubmitResult::Busy;
  xSemaphoreTake(mutex_,portMAX_DELAY);
  auto result=controller_.snapshot().pump_running || maintenance_ ? SubmitResult::Busy :
    demand_.submit(DemandSource::DiagnosticTest,id,5000,nowMs());
  xSemaphoreGive(mutex_);
  return result;
}
void Runtime::stopPumpTest() {
  if(!mutex_) return;
  xSemaphoreTake(mutex_,portMAX_DELAY);
  demand_.clear(); stop_test_requested_=true;
  xSemaphoreGive(mutex_);
}
void Runtime::stop() {
  if(!mutex_) return;
  xSemaphoreTake(mutex_,portMAX_DELAY);
  demand_.clear(); stop_requested_=true;
  xSemaphoreGive(mutex_);
}
bool Runtime::setEnabled(bool enabled) {
  if(!mutex_) return false;
  xSemaphoreTake(mutex_,portMAX_DELAY);
  auto temperatures=temperatures_.snapshot(nowMs(),controller_.config().sensor_max_age_ms);
  bool eligible=!maintenance_;
  if(enabled) eligible &= !controller_.snapshot().pump_running && validRoles(roles_) &&
      temperatures.supply.valid(nowMs(),controller_.config().sensor_max_age_ms) &&
      temperatures.returned.valid(nowMs(),controller_.config().sensor_max_age_ms) &&
      temperatures.supply.c<controller_.config().over_temperature_c && temperatures.returned.c<controller_.config().over_temperature_c &&
      enable_limiter_.due(nowMs(),true);
  bool already=operation_enabled_==enabled;
  bool running=controller_.snapshot().pump_running;
  bool can_store=published_.persistence_ok;
  if(enabled) eligible &= can_store;
  if(!enabled) { operation_enabled_=false; demand_.clear(); stop_requested_=true; }
  xSemaphoreGive(mutex_);
  if(already && (enabled || !running)) return true;
  if(!eligible) return false;
  if(!maintenance(true)) { maintenance(false); return false; }
  auto record=encodeEnabled(enabled);
  bool saved=already || (can_store && storage_.putBytes("enabled",record.bytes.data(),record.size)==record.size);
  xSemaphoreTake(mutex_,portMAX_DELAY);
  if(saved) { operation_enabled_=enabled; enable_limiter_.committed(nowMs()); }
  published_.operation_enabled=operation_enabled_;
  xSemaphoreGive(mutex_);
  maintenance(false);
  return saved;
}
bool Runtime::acknowledge() {
  if (!mutex_) return false;
  xSemaphoreTake(mutex_,portMAX_DELAY);
  bool result = controller_.acknowledge(nowMs());
  xSemaphoreGive(mutex_);
  return result;
}
bool Runtime::acknowledgeMaxRuntime() {
  if (!mutex_) return false;
  xSemaphoreTake(mutex_, portMAX_DELAY);
  const bool result = !maintenance_ && controller_.acknowledgeMaxRuntime(nowMs());
  xSemaphoreGive(mutex_);
  return result;
}
bool Runtime::configure(const Config& config) {
  if (!mutex_ || !validConfig(config) || !published_.persistence_ok) return false;
  auto record = encodeConfig(config);
  // Reserve maintenance before writing flash; do not hold the control mutex
  // across a potentially blocking NVS operation.
  xSemaphoreTake(mutex_,portMAX_DELAY);
  uint64_t now = nowMs();
  bool eligible = !controller_.snapshot().pump_running && !maintenance_ && config_limiter_.due(now,true);
  if (eligible) maintenance_ = true;
  xSemaphoreGive(mutex_);
  if (!eligible) return false;
  bool saved = storage_.putBytes("config",record.bytes.data(),record.size) == record.size;
  xSemaphoreTake(mutex_,portMAX_DELAY);
  bool result = saved && controller_.configure(config);
  if (result) { config_limiter_.committed(now); published_.config = config; }
  maintenance_ = false;
  xSemaphoreGive(mutex_);
  return result;
}
bool Runtime::maintenance(bool enabled, bool requireIdle) {
  if (!mutex_) return false;
  xSemaphoreTake(mutex_,portMAX_DELAY);
  // Reserve the relay under the same lock used by the control tick. A request
  // received during an active cycle must never interrupt it to start an OTA.
  if (requireIdle && (maintenance_ || !release::idle(published_, Reason::NoDemand))) {
    xSemaphoreGive(mutex_);
    return false;
  }
  maintenance_ = enabled;
  uint32_t epoch=++maintenance_epoch_;
  demand_.clear();
  xSemaphoreGive(mutex_);
  if (!enabled) return true;
  uint64_t started = nowMs();
  while (nowMs()-started < 250) {
    // Published state is updated only AFTER the owner has written the GPIO.
    auto current = status();
    if (current.task_running && current.maintenance_acknowledged && !current.controller.pump_running &&
        current.control_maintenance_epoch==epoch &&
        (!current.sensor_task_running || (current.sensor_maintenance_acknowledged && current.sensor_maintenance_epoch==epoch))) return true;
    delay(5);
  }
  if (requireIdle) maintenance(false);
  return false;
}
bool Runtime::configureSensorRoles(const SensorRoles& roles) {
  if(!mutex_ || !validRoles(roles) || !published_.persistence_ok) return false;
  xSemaphoreTake(mutex_,portMAX_DELAY);
  if(operation_enabled_) { xSemaphoreGive(mutex_); return false; }  // Role swaps require explicit disable first.
  uint64_t now=nowMs();
  bool eligible=!controller_.snapshot().pump_running && !maintenance_ && sensor_roles_limiter_.due(now,true);
  bool supply_found=false,return_found=false;
  for(size_t i=0;i<published_.sensor_bus.count;++i) {
    supply_found|=published_.sensor_bus.devices[i].rom==roles.supply;
    return_found|=published_.sensor_bus.devices[i].rom==roles.returned;
  }
  eligible &= supply_found && return_found;
  if(eligible) maintenance_=true;
  xSemaphoreGive(mutex_);
  if(!eligible) return false;
  auto record=encodeRoles(roles);
  bool saved=storage_.putBytes("sensors",record.bytes.data(),record.size)==record.size;
  xSemaphoreTake(mutex_,portMAX_DELAY);
  if(saved) {
    roles_=roles;
    published_.sensor_roles=roles;
    temperatures_=TemperatureService{};  // Old role/sequence must never leak into the new role.
    sensor_roles_limiter_.committed(now);
  }
  maintenance_=false;
  xSemaphoreGive(mutex_);
  return saved;
}
void Runtime::persistIfDue() {
  if (!mutex_ || !published_.persistence_ok) return;
  auto current = status();
  if (current.controller.pump_running || maintenance_) return;
  auto record = encodeCounters(current.controller.counters);
  bool dirty = record.size != last_saved_counters_.size || std::memcmp(record.bytes.data(),last_saved_counters_.bytes.data(),record.size) != 0;
  uint64_t now = nowMs();
  if (!counters_limiter_.due(now,dirty)) return;
  if (storage_.putBytes("counters",record.bytes.data(),record.size) == record.size) {
    last_saved_counters_ = record;
    counters_limiter_.committed(now);
  }
}
}

void circulation::Runtime::updateHygiene(uint64_t session,uint64_t until){
  if(!mutex_)return; xSemaphoreTake(mutex_,portMAX_DELAY);hygiene_session_=session;hygiene_until_=until;xSemaphoreGive(mutex_);
}
