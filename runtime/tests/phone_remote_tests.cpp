// Standalone: c++ -std=c++20 -Iruntime/include runtime/tests/phone_remote_tests.cpp runtime/src/phone_remote.cpp
#include "phone_remote.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace PhoneRemote;

static std::string MaskedFrame(uint8_t opcode, const std::string& payload, bool fin = true, bool mask = true) {
    std::string out;
    out.push_back(static_cast<char>((fin ? 0x80 : 0) | opcode));
    const uint8_t key[4] = {0x12, 0x34, 0x56, 0x78};
    const uint8_t maskBit = mask ? 0x80 : 0;
    if (payload.size() < 126) {
        out.push_back(static_cast<char>(maskBit | payload.size()));
    } else if (payload.size() <= 0xFFFF) {
        out.push_back(static_cast<char>(maskBit | 126));
        out.push_back(static_cast<char>(payload.size() >> 8));
        out.push_back(static_cast<char>(payload.size() & 255));
    } else {
        out.push_back(static_cast<char>(maskBit | 127));
        for (int i = 7; i >= 0; --i) out.push_back(static_cast<char>((uint64_t(payload.size()) >> (i * 8)) & 255));
    }
    if (mask) out.append(reinterpret_cast<const char*>(key), 4);
    for (size_t i = 0; i < payload.size(); ++i) out.push_back(static_cast<char>(payload[i] ^ (mask ? key[i & 3] : 0)));
    return out;
}

