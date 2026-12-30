# Shelly Circulation

- Edit firmware in `firmware/shelly_bootstrap/`. Keep controller logic testable on the host. The fixture in `tests/fixtures/energy-v1.hex` is a synthetic record from the earlier storage codec. Preserve it when changing serialization.
- Run `sh test.sh` with Clang, sanitizer runtimes, Python 3 and Node.js. The script skips UI tests if Node is missing.
- Run `python3 tools/check_build.py` with Arduino CLI 1.5.1 and ESP32 core 3.3.11 for an isolated ESP32-C6 compile. Keep the 8 MB partition and image checks in place.
- Keep credentials, deployment tools, private device identifiers, live captures, backups and generated images out of Git and CI artifacts. Never flash or contact a live controller as part of testing.

## Editor tasks

Open Zed’s task picker and run `Verify` for the standard check. The command source is [.zed/tasks.json](.zed/tasks.json). Agents should inspect the selected task and run its command from this directory. Keep command changes in that file. Do not start deployment or hardware tasks as part of verification.

Other tasks include `Compile firmware`.

See the [architecture and verification decision](WORKFLOW.md). Use the Workflow tasks in [.zed/tasks.json](.zed/tasks.json) to review context and changes.

## Release checks

Read [RELEASES.md](RELEASES.md). Use the Verify release signatures and Rehearse private migration tasks with synthetic inputs only. Require the direct updater simulation in the release check. Do not send live MQTT messages or contact a controller. Never read a real credential file for testing. Keep signing keys outside the build. Only the separately authorized protected release workflow may attach generic images to a draft. Keep CI artifacts report-only. Check automation, publication, provisioning and operation separately.
