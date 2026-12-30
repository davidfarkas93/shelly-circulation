#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <ESPmDNS.h>
#include <Update.h>
#include <esp_ota_ops.h>
#include <esp_app_format.h>
#include <esp_random.h>
#include <cerrno>
#include <cmath>
#include "Runtime.h"
#include "LearningService.h"
#include "LearningUi.h"
#include "DashboardUi.h"
#include "EnergyService.h"
#include "EnergyUi.h"
#include "HaTelemetry.h"
#include "HtmlStream.h"
#include "DeviceIdentity.h"
#include "SignedUpdate.h"
#include "DirectUpdate.h"
DirectUpdate directUpdate;

release::Identity deviceIdentity;
SignedUpdate signedUpdate;
bool provisioned = false;

bool loadIdentity() {
  Preferences store;
  if (!store.begin("circ-auth", migrationSeed == nullptr)) return false;
  bool ok = release::load(store, deviceIdentity, migrationSeed);
  store.end();
  return ok;
}

#if !CONFIG_IDF_TARGET_ESP32C6
#error "This firmware is exclusively for Shelly 1 Gen4 / ESP32-C6."
#endif

constexpr char VERSION[] = "1.9.0"; // x-release-please-version
constexpr char HOSTNAME[] = "shelly-circulation";
constexpr uint32_t WIFI_RETRY_MS = 30000;
constexpr uint32_t AP_FALLBACK_MS = 45000;
constexpr uint32_t AP_CLOSE_MS = 30000;
constexpr uint32_t UPLOAD_TIMEOUT_MS = 60000;

WebServer server(80);
Preferences preferences;
circulation::Runtime controllerRuntime;
LearningService learning;
EnergyService energy;
HaTelemetry haTelemetry;
String wifiSsid, wifiPassword, apName, csrfToken;
bool apRunning = false, mdnsRunning = false;
bool uploadAllowed = false, uploadStarted = false, uploadSuccess = false;
bool uploadSeen = false;
String uploadError;
size_t uploadExpected = 0, uploadReceived = 0;
uint32_t lastWifiAttempt = 0, disconnectedSince = 0, connectedSince = 0;
uint32_t lastUploadActivity = 0, restartAt = 0;
bool wasConnected = false;

String htmlEscape(const String &input) {
  String result;
  result.reserve(input.length() + 16);
  for (size_t i = 0; i < input.length(); ++i) {
    switch (input[i]) {
      case '&': result += F("&amp;"); break;
      case '<': result += F("&lt;"); break;
      case '>': result += F("&gt;"); break;
      case '"': result += F("&quot;"); break;
      case '\'': result += F("&#39;"); break;
      default: result += input[i];
    }
  }
  return result;
}

bool authenticate() {
  if (server.authenticate("admin", deviceIdentity.admin.c_str())) return true;
  server.requestAuthentication();
  return false;
}

bool validMutation() {
  if (!authenticate()) return false;
  if (server.arg("token") == csrfToken || server.header("X-OTA-Token") == csrfToken) return true;
  server.send(403, "text/plain", "Invalid token; reload the page.");
  return false;
}

String temperatureJson(const circulation::Temperature& temperature, uint64_t now, uint32_t maxAge) {
  return temperature.valid(now,maxAge) ? String(temperature.c,2) : String("null");
}

String romText(const circulation::Rom& rom) {
  if(!circulation::validRom(rom)) return "";
  char text[17]; circulation::formatRom(rom,text); return String(text);
}
String sensorStatusJson(const circulation::RuntimeStatus& status,uint64_t now) {
  const auto& bus=status.sensor_bus;
  String json="{\"bus_state\":\""+String(circulation::name(bus.state))+"\",\"count\":"+String(unsigned(bus.count));
  json+=",\"task_running\":"+String(status.sensor_task_running ? "true" : "false");
  json+=",\"crc_errors\":"+String(bus.crc_errors)+",\"search_errors\":"+String(bus.search_errors)+",\"conversion_errors\":"+String(bus.conversion_errors);
  json+=",\"device_limit\":"+String(bus.device_limit ? "true" : "false");
  json+=",\"busy_seen\":"+String(bus.busy_seen ? "true" : "false")+",\"last_poll_ready\":"+(bus.last_poll_ready ? "true" : "false");
  json+=",\"cancelled_conversions\":"+String(bus.cancelled_conversions);
  json+=",\"status_polls\":"+String(bus.status_polls)+",\"last_conversion_error\":\""+bus.last_conversion_error+"\"";
  json+=",\"roles\":{\"supply_rom\":\""+romText(status.sensor_roles.supply)+"\",\"return_rom\":\""+romText(status.sensor_roles.returned)+"\"},\"devices\":[";
  for(size_t i=0;i<bus.count;++i) {
    auto reading=bus.devices[i];
    if(reading.error==circulation::SensorError::None && (now<reading.measured_ms || now-reading.measured_ms>30000)) reading.error=circulation::SensorError::Stale;
    if(i) json+=',';
    json+="{\"rom\":\""+romText(reading.rom)+"\",\"temperature_c\":"+(reading.error==circulation::SensorError::None ? String(reading.c,2) : String("null"));
    json+=",\"health\":\""+String(circulation::name(reading.error))+"\",\"conversion_id\":"+String(reading.conversion_id);
    json+=",\"age_s\":"+(reading.conversion_id && now>=reading.measured_ms ? String((now-reading.measured_ms)/1000.0,1) : String("null"));
    json+=",\"externally_powered\":"+String(reading.externally_powered ? "true" : "false")+"}";
  }
  return json+"]}";
}
void handleSensorsStatus() {
  if(!authenticate()) return;
  server.sendHeader("Cache-Control","no-store");
  server.send(200,"application/json; charset=utf-8",sensorStatusJson(controllerRuntime.status(),circulation::Runtime::nowMs()));
}
void handleSensorRoles() {
  if(!validMutation()) return;
  if(controllerRuntime.status().operation_enabled) {
    server.send(409,"text/plain; charset=utf-8","Az érzékelőszerepek módosítása előtt tiltsd le a helyi vezérlést."); return;
  }
  circulation::SensorRoles roles;
  if(!circulation::parseRom(server.arg("supply_rom").c_str(),roles.supply) ||
     !circulation::parseRom(server.arg("return_rom").c_str(),roles.returned) || !circulation::validRoles(roles)) {
    server.send(400,"text/plain; charset=utf-8","Két különböző, érvényes érzékelőt válassz."); return;
  }
  if(!controllerRuntime.configureSensorRoles(roles)) {
    server.send(409,"text/plain; charset=utf-8","Nem menthető: hiányzó érzékelő, tárolóhiba, foglalt vezérlő vagy 10 másodperces íráskorlát."); return;
  }
  server.send(200,"text/plain; charset=utf-8","Érzékelőszerepek elmentve. A pumpaindítás továbbra is tiltott.");
}

