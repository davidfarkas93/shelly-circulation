import hashlib
import json
import os
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile
import unittest

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives.asymmetric import ec

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from provision import record
from verify_release import verify_release
from release_assets import ALGORITHM, der, message, sign, verify


class Release(unittest.TestCase):
    def setUp(self):
        self.key = ec.generate_private_key(ec.SECP256R1())
        self.public = self.key.public_key()
        self.data = bytes(2048)
        self.proof = dict(kind='ota', version='1.8.0', bytes=len(self.data),
                          sha256=hashlib.sha256(self.data).hexdigest())
        self.proof['signature'] = self.key.sign(message(self.proof, 'ota'), ALGORITHM).hex()

    def test_signed_metadata(self):
        verify(self.public, self.proof, 'ota', self.data)
        for change in (dict(kind='first-flash'), dict(version='1.8.1'),
                       dict(bytes=2000), dict(signature='00')):
            with self.assertRaises((InvalidSignature, ValueError)):
                verify(self.public, dict(self.proof, **change), 'ota', self.data)
        with self.assertRaises(ValueError):
            verify(self.public, self.proof, 'ota', self.data[1:])
        with self.assertRaises(InvalidSignature):
            verify(ec.generate_private_key(ec.SECP256R1()).public_key(), self.proof, 'ota', self.data)

    def test_bundle(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            public = der(self.public)
            report = dict(build='generic', version='1.8.0', public_key_sha256=hashlib.sha256(public).hexdigest(),
                          artifacts={})
            for kind in ('ota', 'first-flash'):
                path = directory / ('firmware-' + kind + '.bin')
                data = self.data + public + kind.encode()
                path.write_bytes(data)
                report['artifacts'][path.name] = dict(bytes=len(data), sha256=hashlib.sha256(data).hexdigest())
            (directory / 'firmware-report.json').write_text(json.dumps(report))
            with self.assertRaises(ValueError):
                sign(directory, self.key, 'v1.8.1')
            private = directory / 'private-migration.bin'
            private.touch()
            with self.assertRaises(ValueError):
                sign(directory, self.key, 'v1.8.0')
            private.unlink()
            ota = directory / 'firmware-ota.bin'
            original = ota.read_bytes()
            ota.write_bytes(original + b'PRIVATE-MIGRATION-ONLY')
            with self.assertRaises(ValueError):
                sign(directory, self.key, 'v1.8.0')
            ota.write_bytes(original)
            sign(directory, self.key, 'v1.8.0')
            self.assertEqual(len((directory / 'SHA256SUMS').read_text().splitlines()), 5)
            self.assertEqual(len(list(directory.iterdir())), 6)
            verify_release(self.public, directory, 'v1.8.0')
            with self.assertRaises(ValueError):
                verify_release(self.public, directory, 'v1.8.1')

    def test_nvs(self):
        with self.assertRaises(ValueError):
            record(dict(admin='a' * 24, ap='a' * 24))
        with self.assertRaises(ValueError):
            record(dict(admin='a' * 24, ap='short'))
        self.assertTrue(record(dict(admin='a' * 16, ap='b' * 8)).startswith('v1|016|'))

    @unittest.skipUnless(os.environ.get('MBEDTLS_PREFIX'), 'Run the Mbed TLS task for device signature verification')
    def test_device_verifier(self):
        prefix = Path(os.environ['MBEDTLS_PREFIX'])
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder / 'ReleaseKey.h').write_text('constexpr unsigned char releaseKey[] = {' +
                                                  ','.join(map(str, der(self.public))) + '};\n')
            exe = folder / 'device'
            libs = next((p.parent for p in (prefix / 'lib').glob('*/libcjson.so')), prefix / 'lib')
            compiler = ['clang++', '-std=c++17', '-DHOST_SIGNATURE_TEST', '-I', folder,
                            '-I', ROOT / 'firmware/shelly_bootstrap', '-I', prefix / 'include',
                            '-I', prefix / 'include/cjson',
                            '-L', libs, '-L', prefix / 'lib',
                            '-Wl,-rpath,' + str(libs),
                            '-o', exe]
            subprocess.run(compiler + [ROOT / 'tests/release_tests.cpp', '-lmbedcrypto', '-lcjson'], check=True)
            data = record(dict(admin=secrets.token_hex(16), ap=secrets.token_hex(12)))
            proof = ':'.join(self.proof[k] for k in ('version', 'sha256', 'signature'))
            subprocess.run([exe], check=True, text=True, input=data + '\n' + json.dumps(self.proof) + '\n' + proof + '\n')

            # Copy the exact updater into an isolated include directory so only
            # the platform interfaces are substituted by the offline simulator.
            source = ROOT / 'firmware/shelly_bootstrap/DirectUpdate.cpp'
            (folder / source.name).write_bytes(source.read_bytes())
            for header in ['EnergyService', 'esp_app_format', 'esp_crt_bundle', 'esp_http_client',
                           'esp_ota_ops', 'esp_random', 'esp_heap_caps']:
                (folder / (header + '.h')).touch()
            image = bytearray(2048)
            image[0], image[12] = 0xe9, 13
            image[32:36] = bytes.fromhex('3254cdab')
            offer = dict(self.proof, sha256=hashlib.sha256(image).hexdigest())
            offer['signature'] = self.key.sign(message(offer, 'ota'), ALGORITHM).hex()
            subprocess.run(compiler + [ROOT / 'tests/direct_sim.cpp', '-lmbedcrypto', '-lcjson'], check=True)
            subprocess.run([exe], input=json.dumps(offer).encode() + b'\n' + image, check=True)


if __name__ == '__main__':
    unittest.main()
