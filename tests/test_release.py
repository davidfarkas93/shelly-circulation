import hashlib
import json
import os
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch, Mock

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives.asymmetric import ec

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import ha_update as ha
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
        self.identity = 'shelly_circulation_' + secrets.token_hex(6)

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

    def test_ha(self):
        config, state = ha.discover(self.identity, '1.7.1', self.proof)
        self.assertEqual(state['latest_version'], '1.8.0')
        self.assertNotIn('command_topic', config)
        config, state = ha.discover(self.identity, '1.9.0', self.proof, 'request')
        self.assertEqual(state['latest_version'], '1.9.0')
        self.assertNotIn('command_topic', config)
        config, _ = ha.discover(self.identity, '1.7.1', self.proof, 'request')
        self.assertFalse(config['retain'])
        event = SimpleNamespace(dup=False, retain=False, payload=b'request')
        self.assertTrue(ha.accepted(event, 'request', 0, 10))
        self.assertFalse(ha.accepted(event, None, 0, 10))
        self.assertFalse(ha.accepted(event, 'request', 0, 36))
        event.retain = True
        self.assertFalse(ha.accepted(event, 'request', 0, 10))
        with patch.object(ha, 'fetch', side_effect=[json.dumps(self.proof), self.data]):
            self.assertEqual(ha.latest(self.public), (self.proof, self.data))

    @patch.object(ha.requests, 'Session')
    def test_ha_interlocks(self, session):
        settings = dict(origin='https://controller.invalid', admin=secrets.token_hex(18), identity=self.identity)
        def run():
            ha.install(settings, '1.7.1', self.proof, self.data, self.public)
        with self.assertRaises(ValueError):
            run()
        settings.update(allow_install=True, origin='http://controller.invalid')
        with self.assertRaises(ValueError):
            run()
        session.assert_not_called()
        settings.update(origin='https://controller.invalid')
        status = dict(controller_id=self.identity, firmware_version='1.7.1', migration_build=False,
                      pump_running=False, diagnostic_running=False, hygiene_running=False, fault_code='NONE')
        client = session.return_value.__enter__.return_value
        response = Mock(status_code=200, text="const token='" + secrets.token_hex(16) + "'")
        client.request.return_value = response
        for change in (dict(controller_id='other'), dict(pump_running=True), dict(migration_build=True)):
            response.json.return_value = dict(status, **change)
            with self.assertRaises(ValueError):
                run()
        self.assertTrue(all(call.args[0] == 'GET' for call in client.request.call_args_list))
        response.json.return_value = status
        run()
        self.assertEqual(client.request.call_args.args, ('POST', settings['origin'] + '/update'))
        self.assertFalse(client.request.call_args.kwargs['allow_redirects'])

    @unittest.skipUnless(os.environ.get('MBEDTLS_PREFIX'), 'Run the Mbed TLS task for device signature verification')
    def test_device_verifier(self):
        prefix = Path(os.environ['MBEDTLS_PREFIX'])
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder / 'ReleaseKey.h').write_text('constexpr unsigned char releaseKey[] = {' +
                                                  ','.join(map(str, der(self.public))) + '};\n')
            exe = folder / 'device'
            subprocess.run(['clang++', '-std=c++17', '-DHOST_SIGNATURE_TEST', '-I', folder,
                            '-I', ROOT / 'firmware/shelly_bootstrap', '-I', prefix / 'include',
                            ROOT / 'tests/release_tests.cpp', '-L', prefix / 'lib', '-lmbedcrypto',
                            '-o', exe], check=True)
            data = record(dict(admin=secrets.token_hex(16), ap=secrets.token_hex(12)))
            proof = ':'.join(self.proof[k] for k in ('version', 'sha256', 'signature'))
            subprocess.run([exe], check=True, text=True, input=data + '\n' + proof + '\n')


if __name__ == '__main__':
    unittest.main()