void handleControllerStatus() {
  if (!authenticate()) return;
  auto status = controllerRuntime.status();
  const auto& c = status.controller;
  const auto& counts = c.counters;
  uint64_t now = circulation::Runtime::nowMs();
  auto number = [](uint64_t value) { char buffer[24]; snprintf(buffer,sizeof(buffer),"%llu",(unsigned long long)value); return String(buffer); };
  String json = "{\"firmware_version\":\"" + String(VERSION) + "\",\"pump_running\":" + (c.pump_running ? "true" : "false");
  String controllerId = WiFi.macAddress();
  controllerId.replace(":", "");
  controllerId.toLowerCase();
  json += ",\"return_trend_c\":" + (std::isfinite(c.return_trend_c) ? String(c.return_trend_c,2) : String("null"));
  json += ",\"thermal_proposal_s\":" + (c.thermal_proposal_ms ? String(c.thermal_proposal_ms/1000.0,1) : String("null"));
  json += ",\"thermal_proposals\":" + number(counts.thermal_proposals) + ",\"thermal_cycles\":" + number(counts.thermal_cycles);
  json += ",\"thermal_streak\":" + String(c.thermal_streak) + ",\"thermal_warning\":" + (c.thermalWarning() ? "true" : "false");
  json += ",\"controller_id\":\"shelly_circulation_" + controllerId + "\"";
  json += ",\"migration_build\":" + String(migrationSeed ? "true" : "false");
  json += ",\"hygiene_running\":"+String(c.hygiene_running?"true":"false");
  json += ",\"uptime_s\":" + number(now/1000);
  json += ",\"ha_telemetry_states_sent\":"+String(haTelemetry.publishedStates());
  json += ",\"free_heap_bytes\":"+String(ESP.getFreeHeap())+",\"min_free_heap_bytes\":"+String(ESP.getMinFreeHeap());
  json += ",\"diagnostic_running\":" + String(c.diagnostic_running ? "true" : "false");
  json += ",\"controller_state\":\"" + String(circulation::name(c.state)) + "\",\"reason\":\"" + circulation::name(c.reason) + "\"";
  json += ",\"last_start_reason\":\"" + String(circulation::name(c.last_start)) + "\",\"last_stop_reason\":\"" + circulation::name(c.last_stop) + "\"";
  json += ",\"fault_code\":\"" + String(c.fault==circulation::Reason::NoDemand ? "NONE" : circulation::name(c.fault));
  json += "\",\"last_fault\":\"" + String(c.last_fault==circulation::Reason::NoDemand ? "NONE" : circulation::name(c.last_fault)) + "\"";
  json += ",\"supply_temp_c\":" + temperatureJson(status.temperatures.supply,now,status.config.sensor_max_age_ms);
  json += ",\"return_temp_c\":" + temperatureJson(status.temperatures.returned,now,status.config.sensor_max_age_ms);
  bool sensorsValid = status.temperatures.supply.valid(now,status.config.sensor_max_age_ms) && status.temperatures.returned.valid(now,status.config.sensor_max_age_ms);
  json += ",\"temp_delta_c\":" + (sensorsValid ? String(status.temperatures.supply.c-status.temperatures.returned.c,2) : String("null"));
  json += ",\"sensor_health\":{\"supply\":\"" + String(circulation::name(status.temperatures.supply.error)) + "\",\"return\":\"" + circulation::name(status.temperatures.returned.error) + "\"}";
  json += ",\"degraded\":" + String(c.degraded ? "true" : "false");
  json += ",\"review_cycle\":"+String(c.review_cycle ? "true" : "false")+",\"review_mode\":"+(status.review_mode ? "true" : "false");
  json += ",\"last_cycle_duration_s\":" + String(c.last_cycle_ms/1000.0f,2);
  json += ",\"average_warmup_s\":" + String(c.average_warmup_ms/1000.0f,2);
  json += ",\"starts_total\":" + number(counts.starts_total) + ",\"runtime_total_s\":" + number(counts.runtime_total_ms/1000);
  json += ",\"manual_starts\":" + number(counts.manual_starts) + ",\"external_starts\":" + number(counts.external_starts)+",\"predictive_starts\":"+number(counts.predictive_starts);
  json += ",\"successful_cycles\":" + number(counts.successful_cycles) + ",\"timeout_cycles\":" + number(counts.timeout_cycles);
  json += ",\"blocked_ready\":" + number(counts.blocked_ready) + ",\"blocked_cooldown\":" + number(counts.blocked_cooldown);
  json += ",\"effective_demand_score\":" + String(c.effective_demand_score,2);
  json += ",\"learning_enabled\":"+String(learning.enabled() ? "true" : "false")+",\"predictive_start_enabled\":"+String(status.config.predictive_enabled?"true":"false")+",\"prediction_confidence\":null,\"next_predicted_window\":null";
  json += ",\"time_valid\":"+String(learning.timeValid() ? "true" : "false")+",\"starts_today\":null,\"runtime_today_s\":null,\"ha_hint_age_s\":null,\"network_status\":\"LOCAL_ONLY\"";
  json += ",\"wifi_connected\":" + String(WiFi.status()==WL_CONNECTED ? "true" : "false");
  json += ",\"operation_enabled\":" + String(status.operation_enabled ? "true" : "false");
  json += ",\"hardware_commissioned\":" + String(status.hardware_commissioned ? "true" : "false");
  json += ",\"sensor_adapter\":\"SHELLY_GEN4_SPLIT_ONEWIRE\",\"local_input_adapter\":\"ONBOARD_BUTTON_GPIO4\"";
  json += ",\"button_pressed\":" + String(status.button_pressed ? "true" : "false");
  json += ",\"local_requests\":" + number(status.local_requests) + ",\"local_stops\":" + number(status.local_stops);
  json += ",\"sensors\":" + sensorStatusJson(status,now);
  json += ",\"task_running\":" + String(status.task_running ? "true" : "false");
  json += ",\"persistence_ok\":" + String(status.persistence_ok ? "true" : "false") + ",\"storage_fallback\":" + (status.storage_fallback ? "true" : "false");
  const auto& cfg = status.config;
  json += ",\"config\":{\"min_run_s\":" + String(cfg.min_run_ms/1000) + ",\"max_run_s\":" + String(cfg.max_run_ms/1000);
  json += ",\"min_restart_interval_s\":" + String(cfg.min_restart_ms/1000) + ",\"target_delta_c\":" + String(cfg.target_delta_c,2);
  json += ",\"ready_return_min_c\":" + String(cfg.ready_return_min_c,2) + ",\"automatic_enabled\":" + (cfg.automatic_enabled ? "true" : "false") + ",\"priming_max_s\":"+String(cfg.priming_max_ms/1000)+",\"predictive_enabled\":"+String(cfg.predictive_enabled?"true":"false")
       +",\"thermal_control\":"+(cfg.thermal_control?"true":"false")+"}";
  bool ctxFresh=now<status.context.expires_ms;
  json+=",\"away_fresh\":"+String(ctxFresh?"true":"false")+",\"away_active\":"+String(ctxFresh&&status.context.occupancy==circulation::Occupancy::Away?"true":"false");
  json+=",\"comfort_window_open\":"+String(status.comfort_window_open?"true":"false");
  const auto& ready=status.start_readiness;
  auto seconds=[](uint32_t ms){return (ms+999)/1000;};
  json += ",\"start_readiness\":{\"manual_block_reason\":\""+String(circulation::name(ready.manual_block))+"\"";
  json += ",\"start_source\":\""+String(circulation::name(ready.start_source))+"\",\"priming\":"+String(c.priming?"true":"false");
  json += ",\"priming_remaining_s\":"+String(seconds(ready.priming_remaining_ms))+",\"priming_retry_remaining_s\":"+String(seconds(ready.priming_retry_remaining_ms));
  json += ",\"technical_remaining_s\":"+String(seconds(ready.technical_remaining_ms));
  json += ",\"automatic_cooldown_remaining_s\":"+String(seconds(ready.automatic_remaining_ms));
  json += ",\"sensor_recovery_remaining_s\":"+String(seconds(ready.recovery_remaining_ms));
  json += ",\"cycle_elapsed_s\":"+String(ready.cycle_elapsed_ms/1000)+",\"run_remaining_s\":"+String(seconds(ready.run_remaining_ms));
  json += ",\"warm_loop\":"+String(ready.warm_loop?"true":"false")+",\"fault_latched\":"+String(ready.fault_latched?"true":"false");
  json += ",\"supply_min_c\":"+String(cfg.supply_min_c,1)+",\"ready_return_min_c\":"+String(cfg.ready_return_min_c,1);
  json += ",\"effective_return_min_c\":"+String(ready.effective_return_min_c,2);
  json += ",\"next_scheduled_start\":null,\"mode\":\""+String(cfg.predictive_enabled?"ADAPTIVE_COMFORT":"MANUAL_DEMAND")+"\"}";
  json += ",\"events\":[";
  for (uint32_t i=0;i<status.log_count;++i) {
    const auto& event=status.log[(status.log_cursor+status.log.size()-status.log_count+i)%status.log.size()];
    if(i) json += ',';
    json += "{\"monotonic_ms\":" + number(event.at_ms) + ",\"state\":\"" + circulation::name(event.state) + "\",\"reason\":\"" + circulation::name(event.reason) + "\"";
    json += ",\"supply_c\":" + (event.temperatures_valid ? String(event.supply_c,2) : String("null"));
    json += ",\"return_c\":" + (event.temperatures_valid ? String(event.return_c,2) : String("null")) + "}";
  }
  json += "]}";
  server.sendHeader("Cache-Control","no-store");
  server.send(200,"application/json; charset=utf-8",json);
}

