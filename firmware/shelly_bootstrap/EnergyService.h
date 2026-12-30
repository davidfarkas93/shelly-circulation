#pragma once
#include "EnergyModel.h"
#include "UpdatePolicy.h"
#include "AwayInput.h"
#include "HygieneLease.h"
#include "Runtime.h"
#include "LearningService.h"
#include <WebServer.h>
#include <Preferences.h>
#include <mqtt_client.h>
#include <freertos/queue.h>
#include <atomic>
class EnergyService {
 public:
  void begin(bool migration);
  void poll(circulation::Runtime& runtime,bool time_valid,int64_t proxy_utc=0);
  String json();
  String csv();
  const String& updateRoot() const { return update_root_; }
  bool installEnabled() const {
    return updates_ && release::allowedControl(network_.install, network_.tls,
      !network_.user.isEmpty() && !network_.password.isEmpty(), migration_);
  }
  bool readInstall(release::Command& command) {
    return updates_ && xQueueReceive(updates_, &command, 0) == pdTRUE;
  }
  bool mqttConnected()const{return connected_.load();}
  uint32_t mqttGeneration()const{return generation_.load();}
  bool publish(const String& topic,const String& payload,int qos,bool retained);
  const circulation::EnergyData& data()const{return model_.data();}
  circulation::EnergyEstimate currentEstimate()const{return model_.estimate(circulation::Runtime::nowMs(),clock());}
  circulation::ExternalEnergyValue tankInput()const{return model_.input(circulation::EnergyInput::Tank);}
  bool tankFresh()const{return connected_&&model_.fresh(circulation::EnergyInput::Tank,circulation::Runtime::nowMs(),clock());}
  void configure(WebServer& server,circulation::Runtime& runtime);
  void importReference(WebServer& server,circulation::Runtime& runtime);
 private:
  struct Message { circulation::EnergyInput kind{};double value=0;int64_t utc=0;uint64_t received_ms=0;uint32_t generation=0;bool away=false,hygiene=false;int64_t session=0;bool fault_ack=false; };
  struct Network { bool enabled=false,tls=false,install=false;String host,user,password;uint16_t port=1883; } network_;
  circulation::EnergyModel model_{};
  circulation::AwayInput away_{};
  circulation::HygieneLease hygiene_{};
  Preferences preferences_;
  esp_mqtt_client_handle_t client_=nullptr;
  bool migration_ = false;
  String update_root_, install_topic_;
  QueueHandle_t updates_ = nullptr;
  QueueHandle_t queue_=nullptr;
  std::atomic<bool> connected_{false},overflow_{false};
  std::atomic<uint32_t> generation_{0},malformed_{0};
  uint32_t observed_generation_=0,accepted_=0,rejected_=0,saved_revision_=0,writes_=0;
  uint64_t last_poll_=0,last_write_=0,dirty_since_=0,blocked_until_=0;
  bool time_valid_=false,storage_ok_=false,write_ok_=true,fallback_=false,network_store_ok_=false;
  int64_t last_proxy_utc_=0;bool proxy_initialized_=false;
  const char* last_input_result_="NONE";
  const char* last_fault_ack_result_="NONE";
  std::array<uint8_t,circulation::EnergyModel::kStorageSize> record_{};
  std::array<char,385> incoming_{};
  size_t incoming_size_=0,expected_size_=0;
  circulation::EnergyInput incoming_kind_{};bool incoming_away_=false,incoming_hygiene_=false,incoming_retained_=false,incoming_fault_ack_=false;
  static void eventThunk(void* self,esp_event_base_t base,int32_t id,void* event);
  void event(int32_t id,esp_mqtt_event_handle_t event);
  bool startNetwork();
  bool save();
  circulation::EnergyClock clock()const;
};
