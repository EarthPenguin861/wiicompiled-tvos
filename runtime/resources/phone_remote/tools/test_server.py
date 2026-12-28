#!/usr/bin/env python3
"""Local test server for the phone "Wii Remote" page (speaks shared/phone-protocol.md).

  python3 test_server.py                      # http://127.0.0.1:8790 only (localhost)
  python3 test_server.py --bind 0.0.0.0 --tls # https on the LAN with a throwaway self-signed cert (needs openssl)
  python3 test_server.py --bind 0.0.0.0       # plain http: buttons-only on phones (no motion)

Prints the pairing URL (open it on the phone, or make a QR from it). Logs button/accel changes.
Standard library only. Binds to localhost unless --bind is given.
"""
import argparse, asyncio, base64, hashlib, json, os, secrets, socket, ssl, struct, subprocess, sys, tempfile, time
from urllib.parse import urlparse, parse_qs

HERE = os.path.dirname(os.path.abspath(__file__))
PAGE = os.path.join(HERE, "..", "index.html")
NAMES = ["left", "right", "up", "down", "one", "two", "a", "b", "plus", "minus", "home"]
GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
TOKENS = {}      # token -> expiry
SESSIONS = {}    # session -> (player, last_seen)
ACTIVE = {}      # player -> writer


def names(mask):
    return "+".join(n for i, n in enumerate(NAMES) if mask >> i & 1) or "-"


def frame(op, payload=b""):
    n = len(payload)
    if n < 126:
        h = struct.pack("!BB", 0x80 | op, n)
    elif n < 65536:
        h = struct.pack("!BBH", 0x80 | op, 126, n)
    else:
        h = struct.pack("!BBQ", 0x80 | op, 127, n)
    return h + payload


async def read_frame(r):
    b = await r.readexactly(2)
    op, ln = b[0] & 15, b[1] & 127
    masked = b[1] & 128
    if ln == 126:
        ln = struct.unpack("!H", await r.readexactly(2))[0]
    elif ln == 127:
        ln = struct.unpack("!Q", await r.readexactly(8))[0]
    if ln > 1 << 20:
        raise ValueError("frame too big")
    mask = await r.readexactly(4) if masked else b""
    data = bytearray(await r.readexactly(ln))
    if masked:
        for i in range(ln):
            data[i] ^= mask[i & 3]
    return op, bytes(data)


def pick_player(session):
    if session in SESSIONS:
        p = SESSIONS[session][0]
        if p not in ACTIVE:
            return p
    for p in range(1, 5):
        if p not in ACTIVE and all(v[0] != p or time.time() - v[1] > 600 for v in SESSIONS.values()):
            return p
    for p in range(1, 5):
        if p not in ACTIVE:
            return p
    return 0