void handleManualRequest() {
  if (!validMutation()) return;
  String idText=server.arg("request_id");
  if (idText.isEmpty() || idText.length()>20) { server.send(400,"text/plain","request_id szükséges (pozitív uint64)."); return; }
  for(size_t i=0;i<idText.length();++i) if(!isDigit(idText[i])) { server.send(400,"text/plain","Hibás request_id."); return; }
  errno=0;
  uint64_t id=strtoull(idText.c_str(),nullptr,10);
  if(errno || !id) { server.send(400,"text/plain","Hibás request_id."); return; }
  auto result=server.uri()=="/api/pump-test" ? controllerRuntime.pumpTest(id) : controllerRuntime.request(id);
  if(result==circulation::SubmitResult::Accepted) {
    server.send(202,"text/plain; charset=utf-8","Kérés átvéve. Az indításról a helyi vezérlő dönt; a státuszban látható az eredmény.");
  } else server.send(409,"text/plain; charset=utf-8","Ismételt, lejárt vagy túl sűrű kérés; nem indítottam új ciklust.");
}

bool optionalNumber(const char* key, float& value) {
  if(!server.hasArg(key)) return true;
  String text=server.arg(key); char* end=nullptr; errno=0;
  float parsed=strtof(text.c_str(),&end);
  if(text.isEmpty() || errno || !end || *end || !std::isfinite(parsed)) return false;
  value=parsed; return true;
}
void handleControllerConfig() {
  if(!validMutation()) return;
  for(int i=0;i<server.args();++i) {
    const String key=server.argName(i);
    if(key!="token" && key!="min_run_s" && key!="max_run_s" && key!="min_restart_interval_s" &&
       key!="target_delta_c" && key!="ready_return_min_c" && key!="automatic_enabled" && key!="thermal_control" && key!="predictive_enabled" && key!="priming_max_s") {
      server.send(400,"text/plain","Ismeretlen beállítás."); return;
    }
  }
  auto config=controllerRuntime.status().config;
  float priming=config.priming_max_ms/1000.0f,minRun=config.min_run_ms/1000.0f,maxRun=config.max_run_ms/1000.0f,restart=config.min_restart_ms/1000.0f;
  bool valid=optionalNumber("priming_max_s",priming) && optionalNumber("min_run_s",minRun) && optionalNumber("max_run_s",maxRun) && optionalNumber("min_restart_interval_s",restart) &&
    optionalNumber("target_delta_c",config.target_delta_c) && optionalNumber("ready_return_min_c",config.ready_return_min_c);
  if(!valid || priming<15 || priming>120 || minRun<1 || minRun>180 || maxRun<1 || maxRun>circulation::kHardMaxRunMs/1000 || restart<10 || restart>86400) {
    server.send(400,"text/plain","Hibás vagy tartományon kívüli beállítás."); return;
  }
  config.priming_max_ms=uint32_t(priming*1000); config.min_run_ms=uint32_t(minRun*1000); config.max_run_ms=uint32_t(maxRun*1000); config.min_restart_ms=uint32_t(restart*1000);
  for(auto key:{"automatic_enabled","predictive_enabled","thermal_control"})if(server.hasArg(key)) {
    String enabled=server.arg(key);
    if(enabled!="true" && enabled!="false") { server.send(400,"text/plain","true vagy false szükséges."); return; }
    if(String(key)=="automatic_enabled")config.automatic_enabled=enabled=="true";
    else if(String(key)=="thermal_control")config.thermal_control=enabled=="true";
    else config.predictive_enabled=enabled=="true";
  }
  if(!circulation::validConfig(config)) { server.send(400,"text/plain","A beállítás sértené a vezérlő korlátait."); return; }
  if(!controllerRuntime.configure(config)) { server.send(409,"text/plain","Nem menthető: futó ciklus, tárolóhiba vagy 10 másodperces íráskorlát."); return; }
  server.send(200,"text/plain; charset=utf-8","Beállítások elmentve.");
}
void handleEnabled() {
  if(!validMutation()) return;
  String value=server.arg("enabled");
  if(value!="true" && value!="false") { server.send(400,"text/plain","enabled: true vagy false szükséges."); return; }
  if(!controllerRuntime.setEnabled(value=="true")) {
    server.send(409,"text/plain; charset=utf-8","Nem módosítható: ellenőrizd a szenzorokat, szerepeket, futást és tárolót; újraengedélyezés előtt 10 s szünet szükséges."); return;
  }
  server.send(200,"text/plain; charset=utf-8",value=="true" ? "Helyi vezérlés engedélyezve. Csak új igényre indul." : "Helyi vezérlés letiltva, pumpa kikapcsolva.");
}

