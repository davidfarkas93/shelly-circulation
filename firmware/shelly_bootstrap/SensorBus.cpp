#include "SensorBus.h"
#include <cmath>
#include <cstring>

namespace circulation {
uint8_t dallasCrc(const uint8_t* bytes,size_t size) {
  uint8_t crc=0;
  for(size_t n=0;n<size;++n) {
    uint8_t byte=bytes[n];
    for(int bit=0;bit<8;++bit) {
      bool feedback=(crc^byte)&1;
      crc>>=1;
      if(feedback) crc^=0x8c;
      byte>>=1;
    }
  }
  return crc;
}
bool validRom(const Rom& rom) { return rom[0]==0x28 && dallasCrc(rom.data(),7)==rom[7]; }
bool parseRom(const char* text,Rom& rom) {
  if(!text || std::strlen(text)!=16) return false;
  auto nibble=[](char c)->int {
    if(c>='0'&&c<='9') return c-'0';
    if(c>='a'&&c<='f') return c-'a'+10;
    if(c>='A'&&c<='F') return c-'A'+10;
    return -1;
  };
  Rom result;
  for(size_t i=0;i<8;++i) {
    int hi=nibble(text[i*2]),lo=nibble(text[i*2+1]);
    if(hi<0||lo<0) return false;
    result[i]=uint8_t(hi*16+lo);
  }
  if(!validRom(result)) return false;
  rom=result; return true;
}
void formatRom(const Rom& rom,char (&text)[17]) {
  constexpr char hex[]="0123456789ABCDEF";
  for(size_t i=0;i<8;++i) { text[2*i]=hex[rom[i]>>4]; text[2*i+1]=hex[rom[i]&15]; }
  text[16]=0;
}
bool validRoles(const SensorRoles& roles) {
  return validRom(roles.supply)&&validRom(roles.returned)&&roles.supply!=roles.returned;
}
bool decodeDs18b20(const std::array<uint8_t,9>& bytes,float& c) {
  if(dallasCrc(bytes.data(),8)!=bytes[8] || (bytes[4]&0x9f)!=0x1f) return false;
  uint16_t raw=uint16_t(bytes[0])|(uint16_t(bytes[1])<<8);
  unsigned resolution=(bytes[4]>>5)&3;
  raw &= uint16_t(0xffffu << (3-resolution));
  int32_t signed_raw=raw>=0x8000 ? int32_t(raw)-65536 : int32_t(raw);
  float result=signed_raw/16.0f;
  if(!std::isfinite(result)||result < -55 || result > 125) return false;
  c=result; return true;
}
void OneWireTransport::writeByte(uint8_t byte) { for(int bit=0;bit<8;++bit) writeBit((byte>>bit)&1); }
uint8_t OneWireTransport::readByte() {
  uint8_t result=0; for(int bit=0;bit<8;++bit) if(readBit()) result|=uint8_t(1<<bit); return result;
}
void OneWireTransport::select(const Rom& rom) { writeByte(0x55); for(auto byte:rom) writeByte(byte); }
void SensorBus::scan() {
  auto previous_readings=data_.devices;
  size_t previous_count=data_.count;
  data_.count=0; data_.device_limit=false;
  if(!wire_.idleHigh()) { data_.state=BusState::StuckLow; return; }
  Rom previous{};
  unsigned last_branch=0;
  // Bounded search also handles unrelated/invalid families without looping forever.
  for(unsigned pass=0;pass<32;++pass) {
    if(!wire_.reset()) { data_.state=BusState::NoDevices; return; }
    wire_.writeByte(0xf0);
    Rom current=previous;
    unsigned branch=0;
    for(unsigned position=1;position<=64;++position) {
      bool bit=wire_.readBit(),complement=wire_.readBit();
      if(bit&&complement) { ++data_.search_errors; data_.state=BusState::NoDevices; return; }
      unsigned byte=(position-1)/8,mask=1u<<((position-1)%8);
      bool direction;
      if(bit!=complement) direction=bit;
      else {
        direction=position<last_branch ? bool(previous[byte]&mask) : position==last_branch;
        if(!direction) branch=position;
      }
      if(direction) current[byte]|=uint8_t(mask); else current[byte]&=uint8_t(~mask);
      wire_.writeBit(direction);
    }
    if(dallasCrc(current.data(),7)!=current[7]) { ++data_.crc_errors; ++data_.search_errors; }
    else if(current[0]==0x28) {
      if(data_.count==data_.devices.size()) { data_.device_limit=true; break; }
      SensorReading reading;
      reading.rom=current;
      for(size_t i=0;i<previous_count;++i) if(previous_readings[i].rom==current) reading=previous_readings[i];
      bool power_checked=false;
      if(wire_.reset()) {
        wire_.select(current);
        wire_.writeByte(0xb4);  // READ POWER SUPPLY: never assume parasite power works through an isolator.
        reading.externally_powered=wire_.readBit();
        power_checked=true;
      }
      if(!power_checked) { reading.externally_powered=false; reading.error=SensorError::Missing; }
      else if(!reading.externally_powered) reading.error=SensorError::UnsupportedPower;
      data_.devices[data_.count++]=reading;
    }
    previous=current;
    last_branch=branch;
    if(!branch) break;
    if(pass==31) { ++data_.search_errors; data_.device_limit=true; }
  }
  data_.state=data_.count ? BusState::Reading : BusState::NoDevices;
}
void SensorBus::conversionFailure() {
  ++data_.conversion_errors;
  for(size_t i=0;i<data_.count;++i) if(data_.devices[i].externally_powered) {
    data_.devices[i].error=SensorError::Conversion; data_.devices[i].consecutive_85=0;
  }
  data_.state=BusState::ConversionFailed;
  converting_=false;
}
void SensorBus::cancel(uint64_t now) {
  // Maintenance aborts an unfinished conversion, not a proven sensor sample.
  // Keep its original age/sequence; real CRC/conversion errors and staleness remain visible.
  if(converting_) { converting_=false;++data_.cancelled_conversions;data_.state=BusState::Reading; }
  next_cycle_=now+2000;
}
void SensorBus::tick(uint64_t now) {
  if(converting_) {
    bool ready=wire_.readBit();
    ++data_.status_polls;
    data_.last_poll_ready=ready;
    busy_observed_ |= !ready;
    data_.busy_seen=busy_observed_;
    uint64_t elapsed=now>=conversion_started_ ? now-conversion_started_ : 0;
    if(elapsed<800) return;  // Poll through the whole conversion, not just once at command return.
    if(!ready && elapsed<1500) return;
    if(!busy_observed_ || !ready) {
      data_.last_conversion_error=!busy_observed_ ? "BUSY_NOT_SEEN" : "READY_TIMEOUT";
      conversionFailure(); next_cycle_=now+2000; return;
    }
    data_.last_conversion_error="NONE";
    converting_=false;
    if(++sequence_==0) ++sequence_;
    for(size_t i=0;i<data_.count;++i) {
      auto& reading=data_.devices[i];
      if(!reading.externally_powered) continue;
      if(!wire_.reset()) { reading.error=SensorError::Missing; reading.consecutive_85=0; continue; }
      wire_.select(reading.rom); wire_.writeByte(0xbe);
      std::array<uint8_t,9> bytes; for(auto& byte:bytes) byte=wire_.readByte();
      if(dallasCrc(bytes.data(),8)!=bytes[8]) { reading.error=SensorError::Crc; reading.consecutive_85=0; ++data_.crc_errors; continue; }
      float c;
      if(!decodeDs18b20(bytes,c) || c < -20 || c > 100) { reading.error=SensorError::Range; reading.consecutive_85=0; continue; }
      // A power-on 85 C is not accepted without an observed busy->complete conversion.
      // Once conversion is proven, a real 85 C must remain visible (over-temperature guard).
      if(c==85.0f) {
        if(reading.consecutive_85<2) ++reading.consecutive_85;
        if(reading.consecutive_85<2) { reading.error=SensorError::PowerOn; continue; }
      } else reading.consecutive_85=0;
      reading.c=c; reading.measured_ms=now; reading.conversion_id=sequence_; reading.error=SensorError::None;
    }
    data_.state=BusState::Ready;
    next_cycle_=now+1200;
    return;
  }
  if(now>=next_scan_) { scan(); next_scan_=now+30000; }
  if(!data_.count || now<next_cycle_) return;
  bool external=false;
  for(size_t i=0;i<data_.count;++i) external |= data_.devices[i].externally_powered;
  if(!external) { next_cycle_=now+2000; return; }
  if(!wire_.reset()) { data_.last_conversion_error="NO_PRESENCE_AT_START"; conversionFailure(); next_cycle_=now+2000; return; }
  wire_.writeByte(0xcc); wire_.writeByte(0x44);
  busy_observed_=!wire_.readBit();
  data_.busy_seen=busy_observed_;
  data_.last_poll_ready=!busy_observed_;
  data_.status_polls=1;
  conversion_started_=wire_.clockMs(now);
  converting_=true;
  data_.state=BusState::Converting;
}
BusSnapshot SensorBus::snapshot(uint64_t now) const {
  auto result=data_;
  for(size_t i=0;i<result.count;++i) {
    auto& reading=result.devices[i];
    if(reading.error==SensorError::None && (now<reading.measured_ms || now-reading.measured_ms>30000)) reading.error=SensorError::Stale;
  }
  return result;
}
const char* name(BusState state) {
  switch(state) {
    case BusState::Starting: return "STARTING"; case BusState::NoDevices: return "NO_DEVICES";
    case BusState::StuckLow: return "BUS_STUCK_LOW"; case BusState::Converting: return "CONVERTING";
    case BusState::Reading: return "READING"; case BusState::Ready: return "READY";
    case BusState::ConversionFailed: return "CONVERSION_FAILED";
  }
  return "UNKNOWN";
}
}
