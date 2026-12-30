#include "DirectUpdate.h"
#include "EnergyService.h"
#include "ReleaseManifest.h"
#include <esp_app_format.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_ota_ops.h>
#include <esp_random.h>
#include <esp_heap_caps.h>
#include <strings.h>

namespace {
using circulation::Runtime;
constexpr uint64_t hour = 3600000;

class Download {
  std::string url_, redirect_;
  esp_http_client_handle_t client_ = nullptr;
  uint64_t deadline_;
  static esp_err_t event(esp_http_client_event_t* e) {
    if (e->event_id == HTTP_EVENT_ON_HEADER && e->header_key && e->header_value &&
        !strcasecmp(e->header_key, "Location") && strlen(e->header_value) <= 3072)
      static_cast<Download*>(e->user_data)->redirect_ = e->header_value;
    return ESP_OK;
  }
 public:
  explicit Download(const std::string& path, uint64_t budget)
      : url_(release::releases + path), deadline_(Runtime::nowMs() + budget) {}
  ~Download() { if (client_) esp_http_client_cleanup(client_); }
  size_t length = 0;
  bool open(size_t expected) {
    for (int hop = 0; hop < 4; ++hop) {
      if (!release::allowedUrl(url_) || Runtime::nowMs() >= deadline_) return false;
      esp_http_client_config_t config{};
      config.url = url_.c_str();
      config.crt_bundle_attach = esp_crt_bundle_attach;
      config.disable_auto_redirect = true;
      config.event_handler = event;
      config.user_data = this;
      config.timeout_ms = 7000;
      config.buffer_size = 2048;
      config.buffer_size_tx = 3584;
      redirect_.clear();
      client_ = esp_http_client_init(&config);
      if (!client_ || esp_http_client_open(client_, 0) != ESP_OK) return false;
      auto bytes = esp_http_client_fetch_headers(client_);
      int code = esp_http_client_get_status_code(client_);
      if (code == 200) {
        if (bytes <= 0 || (expected ? bytes != int64_t(expected) : bytes > 2048)) return false;
        length = size_t(bytes);
        return true;
      }
      if ((code != 301 && code != 302 && code != 303 && code != 307 && code != 308) ||
          redirect_.empty()) return false;
      esp_http_client_cleanup(client_);
      client_ = nullptr;
      url_ = redirect_;
    }
    return false;
  }
  int read(unsigned char* buf, size_t n) {
    if (Runtime::nowMs() >= deadline_) return -1;
    return esp_http_client_read(client_, reinterpret_cast<char*>(buf), n);
  }
  bool complete() const {
    return Runtime::nowMs() < deadline_ && esp_http_client_is_complete_data_received(client_);
  }
};

bool latest(const char* running, release::Offer& offer) {
  Download source("latest/download/firmware-ota.json", 45000);
  if (!source.open(0)) return false;
  std::string json(source.length, '\0');
  size_t pos = 0;
  while (pos < json.size()) {
    int n = source.read(reinterpret_cast<unsigned char*>(&json[pos]), json.size() - pos);
    if (n <= 0) return false;
    pos += n;
  }
  return source.complete() && release::manifest(json, running, offer);
}

class Slot {
  const esp_partition_t* partition_ = nullptr;
  esp_ota_handle_t handle_ = 0;
  bool writing_ = false;
 public:
  ~Slot() { if (writing_) esp_ota_abort(handle_); }
  bool begin(const unsigned char* first, size_t size) {
    esp_image_header_t header{};
    uint32_t magic = 0;
    memcpy(&header, first, sizeof(header));
    memcpy(&magic, first + sizeof(header) + sizeof(esp_image_segment_header_t), sizeof(magic));
    if (header.magic != ESP_IMAGE_HEADER_MAGIC || header.chip_id != ESP_CHIP_ID_ESP32C6 ||
        magic != ESP_APP_DESC_MAGIC_WORD) return false;
    partition_ = esp_ota_get_next_update_partition(nullptr);
    writing_ = partition_ && size <= partition_->size &&
               esp_ota_begin(partition_, OTA_WITH_SEQUENTIAL_WRITES, &handle_) == ESP_OK;
    return writing_;
  }
  bool write(const unsigned char* data, size_t size) {
    return esp_ota_write(handle_, data, size) == ESP_OK;
  }
  bool activate() {
    writing_ = false;  // esp_ota_end consumes the handle on success or error.
    return esp_ota_end(handle_) == ESP_OK && esp_ota_set_boot_partition(partition_) == ESP_OK;
  }
};

bool install(const char* running, const release::Offer& offer) {
  SignedUpdate verifier;
  if (!offer.newer(running) || !verifier.begin(offer.proof.c_str(), offer.bytes, running, false))
    return false;
  Download source("download/v" + offer.version + "/firmware-ota.bin", 180000);
  Slot slot;
  return release::transfer(source, slot, verifier, offer.bytes);
}
}

