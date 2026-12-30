"""Check the actual first-install/OTA images and emit an artifact manifest."""
import hashlib
import json
import struct
import sys
import re
from pathlib import Path

root = Path(__file__).resolve().parent
dist = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "dist-v1-release"
ota = (dist / "firmware-ota.bin").read_bytes()
factory = (dist / "firmware-first-flash.bin").read_bytes()
bootloader = (dist / "shelly_bootstrap.ino.bootloader.bin").read_bytes()
partitions = (dist / "shelly_bootstrap.ino.partitions.bin").read_bytes()


def check_image(image):
    assert image[0] == 0xE9, "Missing ESP image header"
    assert image[2] == 2, "Expected DIO flash mode"
    assert image[3] >> 4 == 3, "Expected 8 MB flash"
    assert struct.unpack_from("<H", image, 12)[0] == 13, "Expected ESP32-C6 chip ID"


check_image(ota)
check_image(bootloader)
assert struct.unpack_from("<I", ota, 32)[0] == 0xABCD5432, "Missing app descriptor"
assert len(factory) == 0x800000, "First-install image must cover the 8 MB flash"
assert factory[: len(bootloader)] == bootloader
assert factory[0x8000 : 0x8000 + len(partitions)] == partitions
assert factory[0x10000 : 0x10000 + len(ota)] == ota
entries = []
for offset in range(0, len(partitions), 32):
    magic, = struct.unpack_from("<H", partitions, offset)
    if magic != 0x50AA:
        break
    _, kind, subtype, address, size, label, flags = struct.unpack_from("<HBBII16sI", partitions, offset)
    entries.append(dict(type=kind, subtype=subtype, offset=address, size=size,
                        label=label.split(b"\0")[0].decode()))
apps = [entry for entry in entries if entry["type"] == 0]
assert [(entry["subtype"], entry["offset"], entry["size"]) for entry in apps] == [
    (0x10, 0x10000, 0x330000), (0x11, 0x340000, 0x330000)
], "Expected two equal OTA application slots"
assert all(len(ota) <= entry["size"] for entry in apps)
assert any(entry["type"] == 1 and entry["subtype"] == 0 for entry in entries), "Missing OTA metadata"
assert any(p["label"] == "nvs" and p["offset"] == 0x9000 and p["size"] == 0x5000 for p in entries)
assert factory[0x9000:0xe000] == bytes([255]) * 0x5000, "Factory NVS must be blank"
ordered = sorted(entries, key=lambda entry: entry["offset"])
assert all(a["offset"] + a["size"] <= b["offset"] for a, b in zip(ordered, ordered[1:])), "Overlapping partitions"
assert ordered[-1]["offset"] + ordered[-1]["size"] <= len(factory)

version = re.search(r'constexpr char VERSION\[\] = "([^"]+)"', (root / "firmware/shelly_bootstrap/shelly_bootstrap.ino").read_text()).group(1)
manifest = {"target": "Shelly 1 Gen4 / ESP32-C6 / 8 MB", "arduino_esp32_core": "3.3.11",
            "version": version, "partitions": entries, "artifacts": {}}
for name in ("firmware-first-flash.bin", "firmware-ota.bin"):
    data = (dist / name).read_bytes()
    manifest["artifacts"][name] = {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
(dist / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
print("PASS: ESP32-C6 headers, 8 MB/DIO settings, app descriptor, merged offsets, two OTA slots, sizes and partition boundaries.")
print(f"Artifact SHA-256 hashes saved to {dist}/manifest.json.")
