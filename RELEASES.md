# Releases and recovery

## Day to day

1. On a feature branch, run **Verify** and **Compile firmware** in Zed. Review the diff, the hardware target and the output report. A compile check creates no installable release.
2. Open a draft PR. Review the three CI jobs. Use a Conventional Commit squash title. A fix normally requests a patch, a feature a minor release, and a breaking change a major release. An ordinary merge never authorizes a controller update.
3. When enabled, release-please proposes a version and changelog after successful push CI on main. Inspect the release PR, including the version in the sketch, version.txt and manifest. Review the version against every deployed device. The initial stable baseline is 1.7.1. Treat older suffixed builds as legacy. Never publish two different images under one version.
4. After the release PR merges, review the protected packaging job and its exact tested revision. It tags the release and prepares a **draft**. Verify the six assets and the pinned public key before manually publishing on GitHub. Keep an incomplete draft private. If signing fails, inspect the tag and draft before retrying. Never replace published bytes.
5. Check a new release on a spare controller before scheduling a production update. Confirm the pump is idle and the installation can tolerate downtime. Test recovery independently. This software has no verified automatic rollback after a bad boot.

## Owner-approved manual releases

Use this route when automatic release PRs are disabled. Prepare version.txt, the release manifest, sketch version and CHANGELOG.md in a reviewed PR. Merge after CI passes. Wait for all three push checks on main. In Actions, run **Firmware release** on main. The gate checks the exact commit and rejects an existing version before requesting approval.

Review the resolved source, workflow and build dependencies in the run before approving **firmware-release**. Restrict the environment to the main branch and require owner review. Configure its signing key and public variable as below. Keep the private key in a separate recovery vault too. Never upload the key to a PR or repository secret. Manual dispatch does not require the automatic release flag or a PR token.

Download all six assets from the draft. Check SHA256SUMS, both signatures against the independently pinned public key, the hardware report and the target commit. Check for private data. Only then publish the reviewed draft and confirm the tag and public downloads. If a job fails after draft creation, inspect the existing draft before taking further action. Publication never starts an installation.

## Enable release automation separately

- Protect main, release tags and review of workflows and signing code. Create a protected environment named **firmware-release** restricted to main with required reviewers. Review every source and dependency used on the signing runner. Build and signing are separate steps on one runner, not an isolated signing service.
- Choose one long-lived P-256 signing key. Keep a recoverable offline copy. Set the environment secret **FIRMWARE_SIGNING_KEY** to its unencrypted private PEM and variable **FIRMWARE_PUBLIC_KEY** to the corresponding public PEM. Independently pin that public key on provisioning machines. A missing or mismatched key blocks packaging. Plan key rotation before loss. An existing controller trusts the key compiled into its running image.
- Grant release-please permission to make PRs and draft releases. Use a narrowly scoped **RELEASE_PR_TOKEN** from an approved automation identity when generated PRs must trigger CI. The built-in GitHub token can suppress follow-up workflow runs. Require the three CI jobs and verify that the release PR actually ran them.
- Only after review, set the repository variable **ENABLE_FIRMWARE_RELEASES** to true. Leaving it unset disables the release workflow. The verification CI uses a throwaway key and uploads only a report.

## What to verify

The draft contains firmware-ota.bin and firmware-ota.json, firmware-first-flash.bin and firmware-first-flash.json, firmware-report.json and SHA256SUMS. Check the sums for transfer errors. Verify each signature using the independently pinned public key before first use. With the files in an external directory and the repository as the current directory, run the following check.

~~~sh
python3 tools/verify_release.py /secure/public.pem /path/to/downloads v1.9.0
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

## Validate observation before enabling thermal stops

1. After an authorized upgrade, confirm version 1.9.0, saved sensor assignments and comfort settings. Confirm **Csak megfigyelés** and `thermal_control=false`. A 600-second automatic comfort cycle is required for proposals. Shorter configurations stay unchanged.
2. Compare the first proposed time with the actual stop reason and duration in Home Assistant. Look especially for proposals followed by full comfort, missing tank data or an unexpected trend. Observation still allows genuine timeout latches. Investigate faults separately.
3. Check comfort at the taps at the proposed times. The 35 °C return floor remains unvalidated. Home Assistant samples can miss changes between updates. Keep observation enabled until the results support activation and the owner approves it. Return to **Csak megfigyelés** if comfort declines or repeated thermal warnings need investigation.

## New devices only