async def handle(r, w, args):
    try:
        head = await asyncio.wait_for(r.readuntil(b"\r\n\r\n"), 10)
    except Exception:
        w.close(); return
    lines = head.decode("latin1").split("\r\n")
    try:
        method, target, _ = lines[0].split(" ", 2)
    except ValueError:
        w.close(); return
    hdr = {}
    for l in lines[1:]:
        if ":" in l:
            k, v = l.split(":", 1); hdr[k.strip().lower()] = v.strip()
    u = urlparse(target); q = parse_qs(u.query)
    if u.path == "/ws" and hdr.get("upgrade", "").lower() == "websocket":
        await ws_session(r, w, hdr, q, args)
    elif u.path in ("/", "/index.html"):
        body = open(PAGE, "rb").read()
        w.write(b"HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\nContent-Length: %d\r\nConnection: close\r\n\r\n" % len(body) + body)
    else:
        w.write(b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
    try:
        await w.drain(); w.close()
    except Exception:
        pass


async def ws_session(r, w, hdr, q, args):
    key = hdr.get("sec-websocket-key", "")
    acc = base64.b64encode(hashlib.sha1((key + GUID).encode()).digest()).decode()
    w.write(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n" % acc).encode())
    tok = (q.get("t") or [""])[0]; ses = (q.get("s") or [""])[0]
    now = time.time()
    ok = False
    if ses in SESSIONS and now - SESSIONS[ses][1] < 600:
        ok = True
    elif tok in TOKENS and TOKENS[tok] > now:
        ok = True; TOKENS[tok] = min(TOKENS[tok], now + 120)
    if not ok:
        w.write(frame(1, json.dumps({"type": "error", "reason": "bad or expired token"}).encode()))
        w.write(frame(8, struct.pack("!H", 1008)))
        await w.drain(); return
    if not ses or ses not in SESSIONS:
        ses = secrets.token_hex(8)
    player = pick_player(ses)
    if not player:
        w.write(frame(1, json.dumps({"type": "error", "reason": "no free player slot"}).encode()))
        w.write(frame(8, struct.pack("!H", 1013)))
        await w.drain(); return
    SESSIONS[ses] = (player, now); ACTIVE[player] = w
    w.write(frame(1, json.dumps({"type": "hello", "player": player, "session": ses}).encode()))
    print("[+] player %d connected (session %s)" % (player, ses))
    if args.rumble_test:
        asyncio.get_event_loop().call_later(1.0, lambda: w.write(frame(1, b'{"type":"rumble","on":true}')))
        asyncio.get_event_loop().call_later(2.0, lambda: w.write(frame(1, b'{"type":"rumble","on":false}')))
    last_b, last_log, n = 0, 0.0, 0
    try:
        while True:
            op, data = await asyncio.wait_for(read_frame(r), 3.0)
            SESSIONS[ses] = (player, time.time())
            if op == 8:
                break
            if op == 9:
                w.write(frame(10, data)); continue
            if op != 1:
                continue
            try:
                m = json.loads(data)
            except ValueError:
                continue
            if m.get("type") == "state":
                n += 1
                b = int(m.get("buttons", 0))
                if b != last_b:
                    print("P%d buttons: %s" % (player, names(b))); last_b = b
                if time.time() - last_log > 1.0:
                    last_log = time.time()
                    print("P%d seq=%s accel=%s gyro=%s (%d frames)" % (player, m.get("seq"), m.get("accel"), m.get("gyro"), n))
            elif m.get("type") == "shake":
                print("P%d SHAKE" % player)
    except asyncio.TimeoutError:
        print("[-] player %d: no frames for 3 s, buttons released" % player)
    except (asyncio.IncompleteReadError, ConnectionError, ValueError):
        print("[-] player %d disconnected" % player)
    finally:
        if ACTIVE.get(player) is w:
            del ACTIVE[player]


def make_cert(ip):
    d = tempfile.mkdtemp(prefix="wiiremote-cert-")
    crt, key = os.path.join(d, "c.pem"), os.path.join(d, "k.pem")
    san = "subjectAltName=IP:%s,DNS:localhost" % ip
    subprocess.check_call(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes",
                           "-keyout", key, "-out", crt, "-days", "30", "-subj", "/CN=wiiremote-test",
                           "-addext", san, "-addext", "basicConstraints=CA:FALSE", "-addext", "extendedKeyUsage=serverAuth"],
                          stderr=subprocess.DEVNULL)
    return crt, key


def lan_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("192.0.2.1", 9)); return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


async def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bind", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8790)
    ap.add_argument("--tls", action="store_true", help="https with a throwaway self-signed cert")
    ap.add_argument("--cert"); ap.add_argument("--key")
    ap.add_argument("--rumble-test", action="store_true")
    args = ap.parse_args()
    host = lan_ip() if args.bind in ("0.0.0.0", "") else args.bind
    ctx = None
    if args.tls or args.cert:
        crt, key = (args.cert, args.key) if args.cert else make_cert(host)
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); ctx.load_cert_chain(crt, key)
    tok = secrets.token_hex(16)
    TOKENS[tok] = time.time() + 3600
    srv = await asyncio.start_server(lambda r, w: handle(r, w, args), args.bind, args.port, ssl=ctx)
    print("Open on the phone: %s://%s:%d/?t=%s" % ("https" if ctx else "http", host, args.port, tok))
    print("(token valid 1 h, resumable sessions 10 min; Ctrl-C to stop)")
    async with srv:
        await srv.serve_forever()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
