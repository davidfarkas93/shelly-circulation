"""Verify the two download pairs offline against an independently pinned key and tag."""
import argparse
import json
from pathlib import Path
from cryptography.hazmat.primitives import serialization
from release_assets import KINDS, verify


def verify_release(key, directory, tag):
    for kind in KINDS:
        image = directory / f'firmware-{kind}.bin'
        proof = json.loads(image.with_suffix('.json').read_text())
        if 'v' + proof['version'] != tag:
            raise ValueError('Unexpected version')
        verify(key, proof, kind, image.read_bytes())


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('public_key', type=Path)
    parser.add_argument('directory', type=Path)
    parser.add_argument('tag')
    args = parser.parse_args()
    verify_release(serialization.load_pem_public_key(args.public_key.read_bytes()), args.directory, args.tag)
    print('Both release signatures and image digests verified.')
