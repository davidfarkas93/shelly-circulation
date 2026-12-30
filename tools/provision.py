"""Generate owner-only NVS for a NEW device. Never apply this to an existing controller."""
import csv
import json
import os
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile


def record(credentials):
    first, second = credentials['admin'], credentials['ap']
    if (not 16 <= len(first) <= 128 or not 8 <= len(second) <= 63 or first == second or
            not all(32 <= ord(ch) <= 126 for ch in first + second) or
            'CHANGE-ME' in first + second):
        raise ValueError('Invalid or non-distinct admin and setup passwords')
    return f'v1|{len(first):03}|{first}{second}'


def private_dir(dest):
    if os.environ.get('CI') or any((p / '.git').exists() for p in dest.resolve().parents):
        raise ValueError('Use a new private directory outside Git and CI')
    os.umask(0o077)
    dest.mkdir(mode=0o700)


def generate(dest):
    private_dir(dest)
    credentials = {field: secrets.token_hex(24) for field in ('admin', 'ap')}
    (dest / 'credentials.json').write_text(json.dumps(credentials) + '\n')
    with tempfile.TemporaryDirectory(dir=dest) as tmp:
        source = Path(tmp) / 'input.csv'
        with source.open('w', newline='') as handle:
            csv.writer(handle).writerows([
                ['key', 'type', 'encoding', 'value'], ['circ-auth', 'namespace', '', ''],
                ['credentials', 'data', 'string', record(credentials)]])
        subprocess.run([sys.executable, '-m', 'esp_idf_nvs_partition_gen', 'generate',
                        str(source), str(dest.resolve() / 'nvs.bin'), '0x5000'],
                       cwd=tmp, check=True, stdout=subprocess.DEVNULL)
    image = (dest / 'nvs.bin').read_bytes()
    if len(image) != 0x5000 or record(credentials).encode() not in image:
        raise ValueError('NVS layout check failed')


if __name__ == '__main__':
    generate(Path(sys.argv[1]))