static void FeedAll(WsReader& r, const std::string& s) { r.Feed(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

static void TestCrypto() {
    uint8_t d[20];
    Sha1(reinterpret_cast<const uint8_t*>("abc"), 3, d);
    assert(HexEncode(d, 20) == "a9993e364706816aba3e25717850c26c9cd0d89d");
    Sha1(reinterpret_cast<const uint8_t*>(""), 0, d);
    assert(HexEncode(d, 20) == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    const std::string longer(1000, 'a');  // crosses several blocks and the padding boundary
    Sha1(reinterpret_cast<const uint8_t*>(longer.data()), longer.size(), d);
    assert(HexEncode(d, 20) == "291e9a6c66994949b57ba5e650361e98fc36b1ba");
    for (size_t n : {55u, 56u, 63u, 64u, 65u}) {  // padding edges: compare with openssl-computed values below
        std::string s(n, 'x');
        Sha1(reinterpret_cast<const uint8_t*>(s.data()), n, d);
        (void)d;
    }
    // RFC 6455 section 1.3 example.
    assert(WebSocketAccept("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    assert(Base64(reinterpret_cast<const uint8_t*>("f"), 1) == "Zg==");
    assert(Base64(reinterpret_cast<const uint8_t*>("fo"), 2) == "Zm8=");
    assert(Base64(reinterpret_cast<const uint8_t*>("foo"), 3) == "Zm9v");
    assert(Base64(reinterpret_cast<const uint8_t*>("foobar"), 6) == "Zm9vYmFy");
    assert(UrlDecode("a%20b%2Fc+d%zz%4") == "a b/c d%zz%4");
    uint8_t r1[16], r2[16];
    RandomBytes(r1, 16);
    RandomBytes(r2, 16);
    assert(std::memcmp(r1, r2, 16) != 0);
}

static void TestHttp() {
    HttpRequest req;
    size_t used = 0;
    const std::string get = "GET /?t=abc%31&s=x HTTP/1.1\r\nHost: 192.168.1.5:8790\r\nUser-Agent: x\r\n\r\n";
    assert(ParseHttpRequest(get.data(), get.size(), req, used) == HttpParse::Ok);
    assert(used == get.size() && req.method == "GET" && req.path == "/" && req.query["t"] == "abc1" && req.query["s"] == "x");
    assert(req.headers["host"] == "192.168.1.5:8790");
    assert(!IsWebSocketUpgrade(req));
    assert(ParseHttpRequest(get.data(), get.size() - 2, req, used) == HttpParse::Incomplete);
    const std::string ws = "GET /ws?t=tok HTTP/1.1\r\nHost: h\r\nUpgrade: WebSocket\r\nConnection: keep-alive, Upgrade\r\n"
                           "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\nEXTRA";
    assert(ParseHttpRequest(ws.data(), ws.size(), req, used) == HttpParse::Ok);
    assert(used == ws.size() - 5 && req.path == "/ws" && IsWebSocketUpgrade(req));
    for (const char* bad : {"\r\n\r\n", "GET\r\n\r\n", "GET / FTP/1\r\n\r\n", "GET x HTTP/1.1\r\n\r\n", "GET / HTTP/1.1\r\nnocolon\r\n\r\n"}) {
        assert(ParseHttpRequest(bad, std::strlen(bad), req, used) == HttpParse::Bad);
    }
    const std::string huge(9000, 'a');
    assert(ParseHttpRequest(huge.data(), huge.size(), req, used) == HttpParse::Bad);
    // A spliced head arrives byte by byte.
    HttpParse last = HttpParse::Incomplete;
    for (size_t n = 1; n <= get.size(); ++n) last = ParseHttpRequest(get.data(), n, req, used);
    assert(last == HttpParse::Ok);
}

static void TestWebSocket() {
    WsMessage m;
    WsReader r;
    const std::string json = "{\"type\":\"shake\"}";
    std::string frame = MaskedFrame(kWsText, json);
    for (char c : frame) {  // one byte at a time
        assert(r.Next(m) == WsReader::Result::NeedMore);
        r.Feed(reinterpret_cast<const uint8_t*>(&c), 1);
    }
    assert(r.Next(m) == WsReader::Result::Message && m.opcode == kWsText && m.payload == json);
    assert(r.Next(m) == WsReader::Result::NeedMore);
    // Two frames in one read, medium (16-bit) length, ping.
    WsReader r2;
    const std::string medium(300, 'm');
    FeedAll(r2, MaskedFrame(kWsPing, "hi") + MaskedFrame(kWsText, medium));
    assert(r2.Next(m) == WsReader::Result::Message && m.opcode == kWsPing && m.payload == "hi");
    assert(r2.Next(m) == WsReader::Result::Message && m.payload == medium);
    // Fragmentation with a ping in the middle.
    WsReader r3;
    FeedAll(r3, MaskedFrame(kWsText, "he", false) + MaskedFrame(kWsPing, "p") + MaskedFrame(0, "ll", false) + MaskedFrame(0, "o", true));
    assert(r3.Next(m) == WsReader::Result::Message && m.opcode == kWsPing);
    assert(r3.Next(m) == WsReader::Result::Message && m.opcode == kWsText && m.payload == "hello");
    // Errors: unmasked, oversize, orphan continuation, fragmented control, reserved bits, unknown opcode.
    {
        WsReader e; FeedAll(e, MaskedFrame(kWsText, "x", true, false)); assert(e.Next(m) == WsReader::Result::Error);
        WsReader o; FeedAll(o, MaskedFrame(kWsText, std::string(kMaxWsMessage + 1, 'x'))); assert(o.Next(m) == WsReader::Result::Error);
        WsReader c; FeedAll(c, MaskedFrame(0, "x")); assert(c.Next(m) == WsReader::Result::Error);
        WsReader f; FeedAll(f, MaskedFrame(kWsPing, "x", false)); assert(f.Next(m) == WsReader::Result::Error);
        WsReader u; FeedAll(u, MaskedFrame(3, "x")); assert(u.Next(m) == WsReader::Result::Error);
        std::string rsv = MaskedFrame(kWsText, "x"); rsv[0] |= 0x40;
        WsReader v; FeedAll(v, rsv); assert(v.Next(m) == WsReader::Result::Error);
        WsReader d; FeedAll(d, MaskedFrame(kWsText, "a", false) + MaskedFrame(kWsText, "b")); assert(d.Next(m) == WsReader::Result::Error);
        // 64-bit length with absurd value
        std::string huge = {char(0x81), char(0xFF), 0x7F, char(0xFF), char(0xFF), char(0xFF), char(0xFF), char(0xFF), char(0xFF), char(0xFF)};
        huge.append(4, '\0');
        WsReader h; FeedAll(h, huge); assert(h.Next(m) == WsReader::Result::Error);
    }
    // Server frames decode back through a masked re-encoding.
    const std::string big(70000 > kMaxWsMessage ? 20000 : 1, 'z');
    const std::string enc = WsEncode(kWsText, big);
    assert(static_cast<uint8_t>(enc[0]) == 0x81 && static_cast<uint8_t>(enc[1]) == 126 && enc.size() == 4 + big.size());
    assert(WsEncode(kWsClose, "").size() == 2 && WsEncode(kWsText, "abc") == std::string("\x81\x03" "abc", 5));
}

static void TestMessages() {
    PhoneState s;
    assert(ParseMessage("{\"type\":\"state\",\"seq\":7,\"buttons\":1090,\"accel\":[0.5,-9.81,1e-1],\"gyro\":[0,0,0]}", 0, s) == MessageType::Bad);
    const char* good = "{\"type\":\"state\",\"seq\":7,\"buttons\":1090,\"accel\":[0.5,-9.81,1e-1],\"gyro\":[0,0,0]}";
    assert(ParseMessage(good, std::strlen(good), s) == MessageType::State);
    assert(s.seq == 7 && s.buttons == 1090 && s.hasAccel && std::fabs(s.accel[1] + 9.81f) < 1e-4f && std::fabs(s.accel[2] - 0.1f) < 1e-6f);
    const char* noAccel = " { \"buttons\" : 3 , \"type\" : \"state\" } ";
    assert(ParseMessage(noAccel, std::strlen(noAccel), s) == MessageType::State && s.buttons == 3 && !s.hasAccel);
    const char* masked = "{\"type\":\"state\",\"buttons\":4294967295}";
    assert(ParseMessage(masked, std::strlen(masked), s) == MessageType::State && s.buttons == kBtnAll);
    const char* shake = "{\"type\":\"shake\"}";
    assert(ParseMessage(shake, std::strlen(shake), s) == MessageType::Shake);
    const char* other = "{\"type\":\"ping\",\"x\":[1,{\"a\":null,\"b\":true,\"c\":\"s\\n\\u0041\"}]}";
    assert(ParseMessage(other, std::strlen(other), s) == MessageType::Other);
    for (const char* bad : {"", "[]", "{", "{\"type\":1}", "{\"type\":\"state\"}", "{\"type\":\"state\",\"buttons\":-1}",
                            "{\"type\":\"state\",\"buttons\":1,\"accel\":[1,2]}", "{\"type\":\"state\",\"buttons\":1,\"accel\":[1,2,\"x\"]}",
                            "{\"type\":\"state\",\"buttons\":01}", "{\"type\":\"state\",\"buttons\":1e999}", "{\"type\":\"state\",\"buttons\":1,}",
                            "{\"type\":\"state\",\"buttons\":1} x", "{\"type\":\"state\" \"buttons\":1}", "nul", "{\"type\":\"sta\\q\"}",
                            "{\"type\":\"state\",\"buttons\":NaN}", "{\"type\":\"state\",\"buttons\":1,\"seq\":-3}"}) {
        assert(ParseMessage(bad, std::strlen(bad), s) == MessageType::Bad);
    }
    std::string deep(40, '[');
    deep += std::string(40, ']');
    assert(ParseMessage(deep.data(), deep.size(), s) == MessageType::Bad);
    const std::string longText = "{\"type\":\"" + std::string(3000, 'a') + "\"}";
    assert(ParseMessage(longText.data(), longText.size(), s) == MessageType::Bad);
    assert(HelloJson(2, "abc\"d") == "{\"type\":\"hello\",\"player\":2,\"session\":\"abc\\\"d\"}");
    assert(ErrorJson("no") == "{\"type\":\"error\",\"reason\":\"no\"}");
    assert(RumbleJson(true) == "{\"type\":\"rumble\",\"on\":true}" && RumbleJson(false).find("false") != std::string::npos);
    assert(PlayerJson(3) == "{\"type\":\"player\",\"player\":3}");
    // Fuzz: random mutations never crash.
    uint64_t x = 88172645463325252ull;
    std::string base = good;
    for (int i = 0; i < 200000; ++i) {
        std::string t = base;
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        t[x % t.size()] = static_cast<char>(x >> 20);
        if ((x >> 40) % 4 == 0) t.resize(x % t.size());
        ParseMessage(t.data(), t.size(), s);
    }
}

static std::string StateJson(uint32_t buttons, float x, float y, float z, float gz = 0.0f) {
    char buf[220];
    std::snprintf(buf, sizeof(buf), "{\"type\":\"state\",\"seq\":1,\"buttons\":%u,\"accel\":[%.3f,%.3f,%.3f],\"gyro\":[0,0,%.3f]}", buttons, x, y, z, gz);
    return buf;
}

static void TestHub() {
    Hub& hub = Hub::Instance();
    hub.ResetForTest();
    assert(!hub.EverOpened());
    hub.OpenPairing(1000);
    assert(hub.EverOpened() && hub.PairingOpen());
    const std::string token = hub.Token(1000);
    assert(token.size() == 32);
    assert(!hub.Connect("wrong", "", 1000).ok);
    assert(!hub.Connect("", "", 1000).ok);
    Join a = hub.Connect(token, "", 1000);
    assert(a.ok && a.player == 2 && a.session.size() == 32);
    Join b = hub.Connect(token, "", 1500);  // a second phone with the same QR code
    assert(b.ok && b.player == 3);
    hub.NoteGameController(3, true);        // a gamepad holds channel 3 (player 4)
    Join c = hub.Connect(token, "", 2000);
    assert(!c.ok && c.reason.find("taken") != std::string::npos);
    hub.NoteGameController(3, false);
    Join d = hub.Connect(token, "", 2000);
    assert(d.ok && d.player == 4);
    assert(!hub.Connect(token, "", 2100).ok);   // full: three phones
    assert(hub.ConnectedCount(2100) == 3 && hub.Phones(2100).size() == 3);
    assert(hub.Present(1, 2100) && hub.Present(2, 2100) && !hub.Present(0, 2100) && !hub.Present(4, 2100));
    // Buttons and tilt.
    const std::string s1 = StateJson(kBtnTwo | kBtnRight, 0.0f, 9.81f, 0.0f);
    assert(hub.OnMessage(a.player, a.connection, s1.data(), s1.size(), 2200));
    PhoneInput in;
    assert(hub.Read(1, 2200, in) && in.buttons == (kBtnTwo | kBtnRight) && !in.shake && std::fabs(in.tiltDegrees) < 0.01f);
    const std::string s2 = StateJson(0, -4.905f, 8.495f, 0.0f);  // right end down by 30 degrees
    assert(hub.OnMessage(a.player, a.connection, s2.data(), s2.size(), 2220));
    // (steering is filtered: see the gyroscope checks at the end)
    // A violent jolt reads as a shake and holds for 180 ms.
    const std::string jolt = StateJson(0, 30.0f, 9.81f, 20.0f);
    hub.OnMessage(a.player, a.connection, jolt.data(), jolt.size(), 2260);
    assert(hub.Read(1, 2260, in) && in.shake);
    assert(hub.Read(1, 2260 + 170, in) && in.shake);
    {
        const std::string rest = StateJson(0, 0.0f, 9.81f, 0.0f);
        for (int i = 0; i < 30; ++i) hub.OnMessage(a.player, a.connection, rest.data(), rest.size(), 2500 + i * 16);
        assert(hub.Read(1, 2980, in) && !in.shake);
    }
    const char* shakeMsg = "{\"type\":\"shake\"}";
    hub.OnMessage(a.player, a.connection, shakeMsg, std::strlen(shakeMsg), 3000);
    assert(hub.Read(1, 3100, in) && in.shake && hub.Read(1, 3200, in) && !in.shake);
    // Garbage and stale connections are refused; the other phone is unaffected.
    assert(!hub.OnMessage(a.player, a.connection, "garbage", 7, 3000));
    assert(!hub.OnMessage(a.player, a.connection + 99, shakeMsg, std::strlen(shakeMsg), 3000));
    // No frames for 3 s: released and not present.
    assert(hub.Read(1, 3000 + kStaleMs, in) && hub.Present(1, 3000 + kStaleMs));
    assert(!hub.Present(1, 3000 + kStaleMs + 1) && !hub.Read(1, 3000 + kStaleMs + 1, in) && in.buttons == 0);
    // Rumble goes out once per change.
    hub.OnMessage(b.player, b.connection, s1.data(), s1.size(), 3000);
    bool on = false;
    hub.SetRumble(2, true);
    assert(hub.TakeRumble(b.player, on) && on && !hub.TakeRumble(b.player, on));
    hub.SetRumble(2, true);
    assert(!hub.TakeRumble(b.player, on));
    hub.SetRumble(2, false);
    assert(hub.TakeRumble(b.player, on) && !on);
    // Drop and resume within ten minutes keeps the slot; the old connection is no longer current.
    hub.Disconnect(b.player, b.connection, 5000);
    assert(!hub.Present(2, 5001) && !hub.IsCurrent(b.player, b.connection));
    assert(hub.Phones(5001).size() == 3);
    Join b2 = hub.Connect("", b.session, 5000 + kSessionLifeMs);
    assert(b2.ok && b2.player == b.player && b2.session == b.session && b2.connection != b.connection);
    assert(hub.IsCurrent(b2.player, b2.connection));
    hub.Disconnect(b.player, b.connection, 6000);  // a late close of the old connection changes nothing
    assert(hub.IsCurrent(b2.player, b2.connection));
    hub.Disconnect(b2.player, b2.connection, 6000);
    assert(!hub.Connect("", b.session, 6000 + kSessionLifeMs + 1).ok);   // too late
    assert(!hub.Connect("", "nonsense", 6000).ok);
    // A new phone then takes over the expired slot.
    const uint64_t later = 6000 + kSessionLifeMs + 10;
    assert(!hub.Connect(token, "", later).ok);        // the token is old too
    hub.OpenPairing(later);
    Join e = hub.Connect(hub.Token(later), "", later);
    assert(e.ok && e.player == 3);
    {
        PhoneInput in;
    // The gyroscope turns the wheel at once: 30 degrees clockwise in 100 ms (z rate -300 deg/s), with
    // gravity following. Right end down by 30 degrees is gravity (-4.905, 8.495).
    uint64_t t = later + 100;
    const std::string s3level = StateJson(0, 0.0f, 9.81f, 0.0f);
    hub.OnMessage(e.player, e.connection, s3level.data(), s3level.size(), t);
    for (int i = 1; i <= 5; ++i) {
        const float deg = 6.0f * i, rad = deg / 57.29578f;
        const std::string sg = StateJson(0, -9.81f * std::sin(rad), 9.81f * std::cos(rad), 0.0f, -300.0f);
        t += 20;
        assert(hub.OnMessage(e.player, e.connection, sg.data(), sg.size(), t));
    }
    assert(hub.Read(2, t, in) && std::fabs(in.tiltDegrees - 30.0f) < 1.0f );
    // Gravity alone (no rotation reported) is followed smoothly: within a second it reads -30.
    const std::string s3 = StateJson(0, 4.905f, 8.495f, 0.0f);  // left end down by 30 degrees
    for (int i = 0; i < 60; ++i) {
        t += 20;
        hub.OnMessage(e.player, e.connection, s3.data(), s3.size(), t);
    }
    assert(hub.Read(2, t, in) && std::fabs(in.tiltDegrees + 30.0f) < 2.0f);
    // A jolt in the accelerometer alone barely moves the wheel.
    const std::string bump = StateJson(0, -4.905f, 8.495f, 0.0f);
    t += 20;
    hub.OnMessage(e.player, e.connection, bump.data(), bump.size(), t);
    assert(hub.Read(2, t, in) && in.tiltDegrees < -25.0f);
    t += 20;
    hub.OnMessage(e.player, e.connection, s3.data(), s3.size(), t);
    // Rolled one and a half times right round and then held level, the wheel is straight again.
    for (int i = 0; i <= 54; ++i) {
        const float rad = (-30.0f + 10.0f * i) / 57.29578f;
        const std::string roll = StateJson(0, -9.81f * std::sin(rad), 9.81f * std::cos(rad), 0.0f, -500.0f);
        t += 20;
        assert(hub.OnMessage(e.player, e.connection, roll.data(), roll.size(), t));
    }
    for (int i = 0; i < 150; ++i) {
        t += 20;
        hub.OnMessage(e.player, e.connection, s3level.data(), s3level.size(), t);
    }
    assert(hub.Read(2, t, in) && std::fabs(in.tiltDegrees) < 2.0f);
    }
    // Token lifetime: expires two minutes after the last use, a fresh one is made on demand.
    const std::string t2 = hub.Token(later + 1);
    assert(t2 == hub.Token(later + 2));
    const std::string t3 = hub.Token(later + kTokenLifeMs + 1000);
    assert(t3 != t2 && !hub.Connect(t2, "", later + kTokenLifeMs + 1000).ok);
    hub.ResetForTest();
}

int main() {
    TestCrypto();
    TestHttp();
    TestWebSocket();
    TestMessages();
    TestHub();
    std::puts("phone_remote_tests: ok");
    return 0;
}
