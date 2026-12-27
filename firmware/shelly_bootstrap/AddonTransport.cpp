#include "AddonTransport.h"
#include <esp_timer.h>

namespace circulation {
void AddonTransport::begin() {
  // GPIO16 is also UART0 TX. Detach before configuring the isolator return input.
  Serial.end();
  gpio_set_level(kTx,1);
  gpio_set_direction(kTx,GPIO_MODE_OUTPUT);
  gpio_set_direction(kRx,GPIO_MODE_INPUT);
  gpio_set_pull_mode(kRx,GPIO_FLOATING);
}
bool AddonTransport::idleHigh() { return gpio_get_level(kRx)!=0; }
uint64_t AddonTransport::clockMs(uint64_t) const { return uint64_t(esp_timer_get_time())/1000; }
bool AddonTransport::reset() {
  for(unsigned i=0;!idleHigh()&&i<125;++i) delayMicroseconds(2);
  if(!idleHigh()) return false;
  portENTER_CRITICAL(&timing_lock_);
  gpio_set_level(kTx,0); delayMicroseconds(480);
  gpio_set_level(kTx,1); delayMicroseconds(70);
  bool present=!gpio_get_level(kRx);
  portEXIT_CRITICAL(&timing_lock_);
  delayMicroseconds(410);
  return present && idleHigh();
}
void AddonTransport::writeBit(bool value) {
  portENTER_CRITICAL(&timing_lock_);
  gpio_set_level(kTx,0);
  delayMicroseconds(value ? 6 : 60);
  gpio_set_level(kTx,1);
  portEXIT_CRITICAL(&timing_lock_);
  delayMicroseconds(value ? 64 : 10);
}
bool AddonTransport::readBit() {
  portENTER_CRITICAL(&timing_lock_);
  gpio_set_level(kTx,0); delayMicroseconds(3);
  gpio_set_level(kTx,1); delayMicroseconds(9);
  bool result=gpio_get_level(kRx)!=0;
  portEXIT_CRITICAL(&timing_lock_);
  delayMicroseconds(58);
  return result;
}
}
