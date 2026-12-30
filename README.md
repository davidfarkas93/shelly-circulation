# Shelly Circulation

![CI](https://github.com/davidfarkas93/shelly-circulation/actions/workflows/ci.yml/badge.svg)

Custom firmware for a domestic hot water circulation pump on a **Shelly 1 Gen4** with an ESP32-C6 and 8 MB of flash. The controller handles demand, temperature readings, pump runtime and cooldown locally. It includes a Hungarian web interface, optional MQTT and Home Assistant telemetry, adaptive scheduling and energy estimates.

This is an independent project. The automated checks cover software behavior and firmware image layout. They do not validate a physical installation.

## Circulation temperature

Normal comfort defaults to a return of at least 38 °C and a supply minus return difference of at most 6 °C for 10 seconds. Saved calibration and minimum runtime still apply. The tank no longer lowers the normal target. A fresh tank reading below the configured start minimum still blocks normal starts.

**Observation is the default.** Only normal automatic comfort windows configured for 600 seconds qualify. Manual, external, review, hygiene, diagnostic and shorter cycles keep their own rules. At 480 seconds or later, the controller checks for 30 continuous seconds of all the following conditions. Evidence can accumulate before minute eight.

- Supply at least 38 °C, return at least 35 °C and supply minus return between 0 and 5 °C.
- Return at least 2 °C above its starting value, with no more than 0.5 °C change in either direction over one minute. The controller interpolates between timestamped readings. Above 37.5 °C, a rise since the previous conversion or over the minute defers the stop.
- Fresh tank reading of at least 40 °C. Normal target stability, hard limits and safety checks take priority.

In observation mode the dashboard and Home Assistant show the first proposed stop time in seconds from startup of the cycle (`thermal_proposal_s`) alongside the actual `last_stop_reason`. The time and one-minute change (`return_trend_c`) remain available until the next start or reboot. The normal target (`effective_return_min_c`) remains distinct from the 35 °C fallback floor. Observation leaves the timeout counter and three-timeout latch in force.

After validation, **Vezérlési beállítások → Hőkorlát 10 perces komfortciklusban** allows explicit activation. An actual `THERMAL_LIMIT_REACHED` stop enters cooldown, breaks the timeout streak and contributes neither a comfort success nor a warmup sample. Three consecutive qualifying cycles ending this way raise a separate `thermal_warning` without locking the pump. Another outcome on a qualifying cycle or a reboot clears the streak. Proposal and actual stop totals use the existing periodic counter storage.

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