void DirectUpdate::worker(void* arg) {
  auto& self = *static_cast<DirectUpdate*>(arg);
  auto outcome = Result::Failed;
  if (self.installing_) {
    if (install(self.current_, self.candidate_)) outcome = Result::Activated;
  } else if (latest(self.current_, self.candidate_)) outcome = Result::Verified;
  self.result_.store(outcome);
  vTaskDelete(nullptr);
}

bool DirectUpdate::launch(bool installing, const char* version) {
  if (ESP.getFreeHeap() < 72000 || heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < 24576)
    return false;
  installing_ = installing;
  current_ = version;
  candidate_ = installing ? offer_ : release::Offer{};
  result_.store(Result::Running);
  if (xTaskCreate(worker, "release", 12288, this, 1, nullptr) == pdPASS) return true;
  result_.store(Result::Idle);
  installing_ = false;
  return false;
}

bool DirectUpdate::publish(EnergyService& energy, const char* version) {
  const String& root = energy.updateRoot();
  String id = root.substring(root.lastIndexOf('/') + 1);
  if (id.length() != 31) return false;
  // Only device-generated IDs, validated stable versions and hex tokens enter discovery.
  String config = "{\"name\":\"Firmware update\",\"device_class\":\"firmware\",\"unique_id\":\"" +
      id + "_update\",\"device\":{\"identifiers\":[\"" + id + "\"]},\"state_topic\":\"" +
      root + "/state\",\"availability\":[{\"topic\":\"circulation/availability\"},{\"topic\":\"" +
      root + "/availability\"}],\"availability_mode\":\"all\"";
  if (!command_.empty()) config += ",\"command_topic\":\"" + root +
      "/install\",\"retain\":false,\"payload_install\":\"" + command_.c_str() + "\"";
  config += "}";
  if (!energy.publish("homeassistant/update/" + id + "/firmware/config", config, 1, true)) return false;
  if (!offer_.bytes) return energy.publish(root + "/availability", "offline", 1, true);
  String state = String("{\"installed_version\":\"") + version + "\",\"latest_version\":\"" +
      offer_.version.c_str() + "\",\"release_url\":\"" + release::releases + "tag/v" +
      offer_.version.c_str() + "\"}";
  return energy.publish(root + "/state", state, 1, true) &&
         energy.publish(root + "/availability", "online", 1, true);
}

bool DirectUpdate::poll(EnergyService& energy, Runtime& runtime, const char* running, bool clockValid) {
  auto now = Runtime::nowMs();
  auto result = result_.load();
  if (result == Result::Running) return false;
  if (result == Result::Activated) return true;
  if (result != Result::Idle) {
    result_.store(Result::Idle);
    if (installing_) {
      runtime.maintenance(false);
      installing_ = false;
    }
    if (result == Result::Verified) {
      offer_ = candidate_;
      refresh_ = now + 6 * hour;
    } else {
      offer_ = {};
      refresh_ = now + 600000;
    }
    announce_ = true;
    command_.clear();
  }
  if (generation_ != energy.mqttGeneration()) {
    generation_ = energy.mqttGeneration();
    command_.clear();
    announce_ = true;
    retryPublish_ = 0;
  }
  if (!energy.mqttConnected()) return false;
  if (!clockValid) {
    if (offer_.bytes) { offer_ = {}; command_.clear(); announce_ = true; refresh_ = 0; }
  } else if (now >= refresh_) {
    command_.clear();
    offer_ = {};
    announce_ = true;
    refresh_ = now + 600000;
    if (launch(false, running)) return false;
  }
  const bool enabled = clockValid && energy.installEnabled() && offer_.newer(running);
  if (enabled && command_.empty()) {
    char nonce[25];
    snprintf(nonce, sizeof(nonce), "%08lx%08lx%08lx", (unsigned long)esp_random(),
             (unsigned long)esp_random(), (unsigned long)esp_random());
    command_ = "install:" + offer_.version + ":" + nonce;
    announce_ = true;
  }
  if (announce_ && now >= retryPublish_) {
    announce_ = !publish(energy, running);
    retryPublish_ = now + 5000;
  }
  release::Command command;
  if (energy.readInstall(command) && enabled && !announce_ && command.matches(command_, generation_, now)) {
    command_.clear();
    announce_ = true;
    if (!runtime.maintenance(true, true)) return false;
    if (!energy.mqttConnected() ||
        energy.mqttGeneration() != generation_ || !launch(true, running)) {
      runtime.maintenance(false);
      return false;
    }
    energy.publish(energy.updateRoot() + "/availability", "offline", 1, true);
  }
  return false;
}
