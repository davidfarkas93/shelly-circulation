# Changelog

## 1.9.0

- Restore the configured comfort target independently of tank temperature.
- Observe possible thermal stops from minute eight of ten-minute automatic comfort cycles. Early stopping requires explicit activation.
- Show proposals, return trend, target, separate stop counts and a repeated thermal warning in Home Assistant and the dashboard.

Read [Releases and recovery](RELEASES.md) for the legacy migration and observation checks before activation.

## 1.8.0

- Adapt the return temperature target to a fresh tank reading. Keep the configured ceiling, fallback for missing readings and the cold-tank block.
- Store the dashboard and setup credentials separately from the release image. Verify signed ESP32-C6 updates in the dashboard.
- Show releases through Home Assistant MQTT discovery. An optional install request lets the controller download and verify the image directly from GitHub over HTTPS.

**Existing controllers require a one-time private migration.** Read [Releases and recovery](RELEASES.md) first. Do not install either public image directly on a legacy controller. The first-flash image erases device data. Remote installation stays off until explicitly enabled with authenticated MQTT over TLS and restricted broker permissions.
