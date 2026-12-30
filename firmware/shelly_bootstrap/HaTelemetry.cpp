#include "HaTelemetry.h"
#include "MqttFaultAck.h"
#include <cJSON.h>
#include <WiFi.h>
#include <cmath>
#include <ctime>
namespace {
String output(cJSON* doc){if(!doc)return "";auto text=cJSON_PrintUnformatted(doc);String result=text?text:"";cJSON_free(text);cJSON_Delete(doc);return result;}
const circulation::EnergyAggregate* findDay(const circulation::EnergyData& d,uint32_t key){for(const auto& p:d.days)if(p.key==key)return &p.values;return nullptr;}
const circulation::EnergyAggregate* findMonth(const circulation::EnergyData& d,uint32_t key){for(const auto& p:d.months)if(p.key==key)return &p.values;return nullptr;}
}
String HaTelemetry::discovery(size_t index,const char* version){
 const bool button=index==circulation::kHaEntityCount;
 const circulation::HaEntity ack{circulation::kFaultAckButtonId,"","Futásidőhiba nyugtázása","button","","","",0,false};
 const auto& e=button?ack:circulation::kHaEntities[index];
 auto doc=cJSON_CreateObject();if(!doc)return "";
 cJSON_AddStringToObject(doc,"name",e.name);cJSON_AddStringToObject(doc,"unique_id",(identity_+"_"+e.id).c_str());
 cJSON_AddStringToObject(doc,"default_entity_id",(String(e.domain)+".hmv_cirkulacio_"+e.id).c_str());
 cJSON_AddStringToObject(doc,"availability_topic","circulation/availability");
 auto device=cJSON_AddObjectToObject(doc,"device");auto ids=cJSON_AddArrayToObject(device,"identifiers");cJSON_AddItemToArray(ids,cJSON_CreateString(identity_.c_str()));
 cJSON_AddStringToObject(device,"name","HMV cirkuláció");cJSON_AddStringToObject(device,"manufacturer","Shelly");cJSON_AddStringToObject(device,"model","Shelly 1 Gen4 · egyedi vezérlő");cJSON_AddStringToObject(device,"sw_version",version);
 cJSON_AddStringToObject(device,"configuration_url",("http://"+WiFi.localIP().toString()+"/").c_str());
 if(button){
  cJSON_AddStringToObject(doc,"command_topic",circulation::kFaultAckTopic);
  cJSON_AddStringToObject(doc,"command_template",circulation::kFaultAckCommandTemplate);
  cJSON_AddStringToObject(doc,"icon","mdi:alert-circle-check-outline");
  cJSON_AddBoolToObject(doc,"retain",false);
  cJSON_AddNumberToObject(doc,"qos",0);
  return output(doc);
 }
 cJSON_AddStringToObject(doc,"state_topic","circulation/state");
 if(String(e.key)=="away_active"){
  cJSON_DeleteItemFromObjectCaseSensitive(doc,"availability_topic");
  auto availability=cJSON_AddArrayToObject(doc,"availability");auto connection=cJSON_CreateObject();cJSON_AddStringToObject(connection,"topic","circulation/availability");cJSON_AddItemToArray(availability,connection);
  auto context=cJSON_CreateObject();cJSON_AddStringToObject(context,"topic","circulation/state");cJSON_AddStringToObject(context,"value_template","{{ 'online' if value_json.away_fresh else 'offline' }}");cJSON_AddItemToArray(availability,context);cJSON_AddStringToObject(doc,"availability_mode","all");
 }
 cJSON_AddNumberToObject(doc,"expire_after",90);
 String value;
 if(String(e.domain)=="binary_sensor"){value="{{ ('ON' if value_json['"+String(e.key)+"'] else 'OFF') if value_json['"+String(e.key)+"'] is not none else 'None' }}";cJSON_AddStringToObject(doc,"payload_on","ON");cJSON_AddStringToObject(doc,"payload_off","OFF");}
 else if(String(e.device_class)=="timestamp")value="{{ as_datetime(value_json['"+String(e.key)+"']).isoformat() if value_json['"+e.key+"'] is not none else 'None' }}";
 else value="{{ value_json['"+String(e.key)+"'] }}";
 cJSON_AddStringToObject(doc,"value_template",value.c_str());
 if(*e.unit)cJSON_AddStringToObject(doc,"unit_of_measurement",e.unit);
 if(*e.device_class)cJSON_AddStringToObject(doc,"device_class",e.device_class);
 if(*e.state_class)cJSON_AddStringToObject(doc,"state_class",e.state_class);
 if(*e.unit)cJSON_AddNumberToObject(doc,"suggested_display_precision",e.precision);
 if(e.diagnostic)cJSON_AddStringToObject(doc,"entity_category","diagnostic");
 return output(doc);
}
String HaTelemetry::state(EnergyService& energy,LearningService& learning,const circulation::RuntimeStatus& s,const char* version){
 auto doc=cJSON_CreateObject();if(!doc)return "";
 auto number=[&](const char* key,double value){if(std::isfinite(value))cJSON_AddNumberToObject(doc,key,value);else cJSON_AddNullToObject(doc,key);};
 auto boolean=[&](const char* key,bool value){cJSON_AddBoolToObject(doc,key,value);};
 auto text=[&](const char* key,const char* value){cJSON_AddStringToObject(doc,key,value);};
 uint64_t now=circulation::Runtime::nowMs();const auto& c=s.controller;
 boolean("hygiene_running",c.hygiene_running);
 boolean("review_cycle",c.review_cycle);boolean("review_mode",s.review_mode);boolean("pump_running",c.pump_running);boolean("operation_enabled",s.operation_enabled);boolean("learning_enabled",learning.enabled());boolean("predictive_start_enabled",s.config.predictive_enabled);boolean("controller_fault",c.fault!=circulation::Reason::NoDemand);
 boolean("away_fresh",now<s.context.expires_ms);boolean("comfort_window_open",s.comfort_window_open);
 if(now<s.context.expires_ms)boolean("away_active",s.context.occupancy==circulation::Occupancy::Away);else cJSON_AddNullToObject(doc,"away_active");
 number("effective_return_min_c",s.start_readiness.effective_return_min_c);
 number("return_trend_c",c.return_trend_c);
 boolean("thermal_control",s.config.thermal_control);
 number("thermal_proposal_s",c.thermal_proposal_ms ? c.thermal_proposal_ms / 1000.0 : NAN);
 number("thermal_proposals",c.counters.thermal_proposals);
 number("thermal_cycles",c.counters.thermal_cycles);
 number("thermal_streak",c.thermal_streak);
 boolean("thermal_warning",c.thermalWarning());
 number("predictive_starts",c.counters.predictive_starts);
 number("supply_temp_c",s.temperatures.supply.valid(now,s.config.sensor_max_age_ms)?s.temperatures.supply.c:NAN);
 number("return_temp_c",s.temperatures.returned.valid(now,s.config.sensor_max_age_ms)?s.temperatures.returned.c:NAN);
 number("temp_delta_c",s.temperatures.supply.valid(now,s.config.sensor_max_age_ms)&&s.temperatures.returned.valid(now,s.config.sensor_max_age_ms)?s.temperatures.supply.c-s.temperatures.returned.c:NAN);
 text("start_source",circulation::name(s.start_readiness.start_source));boolean("priming",c.priming);number("priming_remaining_s",(s.start_readiness.priming_remaining_ms+999)/1000);number("priming_retry_remaining_s",(s.start_readiness.priming_retry_remaining_ms+999)/1000);
 text("last_start_reason",circulation::name(c.last_start));text("controller_state",circulation::name(c.state));text("manual_block_reason",circulation::name(s.start_readiness.manual_block));text("last_stop_reason",circulation::name(c.last_stop));
 number("technical_remaining_s",(s.start_readiness.technical_remaining_ms+999)/1000);number("last_cycle_s",c.last_cycle_ms/1000.0);number("starts_total",c.counters.starts_total);number("runtime_total_s",c.counters.runtime_total_ms/1000.0);number("learned_events",learning.learnedEvents());
 auto estimate=energy.currentEstimate();const auto& data=energy.data();auto tank=energy.tankInput();bool fresh=energy.tankFresh();boolean("tank_fresh",fresh);number("tank_temp_c",fresh?tank.value:NAN);number("tank_updated_utc",tank.seen?double(tank.utc):NAN);
 text("energy_state",estimate.state);text("energy_reason",estimate.reason);number("extra_kw",estimate.available?estimate.extra_kw:NAN);number("energy_quality_pct",estimate.available?estimate.quality*100:NAN);
 time_t utc=time(nullptr);struct tm local{};bool calendar=learning.timeValid()&&localtime_r(&utc,&local);
 const auto* day=calendar?findDay(data,uint32_t((local.tm_year+1900)*10000+(local.tm_mon+1)*100+local.tm_mday)):nullptr;
 const auto* month=calendar?findMonth(data,uint32_t((local.tm_year+1900)*100+local.tm_mon+1)):nullptr;
 number("saved_today_kwh",day&&day->covered_s?day->saved_kwh:NAN);number("saved_month_kwh",month&&month->covered_s?month->saved_kwh:NAN);number("saved_total_kwh",data.total.covered_s?data.total.saved_kwh:NAN);
 number("gas_today_m3",day&&day->covered_s?day->gas_m3:NAN);number("gas_month_m3",month&&month->covered_s?month->gas_m3:NAN);number("gas_total_m3",data.total.covered_s?data.total.gas_m3:NAN);
 number("runtime_today_s",day?day->runtime_ms/1000.0:NAN);number("starts_today",day?double(day->starts):NAN);number("covered_today_s",day?double(day->covered_s):NAN);
 number("saved_low_today_kwh",day&&day->covered_s?day->saved_low_kwh:NAN);number("saved_high_today_kwh",day&&day->covered_s?day->saved_high_kwh:NAN);
 text("firmware_version",version);number("uptime_s",now/1000);
 return output(doc);
}
void HaTelemetry::poll(EnergyService& energy,LearningService& learning,circulation::Runtime& runtime,const char* version){
 if(!energy.mqttConnected())return;
 uint64_t now=circulation::Runtime::nowMs();auto gen=energy.mqttGeneration();
 if(generation_!=gen){generation_=gen;discovery_=0;last_discovery_=last_state_=0;online_sent_=false;final_state_needed_=true;}
 if(identity_.isEmpty()){identity_=WiFi.macAddress();identity_.replace(":","");identity_.toLowerCase();identity_="shelly_circulation_"+identity_;}
 constexpr size_t discovery_count=circulation::kHaEntityCount+1;
 if(discovery_<discovery_count&&now-last_discovery_>=250){
  const bool button=discovery_==circulation::kHaEntityCount;
  const char* domain=button?"button":circulation::kHaEntities[discovery_].domain;
  const char* id=button?circulation::kFaultAckButtonId:circulation::kHaEntities[discovery_].id;
  auto body=discovery(discovery_,version);String topic="homeassistant/"+String(domain)+"/"+identity_+"/"+id+"/config";
  if(!body.isEmpty()&&energy.publish(topic,body,1,true))++discovery_;
  last_discovery_=now;
 }
 auto status=runtime.status();bool finished=final_state_needed_&&discovery_==discovery_count;
 if(!last_state_||now-last_state_>=10000||status.controller.transitions!=last_transition_||finished){
  auto body=state(energy,learning,status,version);
  if(!body.isEmpty()&&energy.publish("circulation/state",body,0,false)){last_state_=now;last_transition_=status.controller.transitions;++published_;if(finished)final_state_needed_=false;
   if(!online_sent_)online_sent_=energy.publish("circulation/availability","online",1,true);
  }
 }
}
