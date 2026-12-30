#include "EnergyService.h"
#include "MqttFaultAck.h"
#include <LittleFS.h>
#include <WiFi.h>
#include <cJSON.h>
#include <esp_crt_bundle.h>
#include <ctime>
#include <cmath>
#include <cstring>
#include <memory>
#include <new>
#include <algorithm>
namespace {
const char* truth(bool b){return b?"true":"false";}
String number(uint64_t n){char b[24];snprintf(b,sizeof(b),"%llu",(unsigned long long)n);return b;}
String quoted(const String& s){auto j=cJSON_CreateString(s.c_str());if(!j)return "null";char* p=cJSON_PrintUnformatted(j);String result=p?p:"null";cJSON_free(p);cJSON_Delete(j);return result;}
String aggregate(const circulation::EnergyAggregate& a){
 auto energy=[&](double n){return a.covered_s?String(n,6):String("null");};
 return "{\"saved_kwh\":"+energy(a.saved_kwh)+",\"saved_low_kwh\":"+energy(a.saved_low_kwh)+",\"saved_high_kwh\":"+energy(a.saved_high_kwh)+",\"gas_m3\":"+energy(a.gas_m3)+",\"circulation_kwh\":"+energy(a.circulation_kwh)+",\"covered_s\":"+number(a.covered_s)+",\"runtime_s\":"+number(a.runtime_ms/1000)+",\"starts\":"+number(a.starts)+"}";
}
const char* resultName(circulation::EnergyInputResult r){using R=circulation::EnergyInputResult;switch(r){case R::Accepted:return "ACCEPTED";case R::NoClock:return "TIME_INVALID";case R::Invalid:return "INVALID";case R::Future:return "FUTURE_TIMESTAMP";case R::Expired:return "STALE_TIMESTAMP";case R::Duplicate:return "DUPLICATE_OR_OUT_OF_ORDER";}return "UNKNOWN";}
}
void EnergyService::begin(bool migration) {
 migration_=migration;
 String id=WiFi.macAddress();
 id.replace(":",""); id.toLowerCase();
 update_root_="circulation/update/shelly_circulation_"+id;
 install_topic_=update_root_+"/install";
 updates_=xQueueCreate(1,sizeof(release::Command));

 storage_ok_=LittleFS.exists("/circulation");
 if(storage_ok_){auto file=LittleFS.open("/circulation/energy.bin","r");if(file){auto n=file.size();if(n>record_.size()||file.read(record_.data(),n)!=n||!model_.restore(record_.data(),n))fallback_=true;
 else if(n>=8&&record_[4]==1&&!LittleFS.exists("/circulation/energy-v1.bin")){auto backup=LittleFS.open("/circulation/energy-v1.bin","w");bool ok=backup&&backup.write(record_.data(),n)==n;if(backup){backup.flush();backup.close();}if(!ok)storage_ok_=false;}file.close();}}
 saved_revision_=model_.data().revision;
 network_store_ok_=preferences_.begin("circ-energy-net",false);
 if(network_store_ok_){auto text=preferences_.getString("config","");auto doc=cJSON_Parse(text.c_str());if(doc){
  auto value=[&](const char* k){return cJSON_GetObjectItemCaseSensitive(doc,k);};
  network_.install=cJSON_IsTrue(value("install"));network_.enabled=cJSON_IsTrue(value("enabled"));network_.tls=cJSON_IsTrue(value("tls"));
  auto textValue=[&](const char* key,String& target){auto item=value(key);if(cJSON_IsString(item))target=item->valuestring;};
  textValue("host",network_.host);textValue("user",network_.user);textValue("password",network_.password);
  if(cJSON_IsNumber(value("port"))&&value("port")->valueint>0&&value("port")->valueint<=65535)network_.port=value("port")->valueint;
  cJSON_Delete(doc);
 }}
 queue_=xQueueCreate(16,sizeof(Message));if(queue_)startNetwork();
}
circulation::EnergyClock EnergyService::clock()const{
 time_t utc=time(nullptr);struct tm local{};bool valid=time_valid_&&utc>=1735689600&&utc<4102444800LL&&localtime_r(&utc,&local);
 return {valid,valid?int64_t(utc):0,uint32_t(valid?(local.tm_year+1900)*10000+(local.tm_mon+1)*100+local.tm_mday:0),uint32_t(valid?(local.tm_year+1900)*100+local.tm_mon+1:0)};
}
void EnergyService::eventThunk(void* self,esp_event_base_t,int32_t id,void* event){static_cast<EnergyService*>(self)->event(id,static_cast<esp_mqtt_event_handle_t>(event));}
bool EnergyService::startNetwork(){
 if(client_){if(connected_)esp_mqtt_client_publish(client_,"circulation/availability","offline",0,1,1);esp_mqtt_client_stop(client_);esp_mqtt_client_destroy(client_);client_=nullptr;}
 connected_=false;++generation_;incoming_size_=expected_size_=0;
 if(!network_.enabled||network_.host.isEmpty())return true;
 esp_mqtt_client_config_t config{};
 config.broker.address.hostname=network_.host.c_str();config.broker.address.port=network_.port;config.broker.address.transport=network_.tls?MQTT_TRANSPORT_OVER_SSL:MQTT_TRANSPORT_OVER_TCP;
 if(network_.tls)config.broker.verification.crt_bundle_attach=esp_crt_bundle_attach;
 config.credentials.username=network_.user.isEmpty()?nullptr:network_.user.c_str();config.credentials.authentication.password=network_.password.isEmpty()?nullptr:network_.password.c_str();
 config.session.keepalive=30;config.network.timeout_ms=3000;config.network.reconnect_timeout_ms=10000;config.task.priority=1;config.task.stack_size=6144;config.buffer.size=1024;config.buffer.out_size=512;config.outbox.limit=12288;
 config.session.last_will.topic="circulation/availability";config.session.last_will.msg="offline";config.session.last_will.qos=1;config.session.last_will.retain=1;
 client_=esp_mqtt_client_init(&config);if(!client_)return false;
 if(esp_mqtt_client_register_event(client_,MQTT_EVENT_ANY,eventThunk,this)!=ESP_OK||esp_mqtt_client_start(client_)!=ESP_OK){esp_mqtt_client_destroy(client_);client_=nullptr;return false;}return true;
}
void EnergyService::event(int32_t id,esp_mqtt_event_handle_t e){
 if(id==MQTT_EVENT_CONNECTED){
  if(installEnabled())esp_mqtt_client_subscribe(client_,install_topic_.c_str(),0);
  connected_=true;
  for(auto topic:{"circulation/input/tank_temperature","circulation/input/dhw_heating","circulation/input/dhw_demand","circulation/input/away","circulation/input/hygiene"})esp_mqtt_client_subscribe(client_,topic,1);
  esp_mqtt_client_subscribe(client_,circulation::kFaultAckTopic,0);
  return;
 }
 if(id==MQTT_EVENT_DISCONNECTED){connected_=false;++generation_;return;}
 if(id!=MQTT_EVENT_DATA)return;
 if(e->current_data_offset==0){
  incoming_size_=expected_size_=0;incoming_away_=false;incoming_hygiene_=false;incoming_fault_ack_=false;incoming_retained_=e->retain;
  if(e->total_data_len<=0||size_t(e->total_data_len)>=incoming_.size()){++malformed_;return;}
  String topic;topic.reserve(e->topic_len);for(int i=0;i<e->topic_len;++i)topic+=e->topic[i];
  if(topic==install_topic_){
    release::Command command;
    if(installEnabled() && connected_ &&
       command.capture(e->data,e->data_len,e->total_data_len,e->retain,e->dup,
                       generation_.load(),circulation::Runtime::nowMs()))
      xQueueSend(updates_,&command,0);
    return;
  }
  if(topic=="circulation/input/tank_temperature")incoming_kind_=circulation::EnergyInput::Tank;
  else if(topic=="circulation/input/dhw_heating")incoming_kind_=circulation::EnergyInput::Heating;
  else if(topic=="circulation/input/dhw_demand")incoming_kind_=circulation::EnergyInput::Demand;
  else if(topic=="circulation/input/away"){incoming_away_=true;incoming_kind_=circulation::EnergyInput::Demand;}
  else if(topic=="circulation/input/hygiene"){incoming_hygiene_=true;incoming_kind_=circulation::EnergyInput::Demand;}
  else if(topic==circulation::kFaultAckTopic){incoming_fault_ack_=true;incoming_kind_=circulation::EnergyInput::Demand;}
  else{++malformed_;return;}
  expected_size_=e->total_data_len;
 }
 if(!expected_size_||e->current_data_offset<0||size_t(e->current_data_offset)!=incoming_size_||e->data_len<0||incoming_size_+e->data_len>expected_size_){expected_size_=0;++malformed_;return;}
 memcpy(incoming_.data()+incoming_size_,e->data,e->data_len);incoming_size_+=e->data_len;if(incoming_size_!=expected_size_)return;
 incoming_[incoming_size_]=0;expected_size_=0;
 // This protocol has one flat object with primitive values. Reject nesting before
 // invoking the JSON parser so a bounded packet cannot exhaust the MQTT task stack.
 unsigned opens=0,closes=0;
 for(size_t i=0;i<incoming_size_;++i){char ch=incoming_[i];if(ch=='['||ch==']'){++malformed_;return;}if(ch=='{')++opens;if(ch=='}')++closes;}
 if(opens!=1||closes!=1){++malformed_;return;}
 auto doc=cJSON_ParseWithLengthOpts(incoming_.data(),incoming_size_+1,nullptr,true);
 auto value=doc?cJSON_GetObjectItemCaseSensitive(doc,"value"):nullptr;auto ts=doc?cJSON_GetObjectItemCaseSensitive(doc,"timestamp"):nullptr;
 bool valid=doc&&cJSON_IsObject(doc)&&cJSON_GetArraySize(doc)==(incoming_hygiene_?3:2)&&cJSON_IsNumber(ts)&&std::isfinite(ts->valuedouble)&&std::floor(ts->valuedouble)==ts->valuedouble&&ts->valuedouble>=1735689600&&ts->valuedouble<4102444800LL;
 valid &= incoming_kind_==circulation::EnergyInput::Tank ? cJSON_IsNumber(value) : cJSON_IsBool(value);
 auto session=doc?cJSON_GetObjectItemCaseSensitive(doc,"session"):nullptr;
 if(incoming_hygiene_)valid &= !incoming_retained_ && cJSON_IsNumber(session) && std::isfinite(session->valuedouble) && std::floor(session->valuedouble)==session->valuedouble && session->valuedouble>=1735689600 && session->valuedouble<4102444800LL;
 if(incoming_fault_ack_)valid &= !incoming_retained_ && cJSON_IsTrue(value);
 if(valid){Message message{incoming_kind_,incoming_kind_==circulation::EnergyInput::Tank?value->valuedouble:(cJSON_IsTrue(value)?1.0:0.0),int64_t(ts->valuedouble),circulation::Runtime::nowMs(),generation_.load(),incoming_away_,incoming_hygiene_,incoming_hygiene_?int64_t(session->valuedouble):0,incoming_fault_ack_};if(xQueueSend(queue_,&message,0)!=pdTRUE){if(!message.fault_ack)overflow_=true;++malformed_;}}
 else ++malformed_;
 cJSON_Delete(doc);
}
bool EnergyService::save(){
 if(!storage_ok_)return false;auto n=model_.encode(record_.data(),record_.size());write_ok_=false;
 if(n){auto file=LittleFS.open("/circulation/energy.tmp","w");if(file){bool complete=file.write(record_.data(),n)==n;file.flush();file.close();if(complete)write_ok_=LittleFS.rename("/circulation/energy.tmp","/circulation/energy.bin");}}
 last_write_=circulation::Runtime::nowMs();if(write_ok_){saved_revision_=model_.data().revision;dirty_since_=0;++writes_;}return write_ok_;
}
void EnergyService::poll(circulation::Runtime& runtime,bool time_valid,int64_t proxy_utc){
 auto now=circulation::Runtime::nowMs();bool just_synced=time_valid&&!time_valid_;time_valid_=time_valid;
 if(just_synced&&connected_&&client_)for(auto topic:{"circulation/input/tank_temperature","circulation/input/dhw_heating","circulation/input/dhw_demand","circulation/input/away","circulation/input/hygiene"})esp_mqtt_client_subscribe(client_,topic,1);
 if(now-last_poll_<1000)return;last_poll_=now;
 auto generation=generation_.load();if(generation!=observed_generation_){observed_generation_=generation;model_.invalidateInputs();away_.invalidate();hygiene_.invalidate();}
 if(overflow_.exchange(false)){model_.invalidateInputs();away_.invalidate();hygiene_.invalidate();blocked_until_=now+uint64_t(model_.data().config.ttl_s)*1000;last_input_result_="QUEUE_OVERFLOW";}
 Message message;auto calendar=clock();while(queue_&&xQueueReceive(queue_,&message,0)==pdTRUE){
  if(message.fault_ack){
   if(!connected_.load() || message.generation!=generation_.load() ||
      !circulation::freshFaultAck(message.utc,calendar.valid,calendar.utc)) {
    last_fault_ack_result_="EXPIRED_OR_OFFLINE";
   }else{
    last_fault_ack_result_=runtime.acknowledgeMaxRuntime()?"ACKNOWLEDGED":"NO_ELIGIBLE_FAULT";
   }
   continue;
  }
  if(message.generation!=generation){++rejected_;continue;}if(message.hygiene){bool ok=hygiene_.receive(message.value!=0,message.session,message.utc,message.received_ms,now,calendar.valid,calendar.utc);if(ok)++accepted_;else ++rejected_;continue;}if(message.away){auto result=away_.receive(message.value,message.utc,message.received_ms,now,calendar.valid,calendar.utc);last_input_result_=result==circulation::AwayInput::Result::Accepted?"AWAY_ACCEPTED":"AWAY_REJECTED";if(result==circulation::AwayInput::Result::Accepted)++accepted_;else ++rejected_;continue;}auto result=model_.receive(message.kind,message.value,message.utc,message.received_ms,calendar);last_input_result_=resultName(result);if(result==circulation::EnergyInputResult::Accepted)++accepted_;else ++rejected_;
 }
 // External temperature is context only. Its original observation deadline is
 // preserved across polls; receiving no new sample can never renew its TTL.
 circulation::TankTemperature tank{};
 if(connected_.load() && now>=blocked_until_ && model_.fresh(circulation::EnergyInput::Tank,now,calendar)) {
  const auto& v=model_.input(circulation::EnergyInput::Tank);
  auto ttl=uint64_t(model_.data().config.ttl_s)*1000;
  auto wall_remaining=uint64_t(model_.data().config.ttl_s-(calendar.utc-v.utc))*1000;
  tank={float(v.value),v.received_ms,std::min(v.received_ms+ttl,now+wall_remaining)};
 }
 runtime.updateTankTemperature(tank);
 bool heating=false;uint64_t heating_expires=0;
 if(connected_.load() && now>=blocked_until_ && model_.fresh(circulation::EnergyInput::Heating,now,calendar)) {
  const auto& v=model_.input(circulation::EnergyInput::Heating);heating=v.value!=0;
  auto ttl=uint64_t(model_.data().config.ttl_s)*1000;
  heating_expires=std::min(v.received_ms+ttl,now+uint64_t(model_.data().config.ttl_s-(calendar.utc-v.utc))*1000);
 }
 runtime.updateDhwHeating(heating,heating_expires);
 if(!connected_.load()||!calendar.valid||now<blocked_until_){away_.invalidate();hygiene_.invalidate();}
 runtime.updateContext(away_.context(now));
 if(!hygiene_.live(now))hygiene_.invalidate();
 runtime.updateHygiene(hygiene_.live(now)?hygiene_.session():0,hygiene_.until());
 auto status=runtime.status();
 if(proxy_initialized_&&proxy_utc>last_proxy_utc_)model_.usageProxy(proxy_utc,now);last_proxy_utc_=std::max(last_proxy_utc_,proxy_utc);proxy_initialized_=true;
 model_.tick(now,calendar,connected_.load()&&now>=blocked_until_,status.controller.pump_running,status.controller.counters.runtime_total_ms,status.controller.counters.starts_total);
 if(model_.data().revision==saved_revision_)return;
 if(!dirty_since_)dirty_since_=now;
 if(now-dirty_since_<300000||(last_write_&&now-last_write_<300000)||status.controller.pump_running||status.maintenance_acknowledged)return;
 if(runtime.maintenance(true))save();runtime.maintenance(false);
}
String EnergyService::json(){
 auto now=circulation::Runtime::nowMs();auto calendar=clock();auto estimate=model_.estimate(now,calendar);const auto& d=model_.data();const auto& c=d.config;
 String j;j.reserve(32768);
 j="{\"schema\":2,\"reference\":\"CONTINUOUS_CIRCULATION\",\"model_state\":"+quoted(estimate.state)+",\"reason\":"+quoted(estimate.reason)+",\"provisional\":"+truth(estimate.provisional)+",\"time_valid\":"+truth(calendar.valid);
 j+=",\"mqtt_connected\":"+String(truth(connected_))+",\"accepted_messages\":"+String(accepted_)+",\"rejected_messages\":"+String(rejected_)+",\"malformed_messages\":"+String(malformed_.load())+",\"last_input_result\":"+quoted(last_input_result_);
 j+=",\"last_fault_ack_result\":"+quoted(last_fault_ack_result_);
 j+=",\"storage_ok\":"+String(truth(storage_ok_&&write_ok_))+",\"storage_fallback\":"+truth(fallback_)+",\"pending_save\":"+truth(d.revision!=saved_revision_)+",\"writes_this_boot\":"+String(writes_);
 j+=",\"away_input\":{\"fresh\":"+String(truth(connected_&&away_.fresh(now)))+",\"value\":"+(away_.fresh(now)?String(truth(away_.context(now).occupancy==circulation::Occupancy::Away)):String("null"))+",\"ttl_s\":120,\"timestamp\":"+number(away_.timestamp())+"}";
 j+=",\"server_utc\":"+(calendar.valid?number(calendar.utc):String("null"));
 j+=",\"settle_remaining_s\":"+String(model_.settleRemaining(now))+",\"day\":"+String(calendar.day)+",\"month\":"+String(calendar.month);
 j+=",\"model\":{\"natural_kw\":"+(estimate.available?String(estimate.natural_kw,4):String("null"))+",\"extra_kw\":"+(estimate.available?String(estimate.extra_kw,4):String("null"))+",\"uncertainty_kw\":"+(estimate.available?String(estimate.uncertainty_kw,4):String("null"))+",\"quality\":"+String(estimate.quality,3)+",\"temperature_band\":"+String(estimate.band)+",\"accepted_windows\":"+String(d.accepted_windows)+",\"rejected_windows\":"+String(d.rejected_windows)+",\"algorithm\":\"LONG_COOLING_REGRESSION\",\"segments\":"+String(estimate.fit.count)+",\"historical_segments\":"+String(estimate.fit.historical)+",\"independent_days\":"+String(estimate.fit.days)+",\"exposure_s\":"+number(estimate.fit.exposure_s)+",\"pump_exposure_s\":"+number(estimate.fit.pump_s)+",\"min_pump_fraction\":"+String(estimate.fit.min_fraction,3)+",\"max_pump_fraction\":"+String(estimate.fit.max_fraction,3)+",\"baseline_c_h\":"+(estimate.fit.available?String(estimate.fit.baseline_c_h,4):String("null"))+",\"extra_c_h\":"+(estimate.fit.available?String(estimate.fit.extra_c_h,4):String("null"))+",\"reference_temp_c\":"+String(estimate.fit.reference_c,2)+",\"legacy_windows_discarded\":"+String(d.legacy_windows)+"}";
 j+=",\"config\":{\"tank_litres\":"+String(c.tank_litres,1)+",\"efficiency\":"+String(c.efficiency,3)+",\"gas_kwh_m3\":"+String(c.gas_kwh_m3,3)+",\"ttl_s\":"+String(c.ttl_s)+",\"settle_s\":"+String(c.settle_s)+",\"off_window_s\":"+String(c.off_window_s)+",\"on_window_s\":"+String(c.on_window_s)+",\"long_window_s\":"+String(c.long_window_s)+",\"max_window_s\":"+String(c.max_window_s)+",\"min_windows\":"+String(c.min_windows)+",\"enabled\":"+truth(c.enabled)+",\"allow_unverified\":"+truth(c.allow_unverified);
 j+=",\"sensor_resolution_c\":"+String(c.sensor_resolution_c,3);
 j+=",\"mqtt_enabled\":"+String(truth(network_.enabled))+",\"mqtt_host\":"+quoted(network_.host)+",\"mqtt_port\":"+String(network_.port)+",\"mqtt_install\":"+truth(network_.install)+",\"mqtt_tls\":"+truth(network_.tls)+",\"mqtt_username\":"+quoted(network_.user)+",\"mqtt_password_set\":"+truth(!network_.password.isEmpty())+"}";
 j+=",\"inputs\":{";unsigned index=0;for(auto k:{circulation::EnergyInput::Tank,circulation::EnergyInput::Heating,circulation::EnergyInput::Demand}){if(index++)j+=',';const auto& v=model_.input(k);j+=quoted(k==circulation::EnergyInput::Tank?"tank_temperature":k==circulation::EnergyInput::Heating?"dhw_heating":"dhw_demand")+":{\"value\":"+(v.seen?String(v.value,2):String("null"))+",\"timestamp\":"+(v.seen?number(v.utc):String("null"))+",\"fresh\":"+truth(model_.fresh(k,now,calendar))+"}";}j+="}";
 j+=",\"total\":"+aggregate(d.total)+",\"days\":[";bool comma=false;for(const auto& p:d.days)if(p.key){if(comma)j+=',';comma=true;j+="{\"key\":"+String(p.key)+",\"values\":"+aggregate(p.values)+"}";}j+="],\"months\":[";comma=false;for(const auto& p:d.months)if(p.key){if(comma)j+=',';comma=true;j+="{\"key\":"+String(p.key)+",\"values\":"+aggregate(p.values)+"}";}j+="],\"cooling\":[";
 j+="],\"collection\":{\"state\":"+quoted(model_.collectionStatus())+",\"duration_s\":"+String(model_.windowDurationS())+",\"pump_s\":"+String(model_.windowPumpS())+",\"target_s\":"+String(c.long_window_s)+",\"max_s\":"+String(c.max_window_s)+"}";
 j+=",\"heating_cycles\":{\"observed_starts\":"+String(d.heating_starts)+",\"last_start_utc\":"+(d.last_heating_start_utc?number(d.last_heating_start_utc):String("null"))+",\"last_interval_s\":"+(d.last_heating_interval_s?String(d.last_heating_interval_s):String("null"))+"},\"segments\":[";
 const unsigned count=std::min(d.segment_count,uint32_t(16));
 for(unsigned i=0;i<count;++i){const auto& segment=d.segments[(d.segment_cursor+64-count+i)%64];if(i)j+=',';
 j+="{\"start_utc\":"+number(segment.start_utc)+",\"end_utc\":"+number(segment.end_utc)+",\"duration_s\":"+String(segment.duration_s)+",\"pump_s\":"+String(segment.pump_s)+",\"starts\":"+String(segment.starts)+",\"first_c\":"+String(segment.first_c,3)+",\"last_c\":"+String(segment.last_c,3)+",\"mean_c\":"+String(segment.mean_c,3)+",\"resolution_c\":"+String(segment.resolution_c,3)+",\"source\":"+quoted(segment.source==circulation::CoolingSource::Live?"LIVE":"HISTORICAL_USER_LABEL")+",\"context_verified\":"+truth(segment.verified)+"}";}
 return j+"]}";
}