void startAccessPoint() {
  if (apRunning) return;
  apRunning = WiFi.softAP(apName.c_str(), deviceIdentity.ap.c_str());
  Serial.printf("Setup AP: %s, IP: %s\n", apName.c_str(), WiFi.softAPIP().toString().c_str());
}

void connectWifi() {
  if (wifiSsid.isEmpty()) return;
  lastWifiAttempt = millis();
  WiFi.begin(wifiSsid.c_str(), wifiPassword.c_str());
}

void handleHome() {
  if (!authenticate()) return;
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("X-Frame-Options", "DENY");
  server.sendHeader("Content-Security-Policy", "default-src 'self'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; frame-ancestors 'none'");
  HtmlStream page(server);
  page += FPSTR(DASHBOARD_HEAD);
  page += FPSTR(LEARNING_HTML);
  page += FPSTR(ENERGY_HTML);
  page += FPSTR(DASHBOARD_SETTINGS);
  page += F("<input type='hidden' name='token' value='");
  page += csrfToken;
  page += F("'><div class='settings-grid'><label>Hálózat neve (SSID)<input name='ssid' maxlength='32' required value='");
  page += htmlEscape(wifiSsid);
  page += F("'></label>");
  page += FPSTR(DASHBOARD_AFTER_WIFI);
  page += F("<script>const token='");
  page += csrfToken;
  page += F("';document.getElementById('ota').onsubmit=async(e)=>{e.preventDefault();"
            "const f=document.getElementById('image').files[0],r=document.getElementById('result'),"
            "b=document.getElementById('send');const proof=document.getElementById('proof').files[0];if(!f||!proof)return;b.disabled=true;"
            "r.textContent='Feltöltés folyamatban… Ne kapcsold ki az eszközt.';"
            "try{const p=JSON.parse(await proof.text());if(p.bytes!==f.size||p.kind!=='ota')throw Error('OTA manifest');"
            "const data=new FormData();data.append('firmware',f);"
            "const response=await fetch('/update',{method:'POST',headers:{'X-OTA-Token':token,"
            "'X-Firmware-Proof':[p.version,p.sha256,p.signature].join(':'),'X-Firmware-Size':String(f.size)},body:data});r.textContent=await response.text();}"
            "catch(err){r.textContent='A kapcsolat megszakadt. Ellenőrizd az eszközt: '+err;}"
            "finally{b.disabled=false;}};"
            "const out=document.getElementById('control-result');let loaded=false,sensorKey='';"
            "function showSensors(s){const state=document.getElementById('sensor-state');"
            "state.textContent=s.count+' érzékelő · '+s.bus_state;const list=document.getElementById('sensor-readings');list.replaceChildren();"
            "for(const d of s.devices){const p=document.createElement('p');p.textContent=d.rom+' · '+"
            "(d.temperature_c===null?'nincs érvényes mérés':d.temperature_c.toFixed(2)+' °C')+' · '+d.health;list.appendChild(p);}"
            "const key=s.devices.map(d=>d.rom).join(',');if(sensorKey!==key||!document.querySelector('#sensor-roles select').options.length){"
            "sensorKey=key;for(const name of ['supply_rom','return_rom']){const select=document.querySelector('#sensor-roles [name='+name+']');"
            "const previous=select.value;select.replaceChildren(new Option('Nincs hozzárendelve',''));"
            "for(const d of s.devices)select.add(new Option(d.rom,d.rom));select.value=previous||s.roles[name]||'';}}}"
            "async function refresh(){try{const response=await fetch('/api/status');if(!response.ok)throw Error(response.status);"
            "const s=await response.json();dashboardStatus(s);"
            "document.getElementById('diagnostics').textContent=JSON.stringify(s,null,2);showSensors(s.sensors);"
            "if(!loaded){for(const [key,value] of Object.entries(s.config)){const field=document.querySelector('#control-config [name='+key+']');"
            "if(field)field.value=String(value);}loaded=true;}}catch(e){dashboardOffline();}}"
            "async function command(url,data){try{const response=await fetch(url,{method:'POST',headers:{'X-OTA-Token':token},body:data});"
            "out.textContent=await response.text();await refresh();}catch(e){out.textContent='Kapcsolati hiba: '+e;}}"
            "document.getElementById('manual').onclick=()=>{const data=new URLSearchParams();"
            "data.set('request_id',Date.now().toString()+Math.floor(Math.random()*1000).toString().padStart(3,'0'));"
            "command('/api/request',data);};document.getElementById('ack').onclick=()=>command('/api/ack',new URLSearchParams());"
            "document.getElementById('pump-test').onclick=()=>{const data=new URLSearchParams();"
            "data.set('request_id',Date.now().toString()+Math.floor(Math.random()*1000).toString().padStart(3,'0'));command('/api/pump-test',data);};"
            "document.getElementById('pump-stop').onclick=()=>command('/api/pump-test/stop',new URLSearchParams());"
            "document.getElementById('enable').onclick=()=>command('/api/enabled',new URLSearchParams({enabled:'true'}));"
            "document.getElementById('disable').onclick=()=>command('/api/enabled',new URLSearchParams({enabled:'false'}));"
            "document.getElementById('stop-all').onclick=()=>command('/api/stop',new URLSearchParams());"
            "document.getElementById('control-config').onsubmit=(e)=>{e.preventDefault();command('/api/config',"
            "new URLSearchParams(new FormData(e.target)));};"
            "document.getElementById('sensor-roles').onsubmit=(e)=>{e.preventDefault();command('/api/sensors/map',new URLSearchParams(new FormData(e.target)));};"
            );
  page += FPSTR(DASHBOARD_JS);
  page += FPSTR(LEARNING_JS);
  page += FPSTR(ENERGY_JS);
  page += F("refresh();setInterval(refresh,2000);</script></body></html>");
  page.finish();
}

