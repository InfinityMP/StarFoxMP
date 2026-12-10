"""The mod core's fake seat server (npln/mod-core/tests/fake_seat.py) with the lobbyCa a real server's status has.

usage: python -I seat_with_ca.py <fake_seat.py> <port file>
"""
import base64
import importlib.util
import sys

DER = bytes([0x30, 0x82, 0x01, 0x0B, 0xCA, 0xFE, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06])   # test_plugin.c kServerDer
PEM = "-----BEGIN CERTIFICATE-----\n" + base64.b64encode(DER).decode() + "\n-----END CERTIFICATE-----\n"

spec = importlib.util.spec_from_file_location("fake_seat", sys.argv[1])
fake = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fake)
send = fake.Handler.send


def send_with_ca(self, status, body=None, headers=None):
    if isinstance(body, dict) and "lobbyEndpoint" in body:
        body = dict(body, lobbyCa=PEM)
    send(self, status, body, headers)


fake.Handler.send = send_with_ca
sys.argv[1:] = sys.argv[2:]
fake.main()
