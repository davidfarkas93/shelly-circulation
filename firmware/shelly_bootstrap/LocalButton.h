#pragma once
#include <cstdint>

namespace circulation {
enum class ButtonEvent : uint8_t { None, Request, Stop };
// Debounced edges only. A held button at boot cannot start the pump.
class LocalButton {
 public:
  ButtonEvent update(bool pressed,uint64_t now) {
    if(!initialized_) { initialized_=true; raw_=stable_=pressed; changed_=last_=now; return ButtonEvent::None; }
    if(now<last_) { armed_=false; raw_=stable_=pressed; changed_=now; last_=now; return ButtonEvent::None; }
    last_=now;
    if(pressed!=raw_) { raw_=pressed; changed_=now; }
    if(raw_!=stable_ && now-changed_>=50) {
      stable_=raw_;
      if(stable_) { pressed_since_=now; stop_sent_=false; }
      else {
        bool request=armed_ && !stop_sent_ && now-pressed_since_>=50;
        armed_=true;
        if(request) return ButtonEvent::Request;
      }
    }
    if(!stable_ && !raw_ && now-changed_>=50) armed_=true;
    if(stable_ && armed_ && !stop_sent_ && now-pressed_since_>=3000) {
      stop_sent_=true; return ButtonEvent::Stop;
    }
    return ButtonEvent::None;
  }
 private:
  bool initialized_=false,raw_=false,stable_=false,armed_=false,stop_sent_=false;
  uint64_t changed_=0,pressed_since_=0,last_=0;
};
}