void handleWifi() {
  if (!validMutation()) return;
  if (!controllerRuntime.maintenance(true)) { server.send(503,"text/plain","A relé kikapcsolása nem igazolt."); return; }
  String ssid = server.arg("ssid");
  String password = server.arg("password");
  if (password.isEmpty() && ssid == wifiSsid) password = wifiPassword;
  if (ssid.isEmpty() || ssid.length() > 32 || ssid.indexOf('\n') >= 0 || password.length() > 63 ||
      (!password.isEmpty() && password.length() < 8)) {
    controllerRuntime.maintenance(false);
    server.send(400, "text/plain", "Invalid SSID or WPA password (8-63 characters, or empty for an open network).");
    return;
  }
  // Store as one value: a reset cannot leave an old password paired with a new SSID.
  String credentials = ssid + '\n' + password;
  if (preferences.putString("wifi", credentials) != credentials.length()) {
    controllerRuntime.maintenance(false);
    server.send(500, "text/plain", "Saving failed; previous Wi-Fi settings retained.");
    return;
  }
  server.send(200, "text/plain; charset=utf-8", "Mentve. Újraindítás; sikertelen csatlakozásnál 45 másodperc után újra lesz beállító Wi-Fi.");
  restartAt = millis() + 1500;
}

void failUpload(const String &message) {
  if (uploadError.isEmpty()) uploadError = message;
  if (Update.isRunning()) Update.abort();
  uploadStarted = false;
  // Maintenance remains in effect until the upload request completes or times out.
}

