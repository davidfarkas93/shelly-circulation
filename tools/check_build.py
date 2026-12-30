"""Build only in isolation. No upload command or production signing key in this process."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric import ec
from provision import private_dir, record
from release_assets import der, sign

root = Path(__file__).resolve().parents[1]
sketch = Path("firmware/shelly_bootstrap")
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--public-key', type=Path)
parser.add_argument('--output', type=Path)
parser.add_argument('--migration', type=Path)
args = parser.parse_args()
if bool(args.public_key) != bool(args.output) or (args.migration and not args.output):
    parser.error('Persistent output requires --public-key and --output together')
if args.public_key:
    public = der(serialization.load_pem_public_key(args.public_key.read_bytes()))
else:
    disposable = ec.generate_private_key(ec.SECP256R1())
    public = der(disposable.public_key())
seed = 'nullptr'
if args.migration:
    if os.environ.get('CI') or args.migration.stat().st_mode & 0o077:
        parser.error('Private migration requires a mode 600 input outside CI')
    private_dir(args.output)
    value = record(json.loads(args.migration.read_text()))
    # Encode bytes explicitly so quotes and backslashes cannot change the header.
    seed = '"PRIVATE-MIGRATION-ONLY' + ''.join('\\x%02x' % b for b in value.encode()) + '" + 22'
with TemporaryDirectory(prefix="shelly-check-") as directory:
    work = Path(directory)
    (work / sketch).mkdir(parents=True)
    for source in (root / sketch).iterdir():
        if source.name in {"secrets.h", "secrets.example.h", "ReleaseKey.h", "stock_fingerprint.h"} or source.suffix not in {".h", ".cpp", ".ino"}:
            continue
        if source.is_symlink() or not source.is_file():
            raise SystemExit(f"Unexpected source: {source.name}")
        shutil.copyfile(source, work / sketch / source.name)
    for filename in ("build.sh", "verify_artifacts.py"):
        shutil.copyfile(root / filename, work / filename)
    (work / sketch / "ReleaseKey.h").write_text(
        '#pragma once\nconstexpr unsigned char releaseKey[] = {' +
        ','.join(map(str, public)) + '};\nconstexpr const char* migrationSeed = ' + seed + ';\n')
    wrapper = work / "compile-only"
    wrapper.write_text('#!/bin/sh\nset -eu\n[ "$1" = compile ] || exit 1\nshift\n'
                       'exec "$CHECK_CLI" compile --jobs 1 "$@"\n')
    wrapper.chmod(0o700)
    cli = os.environ.get("ARDUINO_CLI") or shutil.which("arduino-cli")
    if not cli:
        cli = "/Applications/Arduino IDE.app/Contents/Resources/app/lib/backend/resources/arduino-cli"
    if not Path(cli).is_file():
        raise SystemExit("Install arduino-cli or set ARDUINO_CLI to its absolute path.")
    dist = work / 'dist-check'
    env = dict(os.environ, CHECK_CLI=str(Path(cli).resolve()), ARDUINO_CLI=str(wrapper),
               OUTPUT_DIR=str(dist), TMPDIR=str(work), PYTHONOPTIMIZE='')
    if args.migration:
        env['ARDUINO_BUILD_CACHE_PATH'] = str(work / 'cache')
    subprocess.run(["sh", "build.sh"], cwd=work, env=env, check=True,
                   stdout=subprocess.DEVNULL if args.migration else None,
                   stderr=subprocess.DEVNULL if args.migration else None)
    report = json.loads((dist / 'manifest.json').read_text())
    if report['version'] != (root / 'version.txt').read_text().strip():
        raise ValueError('Version mismatch')
    image = (dist / 'firmware-ota.bin').read_bytes()
    if public not in image or (b'PRIVATE-MIGRATION-ONLY' in image) != bool(args.migration):
        raise ValueError('Wrong image identity')
    if args.migration:
        if value.encode() not in image:
            raise ValueError('Missing migration seed')
        shutil.copyfile(dist / 'firmware-ota.bin', args.output / 'private-migration.bin')
        print('Private migration image only. Never publish.')
    else:
        bundle = args.output or work / 'bundle'
        bundle.mkdir(mode=0o700)
        report.update(build='generic', public_key_sha256=hashlib.sha256(public).hexdigest())
        (bundle / 'firmware-report.json').write_text(json.dumps(report, indent=2) + '\n')
        for filename in ('firmware-ota.bin', 'firmware-first-flash.bin'):
            shutil.copyfile(dist / filename, bundle / filename)
        if not args.output:
            sign(bundle, disposable, 'v' + report['version'])
            (root / 'build-tests').mkdir(exist_ok=True)
            shutil.copyfile(bundle / 'firmware-report.json', root / 'build-tests/firmware-report.json')
            print('Signed and verified disposable images. Discarding test bundle.')
