#pragma once
#include "SensorBus.h"
#include <Arduino.h>
#include <driver/gpio.h>

namespace circulation {
// Gen4 evidence and serial-port conflict are documented in docs/SZENZOROK.md.
// This is the Shelly-side isolator input/output, NOT a direct DS18B20 GPIO.
class AddonTransport final : public OneWireTransport {
 public:
  void begin();
  bool reset() override;
  void writeBit(bool value) override;
  bool readBit() override;
  bool idleHigh() override;
  uint64_t clockMs(uint64_t fallback) const override;
 private:
  static constexpr gpio_num_t kTx=GPIO_NUM_9,kRx=GPIO_NUM_16;
  portMUX_TYPE timing_lock_=portMUX_INITIALIZER_UNLOCKED;
};
}
