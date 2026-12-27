"""Compile the current sources with disposable credentials, verify images, then discard them."""
import os
import secrets
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]
sketch = Path("firmware/shelly_bootstrap")
with TemporaryDirectory(prefix="shelly-check-") as directory:
    work = Path(directory)
    (work / sketch).mkdir(parents=True)
    for source in (root / sketch).iterdir():
        if source.name in {"secrets.h", "stock_fingerprint.h"} or source.suffix not in {".h", ".cpp", ".ino"}:
            continue
        if source.is_symlink() or not source.is_file():
            raise SystemExit(f"Unexpected source: {source.name}")
        shutil.copyfile(source, work / sketch / source.name)
    for filename in ("build.sh", "verify_artifacts.py"):
        shutil.copyfile(root / filename, work / filename)
    (work / sketch / "secrets.h").write_text(
        '#pragma once\n'
        f'#define ADMIN_PASSWORD "{secrets.token_hex(24)}"\n'
        f'#define SETUP_AP_PASSWORD "{secrets.token_hex(24)}"\n'
    )
    # Limit compiler memory use on the personal VM. Never call upload.
    wrapper = work / "compile-only"
    wrapper.write_text(
        '#!/bin/sh\nset -eu\n[ "$1" = compile ] || exit 1\nshift\n'
        'exec "$CHECK_CLI" compile --jobs 1 "$@"\n'
    )
    wrapper.chmod(0o700)
    cli = os.environ.get("ARDUINO_CLI") or shutil.which("arduino-cli")
    if not cli:
        cli = "/Applications/Arduino IDE.app/Contents/Resources/app/lib/backend/resources/arduino-cli"
    if not Path(cli).is_file():
        raise SystemExit("Install arduino-cli or set ARDUINO_CLI to its absolute path.")
    env = dict(os.environ, CHECK_CLI=str(Path(cli).resolve()), ARDUINO_CLI=str(wrapper),
               OUTPUT_DIR=str(work / "dist-check"))
    subprocess.run(["sh", "build.sh"], cwd=work, env=env, check=True)
    report = root / "build-tests"
    report.mkdir(exist_ok=True)
    shutil.copyfile(work / "dist-check/manifest.json", report / "firmware-report.json")
print("Compile check complete. Temporary test images discarded.")
