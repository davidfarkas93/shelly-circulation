# Shelly Circulation

![CI](https://github.com/davidfarkas93/shelly-circulation/actions/workflows/ci.yml/badge.svg)

Custom firmware for a domestic hot water circulation pump on a **Shelly 1 Gen4** with an ESP32-C6 and 8 MB of flash. The controller handles demand, temperature readings, pump runtime and cooldown locally. It includes a Hungarian web interface, optional MQTT and Home Assistant telemetry, adaptive scheduling and energy estimates.

This is an independent project. The automated checks cover software behavior and firmware image layout. They do not validate a physical installation.

## Run the offline tests

Use Clang with AddressSanitizer and UndefinedBehaviorSanitizer, Python 3 and Node.js. CI uses Node 26.13.1.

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

The check compiles a temporary copy with disposable credentials. It validates ESP32-C6 headers, DIO flash configuration, the merged image, partition boundaries and both OTA slots. It discards the images and writes a verification report to `build-tests/firmware-report.json`. GitHub Actions runs the same check, scans for secrets and publishes only the report.

## Local builds

Copy `firmware/shelly_bootstrap/secrets.example.h` to `secrets.h` in the same directory. Replace both placeholders with distinct random values before running `sh build.sh`. Keep the header and the resulting images private. The images embed credentials. Neither build command flashes a device.

The default build will only initialize an erased filesystem partition if mounting fails. It leaves unfamiliar nonempty partitions intact. Site-specific provisioning, diagnostics and deployment scripts are outside this repository.
