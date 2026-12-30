"""Disposable private build rehearsal. No live credentials or device I/O."""
import json
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile
from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric import ec
from release_assets import sign

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    output = root / 'private'
    key = ec.generate_private_key(ec.SECP256R1())
    public = root / 'public.pem'
    public.write_bytes(key.public_key().public_bytes(
        serialization.Encoding.PEM, serialization.PublicFormat.SubjectPublicKeyInfo))
    fake = root / 'input.json'
    fake.touch(mode=0o600)
    fake.write_text(json.dumps({'admin': secrets.token_hex(24), 'ap': secrets.token_hex(20)}))
    subprocess.run([sys.executable, str(Path(__file__).with_name('check_build.py')),
                    '--public-key', str(public), '--migration', str(fake), '--output', str(output)],
                   check=True)
    if list(output.iterdir()) != [output / 'private-migration.bin']:
        raise ValueError('Unexpected migration outputs')
    try:
        sign(output, key, 'v1.7.1')
    except FileNotFoundError:
        print('Private build isolated. No signable bundle. Discarding synthetic credentials and image.')
    else:
        raise ValueError('Migration output was accepted for release')