Install esp-idf-nvs-partition-gen 0.4.0 in a private Python environment. Run **python3 tools/provision.py /secure/new-directory** outside CI to create an owner-only credentials.json and a plaintext 0x5000-byte nvs.bin. Save both passwords privately. The verified 8 MB first-flash image has blank NVS. The separate NVS image belongs at offset 0x9000 on this exact layout, after the merged image and before first boot. Follow a separately authorized hardware provisioning procedure. Never use these files for normal updates.

## Native Home Assistant updates

The controller publishes a standard [MQTT Update entity](https://www.home-assistant.io/integrations/update.mqtt/) under the existing Home Assistant device. MQTT carries discovery, status and a small install request. The controller retrieves the signed manifest and firmware itself. Home Assistant needs no dashboard credentials, pairing key or inbound HTTPS route to the controller.

### Before enabling installation

1. Use a valid clock, DNS and outbound HTTPS access to github.com and release-assets.githubusercontent.com on the controller. Allow the configured time sources. The broker needs a DNS hostname matching a current certificate chain trusted by the ESP certificate bundle.
2. Use dedicated broker accounts. Require TLS for both the controller and Home Assistant. Restrict publish access to the install topic to the trusted Home Assistant principal. Require the device identity for writes to discovery, state and availability. Review wildcard permissions and block untrusted plaintext writers. The controller can verify its own TLS connection only. A second unencrypted broker listener can still accept commands from other principals unless the broker enforces access control.
3. Preserve existing sensor and control topic access. The discovery topic is **homeassistant/update/ID/firmware/config**. State, availability and install topics are **circulation/update/ID/state**, **circulation/update/ID/availability** and **circulation/update/ID/install**. ID is the same identifier as existing telemetry. Scope the broker permissions to the actual topics. The existing circulation/state and circulation/availability topics still assume a single controller in their namespace.
4. After the separately authorized migration, configure the broker in the controller's authenticated energy and MQTT settings from a trusted management network. Select TLS, set the certificate hostname and port (typically 8883), and supply the dedicated login. Keep **Csak értesítés** selected until permissions and a spare-device recovery test are complete. Changing the port alone does not turn on TLS.
5. On a normal signed build, choose **Telepítés engedélyezése TLS-en** to opt in. For unattended environments, verify that no Home Assistant automation calls the install action without your approval. Turn installation off before reverting to a plaintext broker. Keep administrative HTTP access isolated.

### What happens after discovery

- Once MQTT and the clock are ready, the controller checks the signed JSON metadata every six hours. The HTTPS client uses the certificate bundle, bounded redirects and explicit timeouts. Only the approved repository and GitHub release asset host are allowed. A failed check marks the entity unavailable and retries after ten minutes.
- A signed newer version enables the Install action only when the local opt-in and authenticated TLS requirements are met. The migration image supports manual transition only. The request names the advertised version and a one-use random value. This value prevents replay and is visible in discovery. It does not replace broker permissions.
- Click Install while the pump is idle. No firmware bytes travel over MQTT. The controller ignores stale, retained, fragmented and duplicate commands and invalidates outstanding requests on reconnect. A busy controller declines the attempt and never queues it for later. Retry manually once idle.
- The control task reserves maintenance under its lock, checks for active cycles and faults and confirms the relay is OFF. The web server pauses during a direct installation. The controller fetches the exact versioned OTA asset, checks the length and ESP32-C6 application header, hashes the stream and validates the inactive slot before selecting it for boot. A successful update restarts the controller. Confirm the new version and normal operation after startup.
- A failed transfer releases maintenance and keeps the previous boot selection. Uploads are never retried automatically. If GitHub access or the MQTT connection is unavailable, the signed dashboard upload remains available. The HTTP dashboard is separate from outbound HTTPS.
- The build checks do not prove available TLS heap under real load, physical relay behavior, broker policy, DNS, access through a firewall or recovery after a power loss. Verify these on a spare device before production use.

## Offline evidence

Use **Verify** for host and UI tests. On Debian install libmbedtls-dev and libcjson-dev for the verifier and simulated device. Both libraries can also be unpacked in build-tests/mbed/usr with their matching runtime libraries. The simulation runs the production updater with synthetic HTTP, MQTT, scheduler and flash interfaces. It covers discovery, redirects, stale commands, relay interlocks, a corrupt transfer, reboot and version reporting. Use **Verify release signatures** to require that check explicitly. **Compile firmware** signs disposable artifacts, verifies them and discards them. **Rehearse private migration** uses synthetic passwords only. Keep real migration inputs outside Git, Actions and issue reports. No test establishes physical safety or confirms a real installation.