void handleUpload() {
  HTTPUpload &file = server.upload();
  lastUploadActivity = millis();
  if (file.status == UPLOAD_FILE_START) {
    if (uploadSeen) {
      uploadSuccess = false;
      failUpload("Only one firmware file is allowed per request.");
      return;
    }
    uploadSeen = true;
    uploadAllowed = server.authenticate("admin", deviceIdentity.admin.c_str()) &&
                    server.header("X-OTA-Token") == csrfToken;
    uploadSuccess = false;
    uploadReceived = 0;
    uploadError = "";
    if (!uploadAllowed) return;
    String sizeText = server.header("X-Firmware-Size");
    bool numericSize = !sizeText.isEmpty() && sizeText.length() <= 8;
    for (size_t i = 0; i < sizeText.length(); ++i) numericSize &= isDigit(sizeText[i]);
    uploadExpected = numericSize ? strtoul(sizeText.c_str(), nullptr, 10) : 0;
    const esp_partition_t *next = esp_ota_get_next_update_partition(nullptr);
    if (!next || uploadExpected < 1024 || uploadExpected > next->size || !file.filename.endsWith(".bin")) {
      failUpload("Invalid file or size. Select the ESP32-C6 application .bin.");
      return;
    }
    if (!signedUpdate.begin(server.header("X-Firmware-Proof").c_str(), uploadExpected,
                            VERSION, migrationSeed != nullptr)) {
      failUpload("Invalid signature or version. Select a newer signed OTA and its JSON file.");
      return;
    }
    if (!controllerRuntime.maintenance(true)) { failUpload("Relay OFF was not acknowledged by control task."); return; }
    uploadStarted = Update.begin(uploadExpected, U_FLASH);
    if (!uploadStarted) failUpload(Update.errorString());
  } else if (file.status == UPLOAD_FILE_WRITE && uploadAllowed && uploadStarted) {
    if (uploadReceived == 0) {
      // A merged C6 binary starts with a bootloader; reject it before writing.
      constexpr size_t descriptorOffset = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t);
      esp_image_header_t header{};
      uint32_t descriptorMagic = 0;
      if (file.currentSize < descriptorOffset + sizeof(descriptorMagic)) {
        failUpload("Firmware header too short.");
        return;
      }
      memcpy(&header, file.buf, sizeof(header));
      memcpy(&descriptorMagic, file.buf + descriptorOffset, sizeof(descriptorMagic));
      if (header.magic != ESP_IMAGE_HEADER_MAGIC || header.chip_id != ESP_CHIP_ID_ESP32C6 ||
          descriptorMagic != ESP_APP_DESC_MAGIC_WORD) {
        failUpload("Not an ESP32-C6 application image. Do not upload merged/factory binaries.");
        return;
      }
    }
    if (uploadReceived + file.currentSize > uploadExpected) {
      failUpload("File exceeds declared size.");
    } else if (!signedUpdate.append(file.buf, file.currentSize)) {
      failUpload("Firmware hash failed.");
    } else if (Update.write(file.buf, file.currentSize) != file.currentSize) {
      failUpload(Update.errorString());
    } else {
      uploadReceived += file.currentSize;
    }
  } else if (file.status == UPLOAD_FILE_END && uploadAllowed && uploadStarted) {
    if (uploadReceived != uploadExpected || file.totalSize != uploadExpected || !signedUpdate.matches()) {
      failUpload("Incomplete or invalid image; current firmware retained.");
    } else {
      // Defer activation until the entire authenticated HTTP request completes.
      uploadSuccess = true;
      uploadStarted = false;
    }
  } else if (file.status == UPLOAD_FILE_ABORTED) {
    failUpload("Upload aborted; current firmware retained.");
    uploadSeen = false;
    uploadAllowed = false;
    controllerRuntime.maintenance(false);
  }
}

void finishUpload() {
  bool authorized = server.authenticate("admin", deviceIdentity.admin.c_str());
  bool tokenValid = server.header("X-OTA-Token") == csrfToken;
  bool success = uploadSuccess && uploadError.isEmpty();
  String error = uploadError.isEmpty() ? String("No complete firmware received.") : uploadError;
  if (authorized && tokenValid && success) {
    if (!Update.end(false)) {
      success = false;
      error = Update.errorString();
    }
  }
  if (Update.isRunning()) Update.abort();
  uploadSeen = uploadAllowed = uploadStarted = uploadSuccess = false;
  if (!authorized || !tokenValid || !success) controllerRuntime.maintenance(false);
  if (!authorized) { server.requestAuthentication(); return; }
  if (!tokenValid) { server.send(403, "text/plain", "Invalid token; reload the page."); return; }
  if (!success) { server.send(400, "text/plain", error); return; }
  server.sendHeader("Connection", "close");
  server.send(200, "text/plain; charset=utf-8", "Sikeres frissítés. Újraindítás néhány másodpercen belül; utána frissítsd az oldalt.");
  restartAt = millis() + 1500;
}

