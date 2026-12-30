# Circulation controller

## Architecture

Firmware consumes controller state and energy records. Tests exercise decision logic on the host. The build pipeline creates firmware artifacts and checks their structure separately.

- [firmware](firmware)
- [tests](tests)
- [tools](tools)
- [verify_artifacts.py](verify_artifacts.py)
- [build.sh](build.sh)

## Decision 001 · Verification boundary

Keep logic tests independent of deployment. Replay the synthetic record before modifying persistence. Compile and inspect artifacts separately from any device operation.

## Developer checks

Run **Verify** in [Zed tasks](.zed/tasks.json) from this directory. The catalog is the command source. Review the [project constraints](AGENTS.md) before edits. Review changes and context through the Workflow tasks.

## Decision 002 · Release boundary

The build embeds a public verification key. Private configuration belongs to NVS. Only the one-time migration path can seed credentials. The firmware authenticates an OTA proof before maintenance and hashes the streamed image before activation. The optional MQTT companion consumes signed releases without changing the existing controller telemetry protocol. See [release and recovery checks](RELEASES.md).
