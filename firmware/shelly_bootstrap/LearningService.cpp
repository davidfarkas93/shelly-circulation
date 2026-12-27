#include "LearningService.h"
#include "ComfortPreview.h"
#include <esp_sntp.h>
#include <esp_partition.h>
#include <mbedtls/sha256.h>
#if __has_include("stock_fingerprint.h")
#include "stock_fingerprint.h"
#endif
#include <cstring>
#include <memory>
#include <new>
#include <atomic>
#include <ctime>
#include <algorithm>

namespace {
std::atomic<bool> synced{false};
void synchronized(struct timeval*) { synced.store(true); }
String num(uint64_t n) { char b[24];snprintf(b,sizeof(b),"%llu",(unsigned long long)n);return String(b); }
const char* jsonBool(bool v) { return v ? "true" : "false"; }
}
void LearningService::begin() {
  storage_ok_=LittleFS.begin(false);
  if(!storage_ok_) {
    // Never format an unknown existing filesystem. Initialize only erased storage
    // or stock residue explicitly recognized by a local configuration.
    auto partition=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,ESP_PARTITION_SUBTYPE_DATA_SPIFFS,"spiffs");
    bool readable=partition!=nullptr,erased=true;
    mbedtls_sha256_context hash;mbedtls_sha256_init(&hash);
    readable=readable && mbedtls_sha256_starts(&hash,0)==0;
    for(size_t offset=0;readable && offset<partition->size;offset+=buffer_.size()) {
      size_t n=std::min(buffer_.size(),size_t(partition->size-offset));
      readable=esp_partition_read(partition,offset,buffer_.data(),n)==ESP_OK;
      if(readable)readable=mbedtls_sha256_update(&hash,buffer_.data(),n)==0;
      for(size_t i=0;i<n;++i)erased &= buffer_[i]==0xff;
    }
    uint8_t digest[32]{};readable=readable && mbedtls_sha256_finish(&hash,digest)==0;
    mbedtls_sha256_free(&hash);
    char hex[65]{};for(size_t i=0;i<32;++i)snprintf(hex+2*i,3,"%02x",digest[i]);
    // A verified, device-specific stock image digest may be supplied privately.
#ifdef CIRCULATION_STOCK_SHA256
    const bool archived_stock=std::strcmp(hex,CIRCULATION_STOCK_SHA256)==0;
#else
    const bool archived_stock=false;
#endif
    if(readable && (erased || archived_stock) && LittleFS.format())storage_ok_=LittleFS.begin(false);
  }
  if(storage_ok_) {
    LittleFS.mkdir("/circulation");
    auto file=LittleFS.open("/circulation/model.bin","r");
    if(file) {
      size_t n=file.size();
      if(n>buffer_.size() || file.read(buffer_.data(),n)!=n || !learner_.restore(buffer_.data(),n))fallback_=true;
      file.close();
    }
  }
  if(storage_ok_) {
    auto file=LittleFS.open("/circulation/review.bin","r");
    if(file){auto n=file.size();if(n>buffer_.size()||file.read(buffer_.data(),n)!=n||!review_.restore(buffer_.data(),n))review_fallback_=true;file.close();}
  }
  event_cursor_=learner_.data().cursor;review_saved_revision_=review_.data().revision;
  saved_revision_=learner_.data().revision;
  esp_sntp_set_time_sync_notification_cb(synchronized);
  configTzTime("CET-1CEST,M3.5.0,M10.5.0/3","pool.ntp.org","time.cloudflare.com","time.google.com");
}
circulation::CalendarTime LearningService::clock() const {
  time_t now=time(nullptr); struct tm local{};
  bool valid=synced.load() && now>=1735689600 && now<4102444800LL && localtime_r(&now,&local);
  return {valid,valid ? int64_t(now) : 0,uint16_t(valid ? ((local.tm_wday+6)%7)*96+local.tm_hour*4+local.tm_min/15 : 0),valid?circulation::civilDay(local.tm_year+1900,unsigned(local.tm_mon+1),unsigned(local.tm_mday)):0};
}
bool LearningService::timeValid() const { return clock().valid; }
bool LearningService::save() {
  if(!storage_ok_) return false;
  size_t n=learner_.encode(buffer_.data(),buffer_.size());
  write_ok_=false;
  if(n) {
    auto file=LittleFS.open("/circulation/model.tmp","w");
    if(file) {
      bool complete=file.write(buffer_.data(),n)==n;
      file.flush();file.close();
      if(complete)write_ok_=LittleFS.rename("/circulation/model.tmp","/circulation/model.bin");
    }
  }
  last_write_=circulation::Runtime::nowMs();
  if(write_ok_) { saved_revision_=learner_.data().revision;dirty_since_=0;++writes_; }
  return write_ok_;
}
void LearningService::refreshModel(circulation::CalendarTime time) {
  int64_t day=time.valid?time.utc/86400:-1;
  if(model_revision_==learner_.data().revision && model_day_==day && review_model_revision_==review_.data().revision)return;
  comfort_.rebuild(learner_.data(),time.valid?time.utc:0,&review_.data().misses);review_model_revision_=review_.data().revision;model_revision_=learner_.data().revision;model_day_=day;
}
void LearningService::poll(circulation::Runtime& runtime) {
  auto now=circulation::Runtime::nowMs();
  if(now-last_poll_<200) return;
  last_poll_=now;
  auto s=runtime.status();
  auto calendar=clock();
  away_fresh_=now<s.context.expires_ms;away_active_=away_fresh_&&s.context.occupancy==circulation::Occupancy::Away;
  predictive_enabled_=s.config.predictive_enabled;
  bool heating_known=now<s.heating_expires_ms;
  learner_.tick(now,s.temperatures,s.controller.pump_running,s.maintenance_acknowledged,calendar,away_active_,heating_known&&s.dhw_heating);
  refreshModel(calendar);window_open_=calendar.valid&&comfort_.covers(calendar.week_slot);
  local_day_=calendar.local_day;
  std::bitset<96> covered,sources;
  const unsigned weekday=calendar.week_slot/96;
  for(unsigned q=0;q<96;++q){covered[q]=comfort_.covers(uint16_t(weekday*96+q));sources[q]=comfort_.evidence(weekday,q).qualified||comfort_.dailyOverride(uint16_t(weekday*96+q));}
  bool proxy=false;const auto& data=learner_.data();
  if(data.cursor!=event_cursor_&&data.count){const auto& event=data.events[(data.cursor+31)%32];proxy=event.outcome==circulation::LearningOutcome::Learned||event.outcome==circulation::LearningOutcome::Merged;}event_cursor_=data.cursor;
  circulation::ReviewInput input;
  input.now=now;input.utc=calendar.utc;input.local_day=calendar.local_day;input.slot=calendar.week_slot;input.time_valid=calendar.valid;
  input.enabled=s.operation_enabled&&s.config.automatic_enabled&&s.config.predictive_enabled&&learner_.data().config.enabled&&s.config.ready_return_min_c>34;
  input.home=away_fresh_&&s.context.occupancy==circulation::Occupancy::Home;
  input.heating_clear=heating_known&&!s.dhw_heating;
  input.hot_tank=s.tank.valid(now)&&s.tank.c>=s.config.supply_min_c;
  input.pump=s.controller.pump_running;input.automatic_cycle=s.controller.review_cycle;
  input.maintenance=s.maintenance_acknowledged;
  input.healthy=s.controller.fault==circulation::Reason::NoDemand&&s.temperatures.supply.valid(now,s.config.sensor_max_age_ms)&&s.temperatures.returned.valid(now,s.config.sensor_max_age_ms);
  input.settle_remaining_s=learner_.settleRemaining(now);input.supply=s.temperatures.supply.c;input.returned=s.temperatures.returned.c;input.tank=s.tank.c;input.use_proxy=proxy;
  review_.tick(input,covered,sources);
  bool allowed=window_open_&&(!review_.active()||review_.canStart()||(s.controller.pump_running&&s.controller.review_cycle));
  runtime.updateComfortWindow(allowed,calendar.valid?now+15000:0,review_.active());
  if(learner_.data().revision==saved_revision_&&review_.data().revision==review_saved_revision_) return;
  if(!dirty_since_)dirty_since_=now;
  // Batch evidence/model writes, never flash-write every sensor sample/event.
  if(now-dirty_since_<300000 || (last_write_ && now-last_write_<300000) || s.controller.pump_running || s.maintenance_acknowledged)return;
  if(runtime.maintenance(true)){if(learner_.data().revision!=saved_revision_)save();if(review_.data().revision!=review_saved_revision_)saveReview();}
  runtime.maintenance(false);
}
bool LearningService::configure(circulation::LearningConfig c) {
  auto now=circulation::Runtime::nowMs();
  if(last_write_ && now-last_write_<10000)return false;
  auto old=learner_.data().config;
  if(!learner_.configure(c))return false;
  if(save())return true;
  learner_.configure(old);return false;
}
bool LearningService::reset() {
  if(last_write_ && circulation::Runtime::nowMs()-last_write_<10000)return false;
  if(!storage_ok_)return false;
  std::unique_ptr<uint8_t[]> old(new(std::nothrow) uint8_t[buffer_.size()]);
  if(!old)return false;
  auto n=learner_.encode(old.get(),buffer_.size());
  if(!n)return false;
  learner_.reset();review_.reset();if(save()&&saveReview())return true;
  learner_.restore(old.get(),n);return false;
}
bool LearningService::saveReview() {
 if(!storage_ok_)return false;size_t n=review_.encode(buffer_.data(),buffer_.size());review_storage_ok_=false;
 if(n){auto f=LittleFS.open("/circulation/review.tmp","w");if(f){bool ok=f.write(buffer_.data(),n)==n;f.flush();f.close();if(ok)review_storage_ok_=LittleFS.rename("/circulation/review.tmp","/circulation/review.bin");}}
 last_write_=circulation::Runtime::nowMs();if(review_storage_ok_){review_saved_revision_=review_.data().revision;++writes_;}return review_storage_ok_;
}
bool LearningService::configureReview(bool enabled) {
 if(last_write_&&circulation::Runtime::nowMs()-last_write_<10000)return false;
 bool prior=review_.data().enabled;review_.configure(enabled);if(saveReview())return true;review_.configure(prior);return false;
}
String LearningService::reviewJson() const {
 const auto& d=review_.data();String j="{\"enabled\":"+String(jsonBool(d.enabled))+",\"review_day\":"+jsonBool(review_.reviewDay())+",\"active\":"+jsonBool(review_.active())+",\"state\":\""+review_.status()+"\",\"target_c\":34,\"minimum_exposure_s\":300,\"exposure_s\":"+String(review_.exposureSeconds());
 j+=",\"not_before_day\":"+String(d.not_before_day)+",\"next_weekday\":"+String(local_day_?review_.nextDay(local_day_+1,false):0)+",\"next_weekend\":"+String(local_day_?review_.nextDay(local_day_+1,true):0);
 j+=",\"storage_ok\":"+String(jsonBool(storage_ok_&&review_storage_ok_))+",\"storage_fallback\":"+jsonBool(review_fallback_)+",\"pending_save\":"+jsonBool(d.revision!=review_saved_revision_)+",\"adjustments\":[";
 bool comma=false;for(unsigned i=0;i<192;++i)if(d.misses[i]||d.confirmations[i]||d.negative_checks[i]){if(comma)j+=',';comma=true;
 j+="{\"group\":\""+String(i<96?"WEEKDAY":"WEEKEND")+"\",\"quarter\":"+String(i%96)+",\"consecutive_misses\":"+String(d.misses[i])+",\"negative_checks\":"+String(d.negative_checks[i])+",\"confirmations\":"+String(d.confirmations[i])+",\"multiplier\":"+String(circulation::ComfortReview::multiplier(d.misses[i]),3)+"}";}
 j+="],\"events\":[";for(uint32_t q=0;q<d.count;++q){const auto& e=d.records[(d.cursor+16-d.count+q)%16];if(q)j+=',';j+="{\"day\":"+String(e.day)+",\"slot\":"+String(e.slot)+",\"exposure_s\":"+String(e.exposure_s)+",\"outcome\":\""+circulation::name(e.outcome)+"\"}";}
 return j+"]}";
}
String LearningService::json() {
  auto t=clock();refreshModel(t);const auto& d=learner_.data();auto now=circulation::Runtime::nowMs();
  String j; j.reserve(10000);
  j="{\"learning_enabled\":"+String(jsonBool(d.config.enabled))+",\"predictive_start_enabled\":"+String(jsonBool(predictive_enabled_))+",\"time_valid\":"+jsonBool(t.valid);
  j+=",\"utc\":"+(t.valid ? num(t.utc) : String("null"))+",\"timezone\":\"Europe/Budapest\",\"detector_state\":\""+learner_.status()+"\"";
  j+=",\"rise_c\":"+String(learner_.currentRise(),2)+",\"slope_c_min\":"+String(learner_.currentSlope(),2);
  j+=",\"settle_remaining_s\":"+String(learner_.settleRemaining(now))+",\"accepted\":"+String(d.accepted)+",\"merged\":"+String(d.merged);
  j+=",\"storage_ok\":"+String(jsonBool(storage_ok_ && write_ok_))+",\"storage_fallback\":"+jsonBool(fallback_);
  j+=",\"pending_save\":"+String(jsonBool(d.revision!=saved_revision_))+",\"writes_this_boot\":"+String(writes_);
  j+=",\"config\":{\"enabled\":"+String(jsonBool(d.config.enabled))+",\"rise_c\":"+String(d.config.rise_c,2)+",\"slope_c_min\":"+String(d.config.slope_c_min,2)+",\"settle_s\":"+String(d.config.settle_s)+",\"merge_s\":"+String(d.config.merge_s)+"},\"slots\":[";
  bool comma=false;
  for(size_t i=0;i<d.slots.size();++i) { const auto& s=d.slots[i];if(!s.events)continue;
    if(comma)j+=',';comma=true;
    float w=circulation::SupplyLearning::weight(s,t.valid ? t.utc : int64_t(s.last_day)*86400);
    j+="{\"slot\":"+String(unsigned(i))+",\"weight\":"+String(w,3)+",\"events\":"+String(s.events)+",\"days\":"+String(s.days)+",\"confidence\":"+String(std::min(1.0f,s.days/4.0f)*std::min(1.0f,w/1.4f),3);
    j+=",\"age_days\":"+(t.valid ? num(uint64_t(std::max(int64_t(0),t.utc/86400-int64_t(s.last_day)))) : String("null"))+"}";
  }
  j+="],\"events\":[";
  for(uint32_t i=0;i<d.count;++i) { const auto& e=d.events[(d.cursor+32-d.count+i)%32];if(i)j+=',';
    j+="{\"utc\":"+(e.utc ? num(e.utc) : String("null"))+",\"slot\":"+String(e.slot)+",\"outcome\":\""+circulation::name(e.outcome)+"\",\"source\":\"SUPPLY_RISE_PROXY\"";
    j+=",\"from_c\":"+String(e.from_c,2)+",\"to_c\":"+String(e.to_c,2)+",\"rise_c\":"+String(e.to_c-e.from_c,2)+",\"slope_c_min\":"+String(e.slope,2);
    j+=",\"duration_s\":"+String(e.duration_ms/1000.0f,1)+",\"pump_off_s\":"+String(e.pump_off_s)+",\"return_c\":"+(e.return_valid ? String(e.return_c,2) : String("null"))+"}";
  }
  j+="],\"comfort_preview\":{\"mode\":\"GROUPED_COMFORT\",\"controls_pump\":"+String(jsonBool(predictive_enabled_))+",\"lead_minutes\":15,\"slot_minutes\":15";
  j+=",\"window_count\":"+String(comfort_.windowCount())+",\"covered_minutes\":"+String(comfort_.coveredSlots()*15);
  j+=",\"evidence_policy\":\"WEEKDAY_WEEKEND_WITH_DAILY_EVIDENCE\",\"minimum_support_days\":2,\"tolerance_minutes\":30,\"maximum_age_days\":42";
  j+=",\"away_active\":"+String(jsonBool(away_active_))+",\"away_fresh\":"+String(jsonBool(away_fresh_));
  j+=",\"window_open\":"+String(jsonBool(t.valid&&comfort_.covers(t.week_slot)))+",\"time_valid\":"+String(jsonBool(t.valid))+",\"windows\":[";
  comma=false;
  for(uint16_t i=0;i<circulation::ComfortModel::kSlots;++i) if(comfort_.startsAt(i)) {
    const auto w=comfort_.windowAt(i);if(comma)j+=',';comma=true;
    uint32_t last_day=0;uint16_t support=0;bool daily=false;
    for(uint16_t q=0;q<w.slot_count;++q) {
      auto at=(w.start_slot+q)%circulation::ComfortModel::kSlots;
      const auto& e=comfort_.evidence(at/96,at%96);last_day=std::max(last_day,e.latest_day);support=std::max(support,e.support_days);daily|=comfort_.dailyOverride(at);
    }
    j+="{\"start_slot\":"+String(w.start_slot)+",\"slot_count\":"+String(w.slot_count)+",\"support_days\":"+String(support)+",\"daily_evidence\":"+String(jsonBool(daily));
    j+=",\"latest_age_days\":"+(t.valid ? num(uint64_t(std::max(int64_t(0),t.utc/86400-int64_t(last_day)))) : String("null"))+"}";
  }
  return j+"],\"review\":"+reviewJson()+"}}";
}