void setup() {
  controllerRuntime.earlyBootOff();
  provisioned = loadIdentity();
  if (!provisioned) return;
  // Never enable UART0: its TX (GPIO16) is the Add-on isolator return signal.
  // Diagnostics are served over HTTP; AddonTransport explicitly detaches UART0.
  Serial.printf("\nShelly circulation bootstrap %s\n", VERSION);
  if (!controllerRuntime.begin()) Serial.println("Controller task could not start; relay stays OFF.");
  if (ESP.getFlashChipSize() != 8 * 1024 * 1024) {
    Serial.println("WARNING: expected an 8 MB Shelly 1 Gen4 flash.");
  }
  if (preferences.begin("circ-bootstrap", false)) {
    String credentials = preferences.getString("wifi", "");
    int separator = credentials.indexOf('\n');
    if (separator >= 0) {
      wifiSsid = credentials.substring(0, separator);
      wifiPassword = credentials.substring(separator + 1);
    }
  } else {
    Serial.println("NVS unavailable; setup AP will remain accessible.");
  }
  char token[33];
  snprintf(token, sizeof(token), "%08lx%08lx%08lx%08lx", (unsigned long)esp_random(),
           (unsigned long)esp_random(), (unsigned long)esp_random(), (unsigned long)esp_random());
  csrfToken = token;
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
  WiFi.setAutoReconnect(true);
  String mac = WiFi.macAddress();
  mac.replace(":", "");
  apName = String("Shelly-Circ-Setup-") + mac.substring(6);
  disconnectedSince = millis();
  if (wifiSsid.isEmpty()) startAccessPoint();
  else connectWifi();
  const char *headers[] = {"X-OTA-Token", "X-Firmware-Size", "X-Firmware-Proof"};
  server.collectHeaders(headers, 3);
  server.on("/", HTTP_GET, handleHome);
  server.on("/wifi", HTTP_POST, handleWifi);
  server.on("/api/learning",HTTP_GET,[](){
    if(!authenticate())return;
    server.sendHeader("Cache-Control","no-store");
    server.send(200,"application/json; charset=utf-8",learning.json());
  });
  server.on("/api/learning/config",HTTP_POST,[](){
    if(!validMutation())return;
    auto c=learning.config();float settle=c.settle_s,merge=c.merge_s;
    for(int i=0;i<server.args();++i) {
      auto k=server.argName(i);
      if(k!="enabled" && k!="rise_c" && k!="slope_c_min" && k!="settle_s" && k!="merge_s" && k!="token") {
        server.send(400,"text/plain","Ismeretlen tanulási paraméter.");return;
      }
    }
    if(server.hasArg("enabled")) {
      auto v=server.arg("enabled");if(v!="true" && v!="false"){server.send(400,"text/plain","Hibás enabled.");return;}c.enabled=v=="true";
    }
    if(!optionalNumber("rise_c",c.rise_c) || !optionalNumber("slope_c_min",c.slope_c_min) ||
       !optionalNumber("settle_s",settle) || !optionalNumber("merge_s",merge) || settle<60 || settle>1800 || merge<1200 || merge>7200) {
      server.send(400,"text/plain","Hibás tanulási paraméter.");return;
    }
    c.settle_s=uint32_t(settle);c.merge_s=uint32_t(merge);
    if(!circulation::validLearningConfig(c)){server.send(400,"text/plain","Tartományon kívüli tanulási paraméter.");return;}
    auto s=controllerRuntime.status();
    if(s.controller.pump_running || s.maintenance_acknowledged || !controllerRuntime.maintenance(true)) {
      controllerRuntime.maintenance(false);server.send(409,"text/plain","Foglalt vezérlő; várd meg a ciklus végét.");return;
    }
    bool ok=learning.configure(c);controllerRuntime.maintenance(false);
    server.send(ok?200:409,"text/plain; charset=utf-8",ok?"Tanulás beállításai mentve. Pumpaindítást nem engedélyez.":"Mentési hiba vagy 10 s íráskorlát.");
  });
  server.on("/api/learning/review",HTTP_POST,[](){
    if(!validMutation())return;
    if(server.args()!=1||!server.hasArg("enabled")||(server.arg("enabled")!="true"&&server.arg("enabled")!="false")){server.send(400,"text/plain","Csak az enabled=true/false fogadható el.");return;}
    auto status=controllerRuntime.status();
    if(status.controller.pump_running||status.maintenance_acknowledged){server.send(409,"text/plain","Várd meg a futó ciklus végét.");return;}
    if(!controllerRuntime.maintenance(true)){controllerRuntime.maintenance(false);server.send(503,"text/plain","A kikapcsolás nincs visszaigazolva.");return;}
    bool ok=learning.configureReview(server.arg("enabled")=="true");controllerRuntime.maintenance(false);
    server.send(ok?200:409,"text/plain; charset=utf-8",ok?"Az automatikus ellenőrző napok beállítása mentve.":"Mentési hiba vagy 10 s íráskorlát.");
  });
  server.on("/api/learning/reset",HTTP_POST,[](){
    if(!validMutation())return;
    auto s=controllerRuntime.status();
    if(s.controller.pump_running || s.maintenance_acknowledged || !controllerRuntime.maintenance(true)) {
      controllerRuntime.maintenance(false);server.send(409,"text/plain","Foglalt vezérlő.");return;
    }
    bool ok=learning.reset();controllerRuntime.maintenance(false);
    server.send(ok?200:409,"text/plain; charset=utf-8",ok?"Tanult minta és napló törölve.":"Tárolási hiba vagy 10 s íráskorlát.");
  });
  server.on("/api/energy",HTTP_GET,[](){if(!authenticate())return;server.sendHeader("Cache-Control","no-store");server.send(200,"application/json; charset=utf-8",energy.json());});
  server.on("/api/energy/export",HTTP_GET,[](){
    if(!authenticate())return;
    server.sendHeader("Cache-Control","no-store");
    String format=server.arg("format");
    if(format=="csv"){server.sendHeader("Content-Disposition","attachment; filename=circulation-energy.csv");server.send(200,"text/csv; charset=utf-8",energy.csv());}
    else if(format=="json"||format.isEmpty()){server.sendHeader("Content-Disposition","attachment; filename=circulation-energy.json");server.send(200,"application/json; charset=utf-8",energy.json());}
    else server.send(400,"text/plain","Ismeretlen exportformátum.");
  });
  server.on("/api/energy/reference",HTTP_POST,[](){if(validMutation())energy.importReference(server,controllerRuntime);});
  server.on("/api/energy/config",HTTP_POST,[](){if(validMutation())energy.configure(server,controllerRuntime);});
  server.on("/api/status", HTTP_GET, handleControllerStatus);
  server.on("/api/sensors", HTTP_GET, handleSensorsStatus);
  server.on("/api/sensors/map", HTTP_POST, handleSensorRoles);
  server.on("/api/request", HTTP_POST, handleManualRequest);
  server.on("/api/enabled", HTTP_POST, handleEnabled);
  server.on("/api/reboot", HTTP_POST, []() {
    if(!validMutation()) return;
    if(!controllerRuntime.maintenance(true)) { server.send(503,"text/plain","A kikapcsolás nincs visszaigazolva."); return; }
    server.send(200,"text/plain; charset=utf-8","Újraindítás kikapcsolt pumpával.");
    restartAt=millis()+1500;
  });
  server.on("/api/stop", HTTP_POST, []() {
    if(!validMutation()) return;
    controllerRuntime.stop();
    server.send(200,"text/plain; charset=utf-8","Leállítást kértem a helyi vezérlőtől.");
  });
  server.on("/api/pump-test", HTTP_POST, handleManualRequest);
  server.on("/api/pump-test/stop", HTTP_POST, []() {
    if(!validMutation()) return;
    controllerRuntime.stopPumpTest();
    server.send(200,"text/plain; charset=utf-8","Pumpateszt leállítását kértem.");
  });
  server.on("/api/config", HTTP_POST, handleControllerConfig);
  server.on("/api/ack", HTTP_POST, []() {
    if(!validMutation()) return;
    bool ok=controllerRuntime.acknowledge();
    server.send(ok ? 200 : 409,"text/plain; charset=utf-8",ok ? "Nyugtázva. Az aktív hibafeltételek továbbra is tiltják az indítást." : "A hiba most nem nyugtázható.");
  });
  server.on("/update", HTTP_POST, finishUpload, handleUpload);
  server.onNotFound([]() { server.send(404, "text/plain", "Not found"); });
  server.begin();
  learning.begin();
  energy.begin(migrationSeed != nullptr);
  controllerRuntime.beginSensors();  // Takes over GPIO16; UART logging is disabled from here.
}

