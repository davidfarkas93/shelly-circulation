#include "SensorBus.h"
#include "ControllerPersistence.h"
#include <vector>
#include <stdexcept>
#include <iostream>
#include <functional>
#include <cstring>

using namespace circulation;
#define CHECK(condition) do { if(!(condition)) throw std::runtime_error(std::string(__func__)+":"+std::to_string(__LINE__)+" " #condition); } while(false)
Rom makeRom(uint8_t id,uint8_t family=0x28) { Rom rom{family,id,2,3,4,5,6,0}; rom[7]=dallasCrc(rom.data(),7); return rom; }
std::array<uint8_t,9> scratch(int16_t raw,uint8_t config=0x7f) {
  std::array<uint8_t,9> bytes{uint8_t(raw&255),uint8_t(uint16_t(raw)>>8),75,70,config,0xff,0x0c,0x10,0};
  bytes[8]=dallasCrc(bytes.data(),8); return bytes;
}
// Emulates the multidrop bus bit-by-bit, including actual ROM-search collisions.
class FakeWire : public OneWireTransport {
 public:
  struct Device { Rom rom; int16_t raw=400; bool external=true,corrupt=false; };
  std::vector<Device> devices;
  bool idle=true,complete=true,never_busy=false,present=true,delayed_busy=false;
  unsigned conversions=0;
  bool reset() override {
    mode=Mode::RomCommand; accumulator=bits=match_bytes=search_position=search_phase=0;
    active.clear(); selected=0;
    return idle && present && !devices.empty();
  }
  bool idleHigh() override { return idle; }
  void writeBit(bool value) override {
    if(mode==Mode::Search) {
      CHECK(search_phase==2);
      std::vector<size_t> filtered;
      for(auto index:active) if(bool((devices[index].rom[search_position/8]>>(search_position%8))&1)==value) filtered.push_back(index);
      active=filtered; ++search_position; search_phase=0; return;
    }
    accumulator|=uint8_t(value)<<bits;
    if(++bits==8) { auto byte=accumulator; accumulator=bits=0; consume(byte); }
  }
  bool readBit() override {
    if(mode==Mode::Search) {
      bool any_zero=false,any_one=false;
      for(auto index:active) {
        bool value=(devices[index].rom[search_position/8]>>(search_position%8))&1;
        any_zero|=!value; any_one|=value;
      }
      return search_phase++==0 ? !any_zero : !any_one;
    }
    if(mode==Mode::Power) return devices[selected].external;
    if(mode==Mode::Conversion) {
      auto poll=conversion_reads++;
      if(delayed_busy) return poll==0 || poll>=4;
      return poll==0 ? never_busy : complete;
    }
    if(mode==Mode::Scratch) {
      auto bytes=scratch(devices[selected].raw);
      if(devices[selected].corrupt) bytes[0]^=1;
      bool bit=(bytes[scratch_bit/8]>>(scratch_bit%8))&1; ++scratch_bit; return bit;
    }
    return true;
  }
 private:
  enum class Mode { RomCommand,Match,Function,Search,Power,Conversion,Scratch } mode=Mode::RomCommand;
  uint8_t accumulator=0,bits=0,match_bytes=0;
  unsigned search_position=0,search_phase=0,scratch_bit=0,conversion_reads=0;
  size_t selected=0;
  Rom matched{};
  std::vector<size_t> active;
  void consume(uint8_t byte) {
    if(mode==Mode::RomCommand) {
      if(byte==0xf0) { mode=Mode::Search; for(size_t i=0;i<devices.size();++i) active.push_back(i); }
      else if(byte==0x55) mode=Mode::Match;
      else if(byte==0xcc) mode=Mode::Function;
      else throw std::runtime_error("Unexpected ROM command");
    } else if(mode==Mode::Match) {
      matched[match_bytes++]=byte;
      if(match_bytes==8) {
        bool found=false;
        for(size_t i=0;i<devices.size();++i) if(devices[i].rom==matched) { selected=i; found=true; }
        CHECK(found); mode=Mode::Function;
      }
    } else if(mode==Mode::Function) {
      if(byte==0xb4) mode=Mode::Power;
      else if(byte==0x44) { mode=Mode::Conversion; conversion_reads=0; ++conversions; }
      else if(byte==0xbe) { mode=Mode::Scratch; scratch_bit=0; }
      else throw std::runtime_error("Unexpected function command (must not write EEPROM)");
    } else throw std::runtime_error("Unexpected write during read");
  }
};
void two_devices_are_discovered_and_individually_read() {
  FakeWire wire; wire.devices={{makeRom(1),800},{makeRom(2),432}}; SensorBus bus(wire);
  bus.tick(0); auto status=bus.snapshot(0); CHECK(status.count==2); CHECK(status.state==BusState::Converting);
  bus.tick(799); CHECK(bus.snapshot(799).devices[0].conversion_id==0);
  bus.tick(800); status=bus.snapshot(800); CHECK(status.state==BusState::Ready);
  for(size_t i=0;i<2;++i) {
    const auto& reading=status.devices[i]; CHECK(reading.error==SensorError::None); CHECK(reading.conversion_id==1);
    CHECK(reading.c==(reading.rom==makeRom(1) ? 50.0f : 27.0f));
  }
}
void scratch_crc_error_does_not_refresh_last_good_sample() {
  FakeWire wire; wire.devices={{makeRom(1),800}}; SensorBus bus(wire); bus.tick(0); bus.tick(800);
  wire.devices[0].corrupt=true; bus.tick(2000); bus.tick(2800);
  auto reading=bus.snapshot(2800).devices[0]; CHECK(reading.error==SensorError::Crc);
  CHECK(reading.measured_ms==800); CHECK(reading.conversion_id==1); CHECK(bus.snapshot(2800).crc_errors==1);
}
void no_conversion_busy_proof_rejects_power_on_85() {
  FakeWire wire; wire.devices={{makeRom(1),85*16}}; wire.never_busy=true;
  SensorBus bus(wire); bus.tick(0); bus.tick(800);
  CHECK(bus.snapshot(800).devices[0].error==SensorError::Conversion);
  CHECK(bus.snapshot(800).devices[0].conversion_id==0);
  wire.never_busy=false; bus.tick(2800); bus.tick(3600);
  CHECK(bus.snapshot(3600).devices[0].error==SensorError::PowerOn);
  bus.tick(4800); bus.tick(5600);
  CHECK(bus.snapshot(5600).devices[0].error==SensorError::None); CHECK(bus.snapshot(5600).devices[0].c==85);
}
void incomplete_conversion_and_parasite_supply() {
  FakeWire wire; wire.devices={{makeRom(1),800}}; wire.complete=false; SensorBus bus(wire);
  bus.tick(0); bus.tick(800); CHECK(bus.snapshot(800).state==BusState::Converting);
  bus.tick(1500); CHECK(bus.snapshot(1500).state==BusState::ConversionFailed);
  CHECK(std::strcmp(bus.snapshot(1500).last_conversion_error,"READY_TIMEOUT")==0);
  FakeWire parasite; parasite.devices={{makeRom(1),400,false}}; SensorBus unsupported(parasite);
  unsupported.tick(0); CHECK(unsupported.snapshot(0).devices[0].error==SensorError::UnsupportedPower);
  CHECK(parasite.conversions==0);
}
void no_devices_short_circuit_and_disconnect() {
  FakeWire empty; SensorBus missing(empty); missing.tick(0); CHECK(missing.snapshot(0).state==BusState::NoDevices);
  FakeWire shorted; shorted.idle=false; SensorBus stuck(shorted); stuck.tick(0); CHECK(stuck.snapshot(0).state==BusState::StuckLow);
  FakeWire wire; wire.devices={{makeRom(1),400}}; SensorBus bus(wire); bus.tick(0); wire.present=false; bus.tick(800);
  CHECK(bus.snapshot(800).devices[0].error==SensorError::Missing);
}
void rescan_preserves_valid_readings_and_ids_are_stable() {
  FakeWire wire; wire.devices={{makeRom(2),432},{makeRom(1),800}}; SensorBus bus(wire);
  bus.tick(0); bus.tick(800); auto first=bus.snapshot(800);
  bus.tick(30000); auto rescan=bus.snapshot(30000);
  CHECK(rescan.count==2);
  for(size_t i=0;i<2;++i) {
    CHECK(rescan.devices[i].rom==first.devices[i].rom);
    CHECK(rescan.devices[i].error==SensorError::None);
    CHECK(rescan.devices[i].measured_ms==800);
  }
  bus.tick(30800); CHECK(bus.snapshot(30800).devices[0].conversion_id==2);
  CHECK(bus.snapshot(61000).devices[0].error==SensorError::Stale);
}
void invalid_rom_unknown_family_and_bounded_search() {
  FakeWire wire; Rom bad=makeRom(1); bad[7]^=1;
  wire.devices={{bad,400},{makeRom(2,0x10),400},{makeRom(3),400}};
  SensorBus bus(wire); bus.tick(0); CHECK(bus.snapshot(0).count==1); CHECK(bus.snapshot(0).crc_errors>0);
  FakeWire many; for(uint8_t id=1;id<=10;++id) many.devices.push_back({makeRom(id),400});
  SensorBus limited(many); limited.tick(0); CHECK(limited.snapshot(0).count==8); CHECK(limited.snapshot(0).device_limit);
}
void signed_resolution_crc_and_role_storage() {
  const uint8_t check_vector[]={'1','2','3','4','5','6','7','8','9'};
  CHECK(dallasCrc(check_vector,sizeof(check_vector))==0xa1);  // CRC-8/MAXIM-DOW check value
  const std::array<uint8_t,9> power_on{0x50,0x05,0x4b,0x46,0x7f,0xff,0x0c,0x10,0x1c};
  CHECK(dallasCrc(power_on.data(),8)==power_on[8]);
  float value=0; CHECK(decodeDs18b20(scratch(-162),value)); CHECK(value==-10.125f);
  CHECK(decodeDs18b20(scratch(407,0x1f),value)); CHECK(value==25.0f);
  std::array<uint8_t,9> zeros{}; CHECK(!decodeDs18b20(zeros,value));
  SensorRoles roles{makeRom(1),makeRom(2)}; CHECK(validRoles(roles));
  char text[17]; formatRom(roles.supply,text); Rom parsed; CHECK(parseRom(text,parsed)); CHECK(parsed==roles.supply);
  CHECK(!parseRom("2800000000000000",parsed)); CHECK(!parseRom("x",parsed));
  auto record=encodeRoles(roles); SensorRoles decoded; CHECK(record.size==28);
  CHECK(decodeRoles(record.bytes.data(),record.size,decoded)); CHECK(decoded.returned==roles.returned);
  for(size_t i=0;i<record.size;++i) { auto bad=record; bad.bytes[i]^=1; CHECK(!decodeRoles(bad.bytes.data(),bad.size,decoded)); }
  for(size_t size=0;size<record.size;++size) CHECK(!decodeRoles(record.bytes.data(),size,decoded));
  roles.returned=roles.supply; CHECK(!validRoles(roles));
}
void cancellation_never_publishes_an_unproven_conversion() {
  FakeWire wire; wire.devices={{makeRom(1),400}}; SensorBus bus(wire);
  bus.tick(0); bus.cancel(200); CHECK(bus.snapshot(200).devices[0].error==SensorError::Missing);CHECK(bus.snapshot(200).conversion_errors==0);CHECK(bus.snapshot(200).cancelled_conversions==1);
  bus.tick(800); CHECK(bus.snapshot(800).devices[0].conversion_id==0);
  bus.tick(2200); bus.tick(3000); CHECK(bus.snapshot(3000).devices[0].conversion_id==1);
}
void maintenance_preserves_only_proven_fresh_samples(){
 FakeWire wire;wire.devices={{makeRom(1),400}};SensorBus bus(wire);bus.tick(0);bus.tick(800);
 bus.tick(2000);bus.cancel(2200);auto reading=bus.snapshot(2200).devices[0];
 CHECK(reading.error==SensorError::None);CHECK(reading.measured_ms==800&&reading.conversion_id==1);
 CHECK(bus.snapshot(2200).conversion_errors==0);CHECK(bus.snapshot(2200).cancelled_conversions==1);
 bus.cancel(2300);CHECK(bus.snapshot(2300).cancelled_conversions==1);
 CHECK(bus.snapshot(30801).devices[0].error==SensorError::Stale);
 wire.complete=false;bus.tick(31000);bus.tick(32500);
 CHECK(bus.snapshot(32500).devices[0].error==SensorError::Conversion);CHECK(bus.snapshot(32500).conversion_errors==1);
}
void delayed_busy_is_observed_during_conversion() {
  FakeWire wire; wire.devices={{makeRom(1),400}}; wire.delayed_busy=true;
  SensorBus bus(wire); bus.tick(0);
  CHECK(!bus.snapshot(0).busy_seen);
  bus.tick(20); bus.tick(40); bus.tick(60); bus.tick(800);
  CHECK(bus.snapshot(800).busy_seen);
  CHECK(bus.snapshot(800).state==BusState::Ready);
  CHECK(bus.snapshot(800).devices[0].c==25);
}
int main() {
  const std::pair<const char*,std::function<void()>> tests[]={
#define TEST(fn) {#fn,fn}
    TEST(two_devices_are_discovered_and_individually_read),TEST(scratch_crc_error_does_not_refresh_last_good_sample),
    TEST(no_conversion_busy_proof_rejects_power_on_85),TEST(incomplete_conversion_and_parasite_supply),
    TEST(no_devices_short_circuit_and_disconnect),TEST(rescan_preserves_valid_readings_and_ids_are_stable),
    TEST(invalid_rom_unknown_family_and_bounded_search),TEST(signed_resolution_crc_and_role_storage),
    TEST(cancellation_never_publishes_an_unproven_conversion),TEST(maintenance_preserves_only_proven_fresh_samples),TEST(delayed_busy_is_observed_during_conversion)
#undef TEST
  };
  try { for(const auto& test:tests) { test.second(); std::cout<<"PASS "<<test.first<<'\n'; } }
  catch(const std::exception& e) { std::cerr<<"FAIL "<<e.what()<<'\n'; return 1; }
  std::cout<<"11 sensor scenarios passed.\n";
}
