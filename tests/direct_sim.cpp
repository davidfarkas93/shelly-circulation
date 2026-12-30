// Compile the production updater against in-memory network, scheduler and slot adapters.
// No Wi-Fi, MQTT broker, actual HTTP transport or flash device can be reached.
#include "UpdatePolicy.h"
#include "host_mbed.h"
#include <algorithm>
#include <cassert>
#include <iostream>
#include <map>
#include <utility>
#include <vector>

struct String : std::string {
  using std::string::string;
  String(const std::string& s) : std::string(s) {}
  size_t lastIndexOf(char c) const { return rfind(c); }
  String substring(size_t start) const { return substr(start); }
};

static uint64_t now = 100;
static int nonce = 0, downloads = 0, activated = 0, aborted = 0;
static bool corrupt = false, badRedirect = false;
static std::string metadata, image, written;
namespace circulation {
struct Runtime {
  bool busy = false, reserved = false;
  static uint64_t nowMs() { return now; }
  bool maintenance(bool on, bool idle = false) {
    if (on && (!idle || busy)) return false;
    reserved = on;
    return true;
  }
};
}
struct EnergyService {
  String root = "circulation/update/shelly_circulation_" + std::string(12, 'a');
  bool enabled = false, queued = false;
  unsigned generation = 1;
  release::Command command;
  std::map<String, String> messages;
  const String& updateRoot() const { return root; }
  bool mqttConnected() const { return true; }
  bool installEnabled() const { return enabled; }
  unsigned mqttGeneration() const { return generation; }
  bool publish(String topic, String data, int qos, bool retained) {
    assert(qos == 1 && retained);
    messages[topic] = data;
    return true;
  }
  void send(const std::string& value) {
    queued = command.capture(value.data(), value.size(), value.size(), false, false, generation, now);
  }
  bool readInstall(release::Command& out) {
    out = command;
    return std::exchange(queued, false);
  }
};

constexpr int pdPASS=1, ESP_OK=0, HTTP_EVENT_ON_HEADER=1, MALLOC_CAP_8BIT=1;
int esp_random() { return ++nonce; }
size_t heap_caps_get_largest_free_block(int) { return 80000; }
struct { size_t getFreeHeap() { return 100000; } } ESP;
int xTaskCreate(void (*run)(void*), const char*, int, void* arg, int, void*) { run(arg); return pdPASS; }
void vTaskDelete(void*) {}
using esp_err_t = int;
constexpr int esp_crt_bundle_attach=1;
struct esp_http_client_event_t {
  int event_id;
  const char *header_key, *header_value;
  void* user_data;
};
struct esp_http_client_config_t {
  const char* url;
  int crt_bundle_attach, timeout_ms, buffer_size, buffer_size_tx;
  bool disable_auto_redirect;
  esp_err_t (*event_handler)(esp_http_client_event_t*);
  void* user_data;
};
struct Connection {
  esp_http_client_config_t config;
  int status = 200;
  std::string data;
  size_t pos = 0;
};
using esp_http_client_handle_t = Connection*;
Connection* esp_http_client_init(esp_http_client_config_t* c) {
  assert(c->disable_auto_redirect && c->crt_bundle_attach && c->timeout_ms > 0);
  return new Connection{*c};
}
void esp_http_client_cleanup(Connection* c) { delete c; }
int esp_http_client_open(Connection*, int) { return ESP_OK; }
int esp_http_client_fetch_headers(Connection* c) {
  std::string url=c->config.url;
  if (url == std::string(release::releases)+"latest/download/firmware-ota.json") {
    c->status=302;
    esp_http_client_event_t ev{HTTP_EVENT_ON_HEADER,"Location",
       badRedirect ? "https://example.invalid/x" : "https://release-assets.githubusercontent.com/meta",
       c->config.user_data};
    c->config.event_handler(&ev);
  } else if (url == "https://release-assets.githubusercontent.com/meta") {
    c->data=metadata;
  } else {
    assert(url == std::string(release::releases)+"download/v1.8.0/firmware-ota.bin");
    ++downloads;
    c->data=image;
    if (corrupt) c->data.back() ^= 1;
  }
  return c->data.size();
}
int esp_http_client_get_status_code(Connection* c) { return c->status; }
int esp_http_client_read(Connection* c, char* dest, int len) {
  size_t n = std::min({size_t(len), size_t(41), c->data.size()-c->pos});
  memcpy(dest, c->data.data()+c->pos, n);
  c->pos+=n;
  return n;
}
bool esp_http_client_is_complete_data_received(Connection* c) { return c->pos == c->data.size(); }

