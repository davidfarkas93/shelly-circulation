# Releases and recovery

## Day to day

1. On a feature branch, run **Verify** and **Compile firmware** in Zed. Review the diff, the hardware target and the output report. A compile check creates no installable release.
2. Open a draft PR. Review the three CI jobs. Use a Conventional Commit squash title. A fix normally requests a patch, a feature a minor release, and a breaking change a major release. An ordinary merge never authorizes a controller update.
3. When enabled, release-please proposes a version and changelog after successful push CI on main. Inspect the release PR, including the version in the sketch, version.txt and manifest. Review the version against every deployed device. The initial stable baseline is 1.7.1. Treat older suffixed builds as legacy. Never publish two different images under one version.
4. After the release PR merges, review the protected packaging job and its exact tested revision. It tags the release and prepares a **draft**. Verify the six assets and the pinned public key before manually publishing on GitHub. Keep an incomplete draft private. If signing fails, inspect the tag and draft before retrying. Never replace published bytes.
5. Check a new release on a spare controller before scheduling a production update. Confirm the pump is idle and the installation can tolerate downtime. Test recovery independently. This software has no verified automatic rollback after a bad boot.

## Enable release automation separately

- Protect main, release tags and review of workflows and signing code. Create a protected environment named **firmware-release** restricted to main with required reviewers. Review every source and dependency used on the signing runner. Build and signing are separate steps on one runner, not an isolated signing service.
- Choose one long-lived P-256 signing key. Keep a recoverable offline copy. Set the environment secret **FIRMWARE_SIGNING_KEY** to its unencrypted private PEM and variable **FIRMWARE_PUBLIC_KEY** to the corresponding public PEM. Independently pin that public key on provisioning machines and the optional companion. A missing or mismatched key blocks packaging. Plan key rotation before loss. An existing controller trusts the key compiled into its running image.
- Grant release-please permission to make PRs and draft releases. Use a narrowly scoped **RELEASE_PR_TOKEN** from an approved automation identity when generated PRs must trigger CI. The built-in GitHub token can suppress follow-up workflow runs. Require the three CI jobs and verify that the release PR actually ran them.
- Only after review, set the repository variable **ENABLE_FIRMWARE_RELEASES** to true. Leaving it unset disables the release workflow. The verification CI uses a throwaway key and uploads only a report.

## What to verify

The draft contains firmware-ota.bin and firmware-ota.json, firmware-first-flash.bin and firmware-first-flash.json, firmware-report.json and SHA256SUMS. Check the sums for transfer errors. Verify each signature using the independently pinned public key before first use. With the files in an external directory and the repository as the current directory, run the following check.

~~~sh
python3 tools/verify_release.py /secure/public.pem /path/to/downloads v1.8.0
~~~

The verifier covers the image type, hardware target, stable version, size and digest. The separate report and checksum file are informational. The device checks the OTA proof and image independently. This is application-level verification. It does not enable hardware secure boot, encrypted NVS, flash encryption or hardware anti-rollback. Protect physical access and the management network.

## Existing controller

Do not overwrite NVS or use a merged first-flash image on an existing device. First confirm that a private backup, known-good previous version and tested physical recovery path are available. The old updater cannot verify this transition.

- Prepare an owner-only JSON file outside Git with the two current values under **admin** and **ap**. Use distinct printable ASCII strings of 16–128 and 8–63 characters respectively. Keep the workstation, temporary directory and build cache private. Never pass passwords as arguments.
- On the approved version, use the public key pinned above. The following command only builds a private file.

~~~sh
python3 tools/check_build.py --migration /secure/credentials.json --public-key /secure/public.pem --output /secure/new-private-directory
~~~

- The only output is private-migration.bin. It contains credentials. On a separately authorized maintenance visit, use only the legacy authenticated OTA path over a trusted isolated network. Verify the artifact and controller identity out of band first. Never send admin credentials over untrusted HTTP.
- The migration writes a single circ-auth record only when absent, rereads it and checks for an exact match. Existing network, MQTT and control namespaces are left alone. A missing, conflicting or unreadable record prevents controller startup and requires local recovery. Do not retry blindly.
- Confirm the existing login, settings, sensor roles and relay state after restart. Check migration_build in authenticated /api/status. For the next step choose the reviewed generic firmware-ota.bin and matching firmware-ota.json in the dashboard. Only the migration build accepts the same numeric version. After reboot verify migration_build is false, check stored settings and confirm normal operation. Residual private bytes can remain in the inactive slot. Keep device storage private.

## New devices only

Install esp-idf-nvs-partition-gen 0.4.0 in a private Python environment. Run **python3 tools/provision.py /secure/new-directory** outside CI to create an owner-only credentials.json and a plaintext 0x5000-byte nvs.bin. Save both passwords privately. The verified 8 MB first-flash image has blank NVS. The separate NVS image belongs at offset 0x9000 on this exact layout, after the merged image and before first boot. Follow a separately authorized hardware provisioning procedure. Never use these files for normal updates.

## Optional Home Assistant companion

Use a private Python environment with cryptography, requests and paho-mqtt 2.2.0. This program is a standalone MQTT client. It is not loaded by installing firmware. Keep the config file outside Git with mode 600.

- Supply **broker**, **user**, **password** and **identity** (the existing shelly_circulation_ discovery identifier with its twelve lowercase hex digits). Optional **broker_ca** and **port** configure TLS trust and the default 8883 port. Use one controller per isolated circulation/state topic namespace. Do not share that namespace across controllers.
- Permit only the controller to publish telemetry. Restrict discovery and update state writes to the companion, and only let the trusted Home Assistant principal publish non-retained install commands to circulation/update/IDENTITY/install. Use separate least-privilege broker accounts. Disable any automatic installation rules.
- With separate authorization, **python3 tools/ha_update.py /secure/ha-update.json /secure/public.pem** connects to the broker and checks the public release every six hours. The installed version comes from fresh controller telemetry. No command topic is advertised by default.
- Installation additionally requires **allow_install** set to the JSON boolean true, **origin** set to an HTTPS origin without a trailing slash, and **admin** holding the current device admin password. An optional **ca_file** sets a private CA. The controller itself serves HTTP. Provide a trusted TLS gateway with an isolated last hop first. The companion then has full admin access. Never expose the dashboard publicly. If unwilling to grant that access, leave the companion read-only and use manual dashboard updates.
- An install request is bound to the advertised version and a one-use request value. The companion rechecks the signature, controller identity, version, operating state and CSRF token. It rejects stale, retained and duplicate commands. It never retries an upload automatically. A successful response only means the upload was accepted. Confirm the new version through fresh telemetry and inspect controller health after reboot.

## Offline evidence

Use **Verify** for host and UI tests. It includes the device verifier when libmbedtls-dev is installed or unpacked with its static crypto library under build-tests/mbed/usr/lib. Use **Verify release signatures** to require that check explicitly. **Compile firmware** signs disposable artifacts, verifies them and discards them. **Rehearse private migration** uses synthetic passwords only. Keep real migration inputs outside Git, Actions and issue reports. No test establishes physical safety or confirms a real installation.