void loop() {
  if (!provisioned) { delay(250); return; }
  if (!uploadSeen && !restartAt &&
      directUpdate.poll(energy, controllerRuntime, VERSION, learning.timeValid())) {
    ESP.restart();
    return;
  }
  if (directUpdate.installing()) { delay(10); return; }
  server.handleClient();
  controllerRuntime.persistIfDue();
  learning.poll(controllerRuntime);
  energy.poll(controllerRuntime,learning.timeValid(),learning.lastProxyUtc());
  haTelemetry.poll(energy,learning,controllerRuntime,VERSION);
  uint32_t now = millis();
  if (restartAt && int32_t(now - restartAt) >= 0) ESP.restart();
  if (uploadSeen && uint32_t(now - lastUploadActivity) > UPLOAD_TIMEOUT_MS) {
    failUpload("Upload timed out.");
    uploadSeen = uploadAllowed = uploadSuccess = false;
    controllerRuntime.maintenance(false);
  }
  // Do not restart Wi-Fi or disable the AP in the middle of a firmware upload.
  if (!uploadSeen && !restartAt) {
    bool connected = WiFi.status() == WL_CONNECTED;
    if (connected && !wasConnected) {
      connectedSince = now;
      Serial.printf("Wi-Fi connected: http://%s/\n", WiFi.localIP().toString().c_str());
      mdnsRunning = MDNS.begin(HOSTNAME);
      if (mdnsRunning) MDNS.addService("http", "tcp", 80);
    } else if (!connected && wasConnected) {
      disconnectedSince = now;
      if (mdnsRunning) MDNS.end();
      mdnsRunning = false;
    }
    wasConnected = connected;
    if (connected && apRunning && uint32_t(now - connectedSince) >= AP_CLOSE_MS) {
      WiFi.softAPdisconnect(true);
      apRunning = false;
    }
    if (!connected) {
      if (wifiSsid.isEmpty() || uint32_t(now - disconnectedSince) >= AP_FALLBACK_MS) startAccessPoint();
      if (!wifiSsid.isEmpty() && uint32_t(now - lastWifiAttempt) >= WIFI_RETRY_MS) connectWifi();
    }
  }
  delay(2);
}
