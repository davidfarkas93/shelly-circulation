"""Opt-in MQTT Update companion for one controller. Discovery only by default."""
import argparse
import json
from pathlib import Path
import queue
import re
import secrets
import time
from urllib.parse import urlparse

import requests
from cryptography.hazmat.primitives import serialization
from release_assets import der, verify, version

RELEASES = 'https://github.com/davidfarkas93/shelly-circulation/releases'
TELEMETRY = 'circulation/state'


def fetch(path, limit):
    with requests.Session() as session:
        session.trust_env = False
        url = RELEASES + path
        for _ in range(4):
            with session.get(url, timeout=(5, 15), stream=True, allow_redirects=False) as response:
                if response.is_redirect:
                    url = response.headers['Location']
                    dest = urlparse(url)
                    if dest.scheme != 'https' or dest.netloc not in ('github.com', 'release-assets.githubusercontent.com'):
                        raise ValueError('Unexpected redirect')
                    continue
                if response.status_code != 200:
                    raise ValueError('Release unavailable')
                data = bytearray()
                for chunk in response.iter_content(16384):
                    data.extend(chunk)
                    if len(data) > limit:
                        raise ValueError('Oversized asset')
                return bytes(data)
    raise ValueError('Too many redirects')


def latest(public):
    proof = json.loads(fetch('/latest/download/firmware-ota.json', 4096))
    version(proof['version'])
    data = fetch('/download/v' + proof['version'] + '/firmware-ota.bin', 0x330000)
    verify(public, proof, 'ota', data)
    return proof, data


def discover(identity, installed, proof, command=None):
    if not re.fullmatch('shelly_circulation_[0-9a-f]{12}', identity):
        raise ValueError('Expected the MQTT discovery identifier')
    newer = version(proof['version']) > version(installed)
    root = 'circulation/update/' + identity
    config = dict(name='Firmware update', device_class='firmware', unique_id=identity + '_update',
                  device={'identifiers': [identity]}, state_topic=root + '/state',
                  availability_topic=root + '/availability')
    state = dict(installed_version=installed, latest_version=proof['version'] if newer else installed)
    if newer:
        state['release_url'] = RELEASES + '/tag/v' + proof['version']
        if command:
            config.update(command_topic=root + '/install', payload_install=command, retain=False)
    return config, state


def install(settings, installed, proof, data, public):
    verify(public, proof, 'ota', data)
    origin = settings['origin']
    if (settings.get('allow_install') is not True or version(proof['version']) <= version(installed)
            or not re.fullmatch(r'https://[A-Za-z0-9.-]+(?::[0-9]+)?', origin)):
        raise ValueError('Installation disabled or invalid target')
    with requests.Session() as session:
        session.trust_env = False
        session.auth = ('admin', settings['admin'])
        if 'ca_file' in settings and not isinstance(settings['ca_file'], str):
            raise ValueError('Expected a CA file path')
        session.verify = settings.get('ca_file') or True

        def request(method, path, **kwargs):
            result = session.request(method, origin + path, allow_redirects=False,
                                     timeout=(5, 45), **kwargs)
            if result.status_code != 200:
                raise ValueError('Controller rejected request')
            return result

        status = request('GET', '/api/status').json()
        if (status['firmware_version'] != installed or status['migration_build'] is not False
                or status['controller_id'] != settings['identity'] or status['fault_code'] != 'NONE'
                or any(status[name] is not False for name in
                       ('pump_running', 'diagnostic_running', 'hygiene_running'))):
            raise ValueError('Controller unavailable for update')
        page = request('GET', '/').text
        token = re.search(r"const token='([0-9a-f]{32})'", page)
        if not token:
            raise ValueError('No update token')
        headers = {'X-OTA-Token': token[1], 'X-Firmware-Size': str(len(data)),
                   'X-Firmware-Proof': ':'.join(proof[k] for k in ('version', 'sha256', 'signature'))}
        request('POST', '/update', headers=headers,
                files={'firmware': ('firmware-ota.bin', data, 'application/octet-stream')})


def accepted(message, expected, last_seen, now):
    return bool(expected and not message.retain and not message.dup and now - last_seen < 35
                and message.payload == expected.encode())


def serve(settings, public):
    import paho.mqtt.client as mqtt
    identity = settings['identity']
    discover(identity, '0.0.0', {'version': '0.0.0'})
    enabled = settings.get('allow_install') is True
    root = 'circulation/update/' + identity
    discovery = 'homeassistant/update/' + identity + '/firmware/config'
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
    client.username_pw_set(settings['user'], settings['password'])
    client.tls_set(ca_certs=settings.get('broker_ca'))
    client.will_set(root + '/availability', 'offline', qos=1, retain=True)
    inbox = queue.Queue(maxsize=32)

    def connected(client, userdata, flags, reason, properties):
        client.publish(root + '/availability', 'offline', qos=1, retain=True)
        client.subscribe(TELEMETRY)
        if enabled:
            client.subscribe(root + '/install')

    def receive(client, userdata, message):
        if not message.retain and len(message.payload) < 32768:
            try:
                inbox.put_nowait((time.monotonic(), message))
            except queue.Full:
                pass

    client.on_connect = connected
    client.on_message = receive
    client.connect(settings['broker'], settings.get('port', 8883))
    client.loop_start()
    installed = expected = bundle = announced = None
    refresh = last_seen = 0
    while True:
        now = time.monotonic()
        if now >= refresh:
            expected = bundle = None
            try:
                bundle = latest(public)
                refresh = now + 21600
            except Exception:
                print('Release verification unavailable. Retrying in ten minutes.', flush=True)
                refresh = now + 600
        if not bundle or now - last_seen >= 35:
            expected = None
            client.publish(root + '/availability', 'offline', retain=True)
        try:
            received, message = inbox.get(timeout=5)
        except queue.Empty:
            continue
        now = time.monotonic()
        if not bundle or now - received > 15:
            continue
        proof, data = bundle
        if message.topic == TELEMETRY:
            try:
                current = json.loads(message.payload)['firmware_version']
                version(current)
            except (TypeError, KeyError, ValueError):
                continue
            if current != installed:
                expected = None
            installed, last_seen = current, received
            if enabled and not expected and version(installed) < version(proof['version']):
                expected = 'install:' + proof['version'] + ':' + secrets.token_hex(12)
            config, state = discover(identity, installed, proof, expected)
            if config != announced:
                client.publish(discovery, json.dumps(config), qos=1, retain=True)
                announced = config
            client.publish(config['state_topic'], json.dumps(state), qos=1, retain=True)
            client.publish(root + '/availability', 'online', qos=1, retain=True)
        elif message.topic == root + '/install' and accepted(message, expected, last_seen, now):
            expected = None
            client.publish(root + '/availability', 'offline', qos=1, retain=True)
            try:
                install(settings, installed, proof, data, public)
                print('Upload accepted. Awaiting controller telemetry.', flush=True)
            except Exception:
                print('Installation unconfirmed. Inspect the controller before retrying.', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('config', type=Path)
    parser.add_argument('public_key', type=Path)
    args = parser.parse_args()
    if args.config.stat().st_mode & 0o077:
        parser.error('Use a private configuration file (mode 600)')
    key = serialization.load_pem_public_key(args.public_key.read_bytes())
    der(key)
    serve(json.loads(args.config.read_text()), key)