String EnergyService::csv(){
 String out="period,key,saved_kwh,lower_kwh,upper_kwh,gas_m3,circulation_kwh,covered_s,pump_runtime_s,pump_starts,reference\n";
 auto row=[&out](const char* kind,uint32_t key,const circulation::EnergyAggregate& a){out+=String(kind)+","+String(key)+",";if(a.covered_s)out+=String(a.saved_kwh,6)+","+String(a.saved_low_kwh,6)+","+String(a.saved_high_kwh,6)+","+String(a.gas_m3,6)+","+String(a.circulation_kwh,6);else out+=",,,,";out+=","+number(a.covered_s)+","+number(a.runtime_ms/1000)+","+number(a.starts)+",continuous_circulation\n";};
 const auto& d=model_.data();row("total",0,d.total);for(const auto& p:d.days)if(p.key)row("day",p.key,p.values);for(const auto& p:d.months)if(p.key)row("month",p.key,p.values);return out;
}
void EnergyService::configure(WebServer& server,circulation::Runtime& runtime){
 auto c=model_.data().config;auto net=network_;bool valid=true;
 auto numeric=[&](const char* key,float& v){if(!server.hasArg(key))return;char* end=nullptr;auto text=server.arg(key);float n=strtof(text.c_str(),&end);if(text.isEmpty()||!end||*end||!std::isfinite(n))valid=false;else v=n;};
 auto integer=[&](const char* key,uint32_t& v){float n=float(v);numeric(key,n);if(n<0||n>86400||std::floor(n)!=n)valid=false;else v=uint32_t(n);};
 auto boolean=[&](const char* key,bool& v){if(!server.hasArg(key))return;auto text=server.arg(key);if(text!="true"&&text!="false")valid=false;else v=text=="true";};
 for(int i=0;i<server.args();++i){String key=server.argName(i);bool known=false;for(auto k:{"token","tank_litres","efficiency","gas_kwh_m3","sensor_resolution_c","ttl_s","settle_s","off_window_s","on_window_s","long_window_s","max_window_s","min_windows","enabled","allow_unverified","mqtt_enabled","mqtt_host","mqtt_port","mqtt_tls","mqtt_install","mqtt_username","mqtt_password"})known|=key==k;if(!known)valid=false;}
 numeric("tank_litres",c.tank_litres);numeric("efficiency",c.efficiency);numeric("gas_kwh_m3",c.gas_kwh_m3);numeric("sensor_resolution_c",c.sensor_resolution_c);integer("ttl_s",c.ttl_s);integer("settle_s",c.settle_s);integer("off_window_s",c.off_window_s);integer("on_window_s",c.on_window_s);integer("long_window_s",c.long_window_s);integer("max_window_s",c.max_window_s);integer("min_windows",c.min_windows);boolean("enabled",c.enabled);boolean("allow_unverified",c.allow_unverified);boolean("mqtt_enabled",net.enabled);boolean("mqtt_tls",net.tls);boolean("mqtt_install",net.install);
 if(server.hasArg("mqtt_host"))net.host=server.arg("mqtt_host");if(server.hasArg("mqtt_username"))net.user=server.arg("mqtt_username");uint32_t port=net.port;integer("mqtt_port",port);if(port<1||port>65535)valid=false;else net.port=port;
 if(net.host!=network_.host||net.user!=network_.user)net.password="";
 if(server.hasArg("mqtt_password")&&!server.arg("mqtt_password").isEmpty())net.password=server.arg("mqtt_password");
 if(net.install && (!net.enabled || !net.tls || net.user.isEmpty() || net.password.isEmpty() || migration_)){
   server.send(400,"text/plain; charset=utf-8","A távoli telepítéshez hitelesített MQTT és TLS szükséges a normál firmware-ben.");return;
 }
 if(net.host.length()>128||net.user.length()>128||net.password.length()>128||(net.enabled&&net.host.isEmpty()))valid=false;
 for(size_t i=0;i<net.host.length();++i){char ch=net.host[i];if(!((ch>='a'&&ch<='z')||(ch>='A'&&ch<='Z')||(ch>='0'&&ch<='9')||ch=='.'||ch=='-'))valid=false;}
 if(!valid||!circulation::validEnergyConfig(c)){server.send(400,"text/plain; charset=utf-8","Hibás vagy ismeretlen energiabeállítás.");return;}
 auto now=circulation::Runtime::nowMs();auto status=runtime.status();if(!storage_ok_||!network_store_ok_||status.controller.pump_running||status.maintenance_acknowledged||(last_write_&&now-last_write_<10000)){server.send(409,"text/plain; charset=utf-8","Nem menthető: futó pumpa, tárolóhiba vagy 10 s íráskorlát.");return;}
 std::unique_ptr<uint8_t[]> backup(new(std::nothrow) uint8_t[record_.size()]);if(!backup){server.send(503,"text/plain","Nincs elegendő memória.");return;}auto old_size=model_.encode(backup.get(),record_.size());if(!old_size||!runtime.maintenance(true)){runtime.maintenance(false);server.send(503,"text/plain","A karbantartási szünet nincs visszaigazolva.");return;}
 bool network_changed=net.install!=network_.install||net.enabled!=network_.enabled||net.tls!=network_.tls||net.host!=network_.host||net.port!=network_.port||net.user!=network_.user||net.password!=network_.password;
 bool saved=model_.configure(c)&&save();
 if(saved&&network_changed){String text="{\"install\":"+String(truth(net.install))+",\"enabled\":"+truth(net.enabled)+",\"tls\":"+truth(net.tls)+",\"host\":"+quoted(net.host)+",\"user\":"+quoted(net.user)+",\"password\":"+quoted(net.password)+",\"port\":"+String(net.port)+"}";saved=preferences_.putString("config",text)==text.length();}
 if(!saved){model_.restore(backup.get(),old_size);save();runtime.maintenance(false);server.send(500,"text/plain; charset=utf-8","A mentés nem sikerült; a korábbi beállítást megtartottam.");return;}
 if(network_changed){if(client_){if(connected_)esp_mqtt_client_publish(client_,"circulation/availability","offline",0,1,1);esp_mqtt_client_stop(client_);esp_mqtt_client_destroy(client_);client_=nullptr;}network_=net;model_.invalidateInputs();startNetwork();}
 runtime.maintenance(false);server.send(200,"text/plain; charset=utf-8","Energiabeállítások mentve. A pumpavezérlés változatlan.");
}

