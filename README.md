# Shelly Circulation

![CI](https://github.com/davidfarkas93/shelly-circulation/actions/workflows/ci.yml/badge.svg)

Custom firmware for a domestic hot water circulation pump on a **Shelly 1 Gen4** with an ESP32-C6 and 8 MB of flash. The controller handles demand, temperature readings, pump runtime and cooldown locally. It includes a Hungarian web interface, optional MQTT and Home Assistant telemetry, adaptive scheduling and energy estimates.

This is an independent project. The automated checks cover software behavior and firmware image layout. They do not validate a physical installation.

## Circulation temperature

With the default settings, a fresh tank reading of 40 °C sets the normal return target to 34 °C. At 42 °C the target is 36 °C, and at 44 °C or above it stays at 38 °C. The controller subtracts the configured temperature difference from the tank reading, limits the reduction to 34 °C and never exceeds the configured return target. The local supply must also be within the configured difference above the return.

A fresh tank reading below the start minimum (40 °C by default) still blocks normal starts. If the tank reading is missing, expired, invalid or below that minimum, the controller uses the configured return target, even mid-cycle.

## Run the offline tests

Use Clang with AddressSanitizer and UndefinedBehaviorSanitizer, Python 3 with cryptography, and Node.js. Install the Mbed TLS and cJSON development packages for the device signature and direct update simulations. CI uses Node 26.13.1.

```sh
node --version
sh test.sh
```

The suite covers simulated sensor failures, control decisions, learning, energy accounting, persistence, the Home Assistant schema and the embedded UI. Node is required for the UI tests. The legacy energy test uses a fixed synthetic record produced with the v1 codec. It represents 8,000 simulated observation steps followed by 60 seconds of pump runtime.

## Verify the firmware build

Install Arduino CLI 1.5.1, then run these commands from the repository root.

```sh
arduino-cli core update-index
arduino-cli core install esp32:esp32@3.3.11
python3 tools/check_build.py
```

The check compiles a temporary copy with a disposable signing key. It validates ESP32-C6 headers, DIO flash configuration, the merged image, partition boundaries and both OTA slots. It discards the images and writes a verification report to `build-tests/firmware-report.json`. GitHub Actions runs the same check, scans for secrets and publishes only the report.

## Firmware releases

Read [Releases and recovery](RELEASES.md) before using any build. The controller reads its login and setup AP passwords from NVS. A controller without a valid record leaves the relay off and does not start networking. Existing controllers need one private migration. Subsequent versions use the same signed OTA image for every provisioned controller on this hardware.

With MQTT configured, the controller advertises Home Assistant firmware updates and reads the signed release manifest directly from GitHub over HTTPS. Installation is opt-in and requires authenticated MQTT over TLS. Keep the signed web uploader for recovery. No tool in the verification suite accesses a live device.

The default build will only initialize an erased filesystem partition if mounting fails. It leaves unfamiliar nonempty partitions intact. Site-specific provisioning, diagnostics and deployment scripts are outside this repository.
