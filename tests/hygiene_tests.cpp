#include "ControllerCore.h"
#include "HygieneLease.h"
#include <cassert>
#include <iostream>
using namespace circulation;
struct Rig {
 CirculationController controller;
 Inputs in;
 Rig(){in.hardware_commissioned=true;in.operation_enabled=true;tick(0);}
 const Snapshot& tick(uint64_t ms,float supply=62,float returned=60){
  in.temperatures={{supply,ms,1,SensorError::None},{returned,ms,1,SensorError::None}};
  return controller.tick(ms,in);
 }
 void lease(){in.hygiene_session=1800000000;in.hygiene_until_ms=4000000;}
};
int main(){
 {HygieneLease h;int64_t utc=1800000000;
  assert(!h.receive(true,utc,utc,0,0,false,utc));
  assert(!h.receive(true,utc,utc+1,0,0,true,utc));
  assert(!h.receive(true,utc-61,utc,0,0,true,utc));
  assert(h.receive(true,utc,utc,0,0,true,utc));assert(h.live(0));assert(!h.live(90000));
  assert(h.receive(true,utc,utc+30,30000,30000,true,utc+30));assert(h.until()==120000);
  assert(!h.receive(true,utc,utc+30,30000,30000,true,utc+30));
  assert(!h.receive(true,utc,utc+121,121000,121000,true,utc+121)); // Expired lease cannot revive.
 }
 {HygieneLease h;int64_t utc=1800000000;
  for(int s=0;s<2700;s+=30)assert(h.receive(true,utc,utc+s,s*1000,s*1000,true,utc+s));
  assert(h.until()==2700000);assert(!h.live(2700000));
  assert(!h.receive(true,utc,utc+2700,2700000,2700000,true,utc+2700));
 }
 {HygieneLease h;int64_t utc=1800000000;
  assert(h.receive(true,utc,utc,100,100,true,utc));h.invalidate();
  assert(!h.receive(true,utc,utc+1,1100,1100,true,utc+1));
  assert(h.receive(true,utc+2,utc+2,2100,2100,true,utc+2));
  assert(h.receive(false,utc+2,utc+3,3100,3100,true,utc+3));assert(!h.live(3100));
 }
 {Rig r;r.lease();assert(!r.tick(29999).pump_running);assert(r.tick(30000).hygiene_running);
  assert(r.tick(700000).pump_running); // Normal max runtime and warm guard don't end the dedicated session.
  assert(r.controller.snapshot().counters.successful_cycles==0);
  r.in.hygiene_until_ms=700001;assert(!r.tick(700001).pump_running);
  assert(r.controller.snapshot().last_stop==Reason::HygieneEnded);
  r.in.hygiene_until_ms=4000000;assert(!r.tick(800000).pump_running);
  assert(r.controller.snapshot().average_warmup_ms==0);
 }
 {Rig r;r.lease();r.tick(30000);assert(!r.tick(2730000).pump_running);
  assert(r.controller.snapshot().last_stop==Reason::HygieneEnded);assert(!r.tick(2800000).pump_running);
 }
 {Rig r;r.lease();r.tick(30000);r.in.operator_stop=true;assert(!r.tick(40000).pump_running);
  r.in.operator_stop=false;assert(!r.tick(100000).pump_running);
 }
 {Rig r;r.lease();r.tick(30000);assert(!r.tick(40000,76,60).pump_running);
  assert(r.controller.snapshot().fault==Reason::OverTemperature);
 }
 {Rig r;r.lease();r.tick(30000);r.in.temperatures={};assert(!r.controller.tick(40000,r.in).pump_running);
  assert(r.controller.snapshot().fault==Reason::Sensors);r.tick(50000);assert(!r.tick(61000).pump_running);
 }
 {Rig r;r.lease();r.tick(30000);r.in.maintenance=true;assert(!r.tick(40000).pump_running);
  r.in.maintenance=false;assert(!r.tick(100000).pump_running);
 }
 {Rig r;r.lease();r.in.context.hard_inhibit=true;r.in.context.expires_ms=100000;
  assert(!r.tick(30000).pump_running);
 }
 {Rig r;assert(!r.tick(30000).pump_running);r.lease();r.in.tank={30,30000,100000};
  assert(!r.tick(40000).pump_running);
 }
 std::cout<<"Hygiene: 12 lease, runtime, cancellation and safety scenarios passed\n";
}