bool EnergyService::publish(const String& topic,const String& payload,int qos,bool retained){
 if(!client_||!connected_)return false;
 return esp_mqtt_client_enqueue(client_,topic.c_str(),payload.c_str(),payload.length(),qos,retained,true)>=0;
}

void EnergyService::importReference(WebServer& server,circulation::Runtime& runtime){
 auto calendar=clock();auto now=circulation::Runtime::nowMs();auto status=runtime.status();
 if(!calendar.valid||!storage_ok_||status.controller.pump_running||status.maintenance_acknowledged||(last_write_&&now-last_write_<10000)){server.send(409,"text/plain","Nem importálható: óra, tároló, futó pumpa vagy 10 s íráskorlát.");return;}
 auto body=server.arg("plain");if(body.length()>6000){server.send(413,"text/plain","Túl nagy referenciaadat.");return;}
 auto doc=cJSON_Parse(body.c_str());if(!doc||!cJSON_IsArray(doc)||cJSON_GetArraySize(doc)<1||cJSON_GetArraySize(doc)>8){if(doc)cJSON_Delete(doc);server.send(400,"text/plain","1–8 címkézett történeti szakasz JSON tömbje szükséges.");return;}
 std::array<circulation::CoolingSegment,8> segments;bool valid=true;unsigned count=cJSON_GetArraySize(doc);
 for(unsigned i=0;i<count;++i){auto row=cJSON_GetArrayItem(doc,i);auto& s=segments[i];
  auto numberValue=[&](const char* key,double& value,bool integer=false){auto item=cJSON_GetObjectItemCaseSensitive(row,key);if(!cJSON_IsNumber(item)||!std::isfinite(item->valuedouble)||(integer&&std::floor(item->valuedouble)!=item->valuedouble)){valid=false;return;}value=item->valuedouble;};
  double start=0,end=0,duration=0,pump=0,starts=0,samples=0,a=0,b=0,mean=0,resolution=0;
  numberValue("start_utc",start,true);numberValue("end_utc",end,true);numberValue("duration_s",duration,true);numberValue("pump_s",pump,true);numberValue("starts",starts,true);numberValue("samples",samples,true);numberValue("first_c",a);numberValue("last_c",b);numberValue("mean_c",mean);numberValue("resolution_c",resolution);
  auto source=cJSON_GetObjectItemCaseSensitive(row,"source");if(!cJSON_IsString(source)||String(source->valuestring)!="HISTORICAL_USER_LABEL"||start<1735689600||end>calendar.utc||start>=end||duration<3600||duration>21600||pump<0||pump>duration||starts<0||starts>100||samples<3||samples>100000)valid=false;
  if(!valid)break;
  s.start_utc=int64_t(start);s.end_utc=int64_t(end);s.duration_s=uint32_t(duration);s.pump_s=uint32_t(pump);s.starts=uint32_t(starts);s.samples=uint32_t(samples);s.first_c=float(a);s.last_c=float(b);s.mean_c=float(mean);s.resolution_c=float(resolution);s.source=circulation::CoolingSource::HistoricalUserLabel;s.verified=false;
  if(!circulation::validSegment(s)||calendar.utc-s.end_utc>60*86400)valid=false;
 }
 cJSON_Delete(doc);if(!valid){server.send(400,"text/plain","Érvénytelen, lejárt vagy hiányos történeti szakasz.");return;}
 std::unique_ptr<uint8_t[]> backup(new(std::nothrow) uint8_t[record_.size()]);auto size=backup?model_.encode(backup.get(),record_.size()):0;
 if(!size||!runtime.maintenance(true)){runtime.maintenance(false);server.send(503,"text/plain","A mentési szünet nem hozható létre.");return;}
 bool ok=true;for(unsigned i=0;i<count&&ok;++i)ok=model_.importReference(segments[i],calendar.utc);
 if(ok)ok=save();
 if(!ok){model_.restore(backup.get(),size);save();}
 runtime.maintenance(false);server.send(ok?200:409,"text/plain; charset=utf-8",ok?"Címkézett történeti referenciák elmentve. Múltbeli megtakarítást nem írtam jóvá.":"Ütköző referencia vagy mentési hiba; a korábbi modell megmaradt.");
}
