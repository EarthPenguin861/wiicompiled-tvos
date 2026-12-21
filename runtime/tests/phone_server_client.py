#!/usr/bin/env python3
"""Drives runtime/tests/phone_server_tests (plain HTTP) like the phone page does. Usage: phone_server_client.py <harness> [page]"""
import base64, hashlib, json, os, socket, struct, subprocess, sys, tempfile, time

harness = sys.argv[1]
page = tempfile.NamedTemporaryFile('w', suffix='.html', delete=False)
page.write('<!DOCTYPE html><title>t</title>hello page'); page.close()
proc = subprocess.Popen([harness, page.name], stdout=subprocess.PIPE, text=True, bufsize=1)
info = {}
while len(info) < 3:
    k, v = proc.stdout.readline().strip().split(' ', 1)
    info[k] = v
port, token = int(info['PORT']), info['TOKEN']
assert info['URL'].startswith('http://') and info['URL'].endswith(':%d/?t=x' % port), info['URL']

def http(path, method='GET', extra=''):
    s = socket.create_connection(('127.0.0.1', port), timeout=3)
    s.sendall(('%s %s HTTP/1.1\r\nHost: x\r\n%s\r\n' % (method, path, extra)).encode())
    data = b''
    while True:
        d = s.recv(4096)
        if not d: break
        data += d
    s.close()
    head, _, body = data.partition(b'\r\n\r\n')
    return int(head.split()[1]), head.decode().lower(), body

st, head, body = http('/?t=' + token)
assert st == 200 and b'hello page' in body and 'text/html' in head and 'no-store' in head, (st, head)
assert http('/favicon.ico')[0] == 204
assert http('/nope')[0] == 404
assert http('/', 'POST')[0] == 405
assert http('/ws')[0] == 400  # not an upgrade

def mask(payload, opcode=1):
    key = os.urandom(4)
    n = len(payload)
    hdr = bytes([0x80 | opcode]) + (bytes([0x80 | n]) if n < 126 else bytes([0x80 | 126]) + struct.pack('>H', n))
    return hdr + key + bytes(b ^ key[i & 3] for i, b in enumerate(payload))

def read_frame(s):
    def need(n):
        buf = b''
        while len(buf) < n:
            d = s.recv(n - len(buf))
            if not d: raise EOFError
            buf += d
        return buf
    h = need(2)
    n = h[1] & 0x7F
    if n == 126: n = struct.unpack('>H', need(2))[0]
    return h[0] & 15, need(n)

def ws(query, origin=None):
    s = socket.create_connection(('127.0.0.1', port), timeout=3)
    key = base64.b64encode(os.urandom(16)).decode()
    extra = 'Origin: %s\r\n' % origin if origin else ''
    s.sendall(('GET /ws?%s HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: %s\r\n'
               'Sec-WebSocket-Version: 13\r\n%s\r\n' % (query, key, extra)).encode())
    data = b''
    while b'\r\n\r\n' not in data:
        data += s.recv(1)
    head = data.decode()
    if ' 101 ' not in head.split('\r\n')[0]:
        return s, None, head
    acc = base64.b64encode(hashlib.sha1((key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').encode()).digest()).decode()
    assert 'sec-websocket-accept: ' + acc.lower() in head.lower()
    return s, True, head

# Bad token: upgrade works, then an error frame and a close.
s, ok, _ = ws('t=deadbeef')
op, payload = read_frame(s)
assert op == 1 and json.loads(payload)['type'] == 'error', payload
assert read_frame(s)[0] == 8
s.close()
# A foreign Origin is refused.
s, ok, head = ws('t=' + token, origin='http://evil.example')
assert ok is None and ' 400 ' in head
s.close()

# Good pairing; the origin matches the Host header.
s, ok, _ = ws('t=' + token, origin='http://x')
op, payload = read_frame(s)
hello = json.loads(payload)
assert op == 1 and hello['type'] == 'hello' and hello['player'] == 2 and len(hello['session']) == 32, hello
session = hello['session']
def state(buttons, accel):
    return mask(json.dumps({'type': 'state', 'seq': 1, 'buttons': buttons, 'accel': accel, 'gyro': [0, 0, 0]}).encode())
for _ in range(5):
    s.sendall(state(32 | 2, [-4.905, 8.495, 0]))
    time.sleep(0.05)
s.sendall(mask(b'ping-payload', 9))
s.settimeout(3)
got_pong = got_rumble = False
deadline = time.time() + 3
while time.time() < deadline and not (got_pong and got_rumble):
    s.sendall(state(32 | 2, [-4.905, 8.495, 0]))
    try:
        op, payload = read_frame(s)
    except socket.timeout:
        continue
    if op == 10 and payload == b'ping-payload': got_pong = True
    if op == 1 and json.loads(payload) == {'type': 'rumble', 'on': True}: got_rumble = True
assert got_pong and got_rumble, (got_pong, got_rumble)
s.sendall(mask(json.dumps({'type': 'shake'}).encode()))
time.sleep(0.15)

# Silence for 3 s releases and disconnects the phone.
s2, ok2, _ = ws('s=' + session)    # session resume takes the slot over, no token
op, payload = read_frame(s2)
h2 = json.loads(payload)
assert h2['type'] == 'hello' and h2['player'] == 2 and h2['session'] == session, h2
op, payload = read_frame(s)        # the old connection is told to go
assert op == 8, op
s.close()
s2.sendall(state(64, [0, 9.81, 0]))
time.sleep(0.3)
t0 = time.time()
try:
    s2.settimeout(5)
    while True:
        op, _ = read_frame(s2)
        if op == 8: break
except (EOFError, ConnectionError, socket.timeout):
    pass
assert 2.5 < time.time() - t0 < 4.5, time.time() - t0   # dropped about three seconds after the last frame
s2.close()
time.sleep(0.5)
proc.terminate()
out = proc.stdout.read()
lines = [l for l in out.split('\n') if l.startswith('CH')]
assert any('buttons=34' in l and 'tilt=30.0' in l for l in lines), out
assert any('buttons=64' in l for l in lines), out
assert any('shake=1' in l for l in lines), out
os.unlink(page.name)
print('phone_server_client: ok (%d samples seen by the game thread)' % len(lines))