constexpr unsigned ESP_IMAGE_HEADER_MAGIC=0xe9, ESP_CHIP_ID_ESP32C6=13,
                   ESP_APP_DESC_MAGIC_WORD=0xabcd5432, OTA_WITH_SEQUENTIAL_WRITES=1;
struct esp_image_header_t { unsigned char magic, pad[11]; uint16_t chip_id; unsigned char tail[10]; };
struct esp_image_segment_header_t { unsigned char pad[8]; };
using esp_ota_handle_t = int;
struct esp_partition_t { size_t size=release::maxBytes; } slot;
esp_partition_t* esp_ota_get_next_update_partition(void*) { return &slot; }
int esp_ota_begin(const esp_partition_t*, int, int* handle) { written.clear(); *handle=1; return ESP_OK; }
int esp_ota_write(int, const unsigned char* data, size_t n) {
  written.append(reinterpret_cast<const char*>(data),n);
  return ESP_OK;
}
void esp_ota_abort(int) { ++aborted; }
int esp_ota_end(int) { assert(written==image); return ESP_OK; }
int esp_ota_set_boot_partition(const esp_partition_t*) { ++activated; return ESP_OK; }

#include "DirectUpdate.cpp"

std::string value(const std::string& text, const char* field) {
  auto doc=cJSON_Parse(text.c_str());
  assert(doc);
  auto item=cJSON_GetObjectItemCaseSensitive(doc, field);
  std::string answer = cJSON_IsString(item) ? item->valuestring : "";
  cJSON_Delete(doc);
  return answer;
}

int main() {
  std::getline(std::cin,metadata);
  image.resize(2048);
  std::cin.read(image.data(),image.size());
  EnergyService bus;
  circulation::Runtime runtime;
  DirectUpdate update;
  auto poll=[&]() { return update.poll(bus,runtime,"1.7.1",true); };
  String config="homeassistant/update/shelly_circulation_"+std::string(12,'a')+"/firmware/config";
  auto field=[&](const char* name){ return value(bus.messages.at(config),name); };
  badRedirect=true;
  assert(!poll() && !poll());
  assert(bus.messages.at(bus.root+"/availability")=="offline" && !downloads);
  badRedirect=false;
  now+=600001;
  assert(!poll() && !poll());
  assert(field("command_topic").empty() && !downloads);
  assert(value(bus.messages.at(bus.root+"/state"),"latest_version")=="1.8.0");
  bus.enabled=true;
  ++bus.generation;
  assert(!poll());
  assert(field("command_topic")==bus.root+"/install");
  auto stale=field("payload_install");
  assert(stale.find("install:1.8.0:")==0);
  bus.send(stale);
  ++bus.generation;
  assert(!poll() && !downloads);
  runtime.busy=true;
  bus.send(field("payload_install"));
  assert(!poll() && !downloads && !runtime.reserved);
  runtime.busy=false;
  now+=5001;
  assert(!poll());
  corrupt=true;
  bus.send(field("payload_install"));
  assert(!poll() && update.installing() && runtime.reserved);
  assert(!poll() && !runtime.reserved && aborted==1 && !activated);
  corrupt=false;
  now+=600001;
  assert(!poll() && !poll() && downloads==1);
  bus.send(field("payload_install"));
  assert(!poll() && update.installing() && runtime.reserved);
  assert(poll() && activated==1 && downloads==2);
  DirectUpdate reboot;
  ++bus.generation;
  for (int i=0;i<2;++i) assert(!reboot.poll(bus,runtime,"1.8.0",true));
  assert(value(bus.messages.at(bus.root+"/state"),"installed_version")=="1.8.0");
  assert(field("command_topic").empty() && downloads==2);
  std::cout << "PASS direct updater discovery, reconnect, interlocks, failed transfer and simulated reboot\n";
}
