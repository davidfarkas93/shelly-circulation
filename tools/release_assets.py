"""Sign two verified generic images. Never accept a migration artifact as input."""
import hashlib
import json
import re
from pathlib import Path
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

ALGORITHM = ec.ECDSA(hashes.SHA256())
KINDS = ('ota', 'first-flash')


def version(text):
    if not re.fullmatch(r'(?:0|[1-9][0-9]{0,4})(?:\.(?:0|[1-9][0-9]{0,4})){2}', text):
        raise ValueError('Expected a stable version')
    parts = tuple(map(int, text.split('.')))
    if max(parts) > 65535:
        raise ValueError('Version out of range')
    return parts


def der(key):
    if not isinstance(key, ec.EllipticCurvePublicKey) or not isinstance(key.curve, ec.SECP256R1):
        raise ValueError('Expected P-256')
    return key.public_bytes(serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo)


def message(proof, kind):
    version(proof['version'])
    if (kind not in KINDS or proof['kind'] != kind or type(proof['bytes']) != int
            or not re.fullmatch('[0-9a-f]{64}', proof['sha256'])):
        raise ValueError('Invalid proof')
    return 'shelly-circulation:esp32c6:8mb:{kind}:{version}:{bytes}:{sha256}'.format(**proof).encode()


def verify(key, proof, kind, data):
    der(key)
    if len(data) != proof['bytes'] or hashlib.sha256(data).hexdigest() != proof['sha256']:
        raise ValueError('Wrong image')
    key.verify(bytes.fromhex(proof['signature']), message(proof, kind), ALGORITHM)


def sign(directory, key, tag):
    report_path = directory / 'firmware-report.json'
    report = json.loads(report_path.read_text())
    public = der(key.public_key())
    if (report['build'] != 'generic' or tag != 'v' + report['version']
            or report['public_key_sha256'] != hashlib.sha256(public).hexdigest()):
        raise ValueError('Release identity mismatch')
    images = [directory / f'firmware-{kind}.bin' for kind in KINDS]
    if set(directory.iterdir()) != {report_path, *images} or any(p.is_symlink() for p in directory.iterdir()):
        raise ValueError('Unexpected release inputs')
    sums = []
    for kind, path in zip(KINDS, images):
        data = path.read_bytes()
        if public not in data or b'PRIVATE-MIGRATION-ONLY' in data:
            raise ValueError('Missing verification key or private image')
        proof = dict(report['artifacts'][path.name], kind=kind, version=report['version'])
        proof['signature'] = key.sign(message(proof, kind), ALGORITHM).hex()
        verify(key.public_key(), proof, kind, data)
        path.with_suffix('.json').write_text(json.dumps(proof, indent=2) + '\n')
    for path in sorted(directory.iterdir()):
        sums.append(hashlib.sha256(path.read_bytes()).hexdigest() + '  ' + path.name)
    (directory / 'SHA256SUMS').write_text('\n'.join(sums) + '\n')


if __name__ == '__main__':
    import sys
    private = serialization.load_pem_private_key(sys.stdin.buffer.read(), password=None)
    sign(Path(sys.argv[1]), private, sys.argv[2])
