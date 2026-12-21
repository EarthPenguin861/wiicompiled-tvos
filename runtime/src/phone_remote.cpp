#include "phone_remote.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>

#if defined(__APPLE__)
#include <stdlib.h>
#elif !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif

namespace PhoneRemote {

uint64_t NowMs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

// ---- Encoding helpers ------------------------------------------------------------------------

void Sha1(const uint8_t* data, size_t size, uint8_t out[20]) {
    uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    const auto rol = [](uint32_t v, int n) { return (v << n) | (v >> (32 - n)); };
    std::string padded(reinterpret_cast<const char*>(data), size);
    padded.push_back(static_cast<char>(0x80));
    while (padded.size() % 64 != 56) padded.push_back('\0');
    const uint64_t bits = static_cast<uint64_t>(size) * 8;
    for (int i = 7; i >= 0; --i) padded.push_back(static_cast<char>((bits >> (i * 8)) & 0xFF));
    for (size_t block = 0; block < padded.size(); block += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            const uint8_t* p = reinterpret_cast<const uint8_t*>(padded.data()) + block + i * 4;
            w[i] = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
        }
        for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            const uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    for (int i = 0; i < 5; ++i) {
        out[i * 4] = static_cast<uint8_t>(h[i] >> 24);
        out[i * 4 + 1] = static_cast<uint8_t>(h[i] >> 16);
        out[i * 4 + 2] = static_cast<uint8_t>(h[i] >> 8);
        out[i * 4 + 3] = static_cast<uint8_t>(h[i]);
    }
}

std::string Base64(const uint8_t* data, size_t size) {
    static const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < size; i += 3) {
        const uint32_t v = (uint32_t(data[i]) << 16) | (i + 1 < size ? uint32_t(data[i + 1]) << 8 : 0) |
                           (i + 2 < size ? data[i + 2] : 0);
        out.push_back(kAlphabet[(v >> 18) & 63]);
        out.push_back(kAlphabet[(v >> 12) & 63]);
        out.push_back(i + 1 < size ? kAlphabet[(v >> 6) & 63] : '=');
        out.push_back(i + 2 < size ? kAlphabet[v & 63] : '=');
    }
    return out;
}

std::string WebSocketAccept(const std::string& clientKey) {
    const std::string joined = clientKey + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    uint8_t digest[20];
    Sha1(reinterpret_cast<const uint8_t*>(joined.data()), joined.size(), digest);
    return Base64(digest, sizeof(digest));
}

std::string UrlDecode(const std::string& text) {
    std::string out;
    const auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() + 0 && hex(text[i + 1]) >= 0 && hex(text[i + 2]) >= 0) {
            out.push_back(static_cast<char>(hex(text[i + 1]) * 16 + hex(text[i + 2])));
            i += 2;
        } else if (text[i] == '+') {
            out.push_back(' ');
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

std::string HexEncode(const uint8_t* data, size_t size) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < size; ++i) {
        out.push_back(kHex[data[i] >> 4]);
        out.push_back(kHex[data[i] & 15]);
    }
    return out;
}

void RandomBytes(uint8_t* out, size_t size) {
#if defined(__APPLE__)
    arc4random_buf(out, size);
#elif !defined(_WIN32)
    const int fd = ::open("/dev/urandom", O_RDONLY);
    size_t done = 0;
    while (fd >= 0 && done < size) {
        const ssize_t n = ::read(fd, out + done, size - done);
        if (n <= 0) break;
        done += static_cast<size_t>(n);
    }
    if (fd >= 0) ::close(fd);
    if (done == size) return;
    std::random_device device;
    for (; done < size; ++done) out[done] = static_cast<uint8_t>(device());
#else
    std::random_device device;
    for (size_t i = 0; i < size; ++i) out[i] = static_cast<uint8_t>(device());
#endif
}

// ---- HTTP ------------------------------------------------------------------------------------

namespace {
std::string Lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}
std::string Trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
    return s.substr(a, b - a);
}
} // namespace

HttpParse ParseHttpRequest(const char* data, size_t size, HttpRequest& request, size_t& consumed) {
    request = {};
    const std::string head(data, std::min(size, kMaxHttpHeaderBytes));
    const size_t end = head.find("\r\n\r\n");
    if (end == std::string::npos) {
        return size >= kMaxHttpHeaderBytes ? HttpParse::Bad : HttpParse::Incomplete;
    }
    consumed = end + 4;
    size_t lineEnd = head.find("\r\n");
    const std::string line = head.substr(0, lineEnd);
    const size_t sp1 = line.find(' ');
    const size_t sp2 = sp1 == std::string::npos ? std::string::npos : line.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos || sp1 == 0) return HttpParse::Bad;
    request.method = line.substr(0, sp1);
    const std::string target = line.substr(sp1 + 1, sp2 - sp1 - 1);
    const std::string version = line.substr(sp2 + 1);
    if (version.compare(0, 5, "HTTP/") != 0 || target.empty() || target[0] != '/') return HttpParse::Bad;
    const size_t q = target.find('?');
    request.path = UrlDecode(target.substr(0, q));
    if (q != std::string::npos) {
        size_t pos = q + 1;
        while (pos <= target.size()) {
            size_t amp = target.find('&', pos);
            if (amp == std::string::npos) amp = target.size();
            const std::string pair = target.substr(pos, amp - pos);
            if (!pair.empty()) {
                const size_t eq = pair.find('=');
                const std::string key = UrlDecode(pair.substr(0, eq));
                const std::string value = eq == std::string::npos ? "" : UrlDecode(pair.substr(eq + 1));
                if (request.query.size() < 16 && key.size() <= 32 && value.size() <= 128) request.query[key] = value;
            }
            pos = amp + 1;
        }
    }
    size_t pos = lineEnd + 2;
    while (pos < end + 2) {
        size_t next = head.find("\r\n", pos);
        if (next == std::string::npos || next == pos) break;
        const std::string header = head.substr(pos, next - pos);
        const size_t colon = header.find(':');
        if (colon == std::string::npos || colon == 0) return HttpParse::Bad;
        if (request.headers.size() < 64) request.headers[Lower(header.substr(0, colon))] = Trim(header.substr(colon + 1));
        pos = next + 2;
    }
    return HttpParse::Ok;
}

bool IsWebSocketUpgrade(const HttpRequest& request) {
    const auto upgrade = request.headers.find("upgrade");
    const auto connection = request.headers.find("connection");
    const auto key = request.headers.find("sec-websocket-key");
    const auto version = request.headers.find("sec-websocket-version");
    return request.method == "GET" && upgrade != request.headers.end() && Lower(upgrade->second) == "websocket" &&
           connection != request.headers.end() && Lower(connection->second).find("upgrade") != std::string::npos &&
           key != request.headers.end() && !key->second.empty() && key->second.size() <= 64 &&
           version != request.headers.end() && version->second == "13";
}

// ---- WebSocket --------------------------------------------------------------------------------

void WsReader::Feed(const uint8_t* data, size_t size) {
    if (m_buffer.size() + size > kMaxWsMessage + 64) {
        m_error = true;
        return;
    }
    m_buffer.append(reinterpret_cast<const char*>(data), size);
}

WsReader::Result WsReader::Next(WsMessage& message) {
    for (;;) {
        if (m_error) return Result::Error;
        const uint8_t* p = reinterpret_cast<const uint8_t*>(m_buffer.data());
        const size_t have = m_buffer.size();
        if (have < 2) return Result::NeedMore;
        const bool fin = (p[0] & 0x80) != 0;
        const uint8_t opcode = p[0] & 0x0F;
        const bool masked = (p[1] & 0x80) != 0;
        uint64_t length = p[1] & 0x7F;
        size_t header = 2;
        if ((p[0] & 0x70) != 0 || !masked) {  // reserved bits, or an unmasked client frame
            m_error = true;
            return Result::Error;
        }
        if (length == 126) {
            if (have < 4) return Result::NeedMore;
            length = (uint64_t(p[2]) << 8) | p[3];
            header = 4;
        } else if (length == 127) {
            if (have < 10) return Result::NeedMore;
            length = 0;
            for (int i = 0; i < 8; ++i) length = (length << 8) | p[2 + i];
            header = 10;
        }
        const bool control = (opcode & 8) != 0;
        if (length > kMaxWsMessage || (control && (length > 125 || !fin))) {
            m_error = true;
            return Result::Error;
        }
        if (have < header + 4 + length) return Result::NeedMore;
        const uint8_t* mask = p + header;
        std::string payload(static_cast<size_t>(length), '\0');
        for (size_t i = 0; i < length; ++i) payload[i] = static_cast<char>(p[header + 4 + i] ^ mask[i & 3]);
        m_buffer.erase(0, header + 4 + static_cast<size_t>(length));
        if (control) {
            if (opcode != kWsClose && opcode != kWsPing && opcode != kWsPong) {
                m_error = true;
                return Result::Error;
            }
            message.opcode = opcode;
            message.payload = std::move(payload);
            return Result::Message;
        }
        if (opcode == 0) {  // continuation
            if (m_fragmentOpcode == 0 || m_fragments.size() + payload.size() > kMaxWsMessage) {
                m_error = true;
                return Result::Error;
            }
            m_fragments += payload;
            if (!fin) continue;
            message.opcode = m_fragmentOpcode;
            message.payload = std::move(m_fragments);
            m_fragments.clear();
            m_fragmentOpcode = 0;
            return Result::Message;
        }
        if (opcode != kWsText && opcode != kWsBinary) {
            m_error = true;
            return Result::Error;
        }
        if (m_fragmentOpcode != 0) {  // a new data frame in the middle of a fragmented message
            m_error = true;
            return Result::Error;
        }
        if (fin) {
            message.opcode = opcode;
            message.payload = std::move(payload);
            return Result::Message;
        }
        m_fragmentOpcode = opcode;
        m_fragments = std::move(payload);
    }
}

std::string WsEncode(uint8_t opcode, const std::string& payload) {
    std::string out;
    out.push_back(static_cast<char>(0x80 | (opcode & 0x0F)));
    if (payload.size() < 126) {
        out.push_back(static_cast<char>(payload.size()));
    } else if (payload.size() <= 0xFFFF) {
        out.push_back(126);
        out.push_back(static_cast<char>(payload.size() >> 8));
        out.push_back(static_cast<char>(payload.size() & 0xFF));
    } else {
        out.push_back(127);
        for (int i = 7; i >= 0; --i) out.push_back(static_cast<char>((uint64_t(payload.size()) >> (i * 8)) & 0xFF));
    }
    out += payload;
    return out;
}

// ---- JSON -------------------------------------------------------------------------------------

namespace {

struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object } type = Type::Null;
    double number = 0.0;
    bool boolean = false;
    std::string string;
    std::vector<Json> array;
    std::vector<std::pair<std::string, Json>> object;

    const Json* Find(const char* key) const {
        for (const auto& entry : object) {
            if (entry.first == key) return &entry.second;
        }
        return nullptr;
    }
};

class JsonParser {
public:
    JsonParser(const char* text, size_t size) : m_p(text), m_end(text + size) {}
    bool Parse(Json& out) {
        if (!Value(out, 0)) return false;
        Space();
        return m_p == m_end;
    }

private:
    const char* m_p;
    const char* m_end;
    int m_nodes = 0;

    void Space() {
        while (m_p < m_end && (*m_p == ' ' || *m_p == '\t' || *m_p == '\n' || *m_p == '\r')) ++m_p;
    }
    bool Literal(const char* word) {
        const size_t n = std::strlen(word);
        if (static_cast<size_t>(m_end - m_p) < n || std::memcmp(m_p, word, n) != 0) return false;
        m_p += n;
        return true;
    }
    bool String(std::string& out) {
        if (m_p >= m_end || *m_p != '"') return false;
        ++m_p;
        while (m_p < m_end && *m_p != '"') {
            char c = *m_p++;
            if (static_cast<unsigned char>(c) < 0x20) return false;
            if (c == '\\') {
                if (m_p >= m_end) return false;
                c = *m_p++;
                switch (c) {
                case '"': case '\\': case '/': break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case 'n': c = '\n'; break;
                case 'r': c = '\r'; break;
                case 't': c = '\t'; break;
                case 'u': {
                    if (m_end - m_p < 4) return false;
                    unsigned code = 0;
                    for (int i = 0; i < 4; ++i) {
                        const char h = *m_p++;
                        code <<= 4;
                        if (h >= '0' && h <= '9') code |= h - '0';
                        else if (h >= 'a' && h <= 'f') code |= h - 'a' + 10;
                        else if (h >= 'A' && h <= 'F') code |= h - 'A' + 10;
                        else return false;
                    }
                    c = code < 0x80 ? static_cast<char>(code) : '?';  // nothing here needs non-ASCII
                    break;
                }
                default: return false;
                }
            }
            if (out.size() >= 256) return false;
            out.push_back(c);
        }
        if (m_p >= m_end) return false;
        ++m_p;
        return true;
    }
    bool Value(Json& out, int depth) {
        if (depth > 6 || ++m_nodes > 96) return false;
        Space();
        if (m_p >= m_end) return false;
        const char c = *m_p;
        if (c == '{') {
            ++m_p;
            out.type = Json::Type::Object;
            Space();
            if (m_p < m_end && *m_p == '}') { ++m_p; return true; }
            for (;;) {
                Space();
                std::string key;
                if (!String(key)) return false;
                Space();
                if (m_p >= m_end || *m_p++ != ':') return false;
                Json value;
                if (!Value(value, depth + 1)) return false;
                out.object.emplace_back(std::move(key), std::move(value));
                Space();
                if (m_p >= m_end) return false;
                if (*m_p == ',') { ++m_p; continue; }
                if (*m_p == '}') { ++m_p; return true; }
                return false;
            }
        }
        if (c == '[') {
            ++m_p;
            out.type = Json::Type::Array;
            Space();
            if (m_p < m_end && *m_p == ']') { ++m_p; return true; }
            for (;;) {
                Json value;
                if (!Value(value, depth + 1)) return false;
                out.array.push_back(std::move(value));
                Space();
                if (m_p >= m_end) return false;
                if (*m_p == ',') { ++m_p; continue; }
                if (*m_p == ']') { ++m_p; return true; }
                return false;
            }
        }
        if (c == '"') {
            out.type = Json::Type::String;
            return String(out.string);
        }
        if (c == 't') { out.type = Json::Type::Bool; out.boolean = true; return Literal("true"); }
        if (c == 'f') { out.type = Json::Type::Bool; out.boolean = false; return Literal("false"); }
        if (c == 'n') { out.type = Json::Type::Null; return Literal("null"); }
        // Number: validate the JSON grammar by hand, then convert.
        const char* start = m_p;
        if (m_p < m_end && *m_p == '-') ++m_p;
        if (m_p >= m_end || *m_p < '0' || *m_p > '9') return false;
        if (*m_p == '0') ++m_p; else while (m_p < m_end && *m_p >= '0' && *m_p <= '9') ++m_p;
        if (m_p < m_end && *m_p == '.') {
            ++m_p;
            if (m_p >= m_end || *m_p < '0' || *m_p > '9') return false;
            while (m_p < m_end && *m_p >= '0' && *m_p <= '9') ++m_p;
        }
        if (m_p < m_end && (*m_p == 'e' || *m_p == 'E')) {
            ++m_p;
            if (m_p < m_end && (*m_p == '+' || *m_p == '-')) ++m_p;
            if (m_p >= m_end || *m_p < '0' || *m_p > '9') return false;
            while (m_p < m_end && *m_p >= '0' && *m_p <= '9') ++m_p;
        }
        const std::string text(start, m_p);
        out.type = Json::Type::Number;
        out.number = std::strtod(text.c_str(), nullptr);
        return std::isfinite(out.number);
    }
};

bool Vec3(const Json* node, float out[3]) {
    if (node == nullptr || node->type != Json::Type::Array || node->array.size() != 3) return false;
    for (int i = 0; i < 3; ++i) {
        if (node->array[i].type != Json::Type::Number) return false;
        out[i] = static_cast<float>(std::clamp(node->array[i].number, -500.0, 500.0));
    }
    return true;
}

std::string Quote(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(c); }
        else if (static_cast<unsigned char>(c) < 0x20) out.push_back(' ');
        else out.push_back(c);
    }
    return out + "\"";
}

} // namespace

MessageType ParseMessage(const char* text, size_t size, PhoneState& state) {
    Json root;
    if (size == 0 || size > 2048 || !JsonParser(text, size).Parse(root) || root.type != Json::Type::Object) {
        return MessageType::Bad;
    }
    const Json* type = root.Find("type");
    if (type == nullptr || type->type != Json::Type::String) return MessageType::Bad;
    if (type->string == "shake") return MessageType::Shake;
    if (type->string != "state") return MessageType::Other;
    const Json* buttons = root.Find("buttons");
    if (buttons == nullptr || buttons->type != Json::Type::Number || buttons->number < 0.0 ||
        buttons->number > 4294967295.0) {
        return MessageType::Bad;
    }
    PhoneState parsed;
    parsed.buttons = static_cast<uint32_t>(buttons->number) & kBtnAll;
    if (const Json* seq = root.Find("seq")) {
        if (seq->type != Json::Type::Number || seq->number < 0.0 || seq->number > 4294967295.0) return MessageType::Bad;
        parsed.seq = static_cast<uint32_t>(seq->number);
    }
    if (const Json* accel = root.Find("accel")) {
        if (!Vec3(accel, parsed.accel)) return MessageType::Bad;
        parsed.hasAccel = true;
    }
    if (const Json* gyro = root.Find("gyro")) {
        if (!Vec3(gyro, parsed.gyro)) return MessageType::Bad;
        parsed.hasGyro = true;
    }
    state = parsed;
    return MessageType::State;
}

std::string HelloJson(int player, const std::string& session) {
    return "{\"type\":\"hello\",\"player\":" + std::to_string(player) + ",\"session\":" + Quote(session) + "}";
}
std::string ErrorJson(const std::string& reason) { return "{\"type\":\"error\",\"reason\":" + Quote(reason) + "}"; }
std::string RumbleJson(bool on) { return std::string("{\"type\":\"rumble\",\"on\":") + (on ? "true" : "false") + "}"; }
std::string PlayerJson(int player) { return "{\"type\":\"player\",\"player\":" + std::to_string(player) + "}"; }

// ---- Hub --------------------------------------------------------------------------------------

namespace {
constexpr float kGravityFollow = 0.25f;     // as VirtualRemote's controller motion
constexpr float kShakeThreshold = 13.0f;    // m/s^2 beyond gravity
constexpr uint64_t kShakeHoldMs = 180;      // long enough for the game's four-frame test

struct Slot {
    bool used = false;
    bool connected = false;
    std::string session;
    uint32_t connection = 0;
    uint64_t lastFrameMs = 0;
    uint64_t lastDisconnectMs = 0;
    PhoneState state;
    bool haveGravity = false;
    float gravity[3] = {};
    uint64_t shakeUntilMs = 0;
    // Steering angle like the Siri Remote's fused gravity: the gyroscope turns it, gravity pulls it
    // back slowly so it never drifts. gyroSign is learned (iOS and Android browsers disagree).
    bool haveTilt = false;
    float tilt = 0.0f;              // degrees, + clockwise
    float lastGravityTilt = 0.0f;
    uint64_t tiltAtMs = 0;
    float gyroAgreement = 0.0f;     // > 0: gyro z and gravity turn the same way with sign -1
    bool rumbleOn = false;
    bool rumbleDirty = false;
};


// The steering angle in the screen plane. Gravity alone (atan2 of the screen x/y components) jumps
// with every bump; the gyroscope's rate about the screen's z axis is smooth but drifts. Blend them as
// a complementary filter with a 0.3 s time constant, like the Siri Remote's fused motion.
void UpdateTilt(Slot& slot, const PhoneState& state, uint64_t nowMs) {
    const float* a = state.accel;
    const float inPlane = std::sqrt(a[0] * a[0] + a[1] * a[1]);
    const float length = std::sqrt(inPlane * inPlane + a[2] * a[2]);
    if (length < 3.0f) return;
    const float gravityTilt = std::atan2(-a[0], a[1]) * 57.29578f;
    if (!slot.haveTilt || nowMs - slot.tiltAtMs > 250 || !state.hasGyro) {
        slot.tilt = gravityTilt;
        slot.lastGravityTilt = gravityTilt;
        slot.tiltAtMs = nowMs;
        slot.haveTilt = true;
        return;
    }
    const float dt = static_cast<float>(nowMs - slot.tiltAtMs) / 1000.0f;
    slot.tiltAtMs = nowMs;
    float gravityStep = gravityTilt - slot.lastGravityTilt;
    if (gravityStep > 180.0f) gravityStep -= 360.0f;
    if (gravityStep < -180.0f) gravityStep += 360.0f;
    slot.lastGravityTilt = gravityTilt;
    // Clockwise is negative about z (z out of the screen) under the right-hand rule; learn it anyway.
    const float gyroStep = -state.gyro[2] * dt;
    if (std::fabs(gyroStep) > 0.5f && std::fabs(gravityStep) > 0.5f) {
        slot.gyroAgreement = std::clamp(slot.gyroAgreement + (gyroStep * gravityStep > 0 ? 1.0f : -1.0f), -20.0f, 20.0f);
    }
    const float sign = slot.gyroAgreement < -5.0f ? -1.0f : 1.0f;
    // Trust gravity less when the screen faces up or down (its x/y components are then mostly noise).
    const float tau = 0.3f / std::max(0.2f, inPlane / length);
    const float k = tau / (tau + dt);
    float predicted = slot.tilt + sign * gyroStep;
    float error = gravityTilt - predicted;
    if (error > 180.0f) error -= 360.0f;
    if (error < -180.0f) error += 360.0f;
    // Keep it within one turn: a phone rolled right round must not stay a full circle off, which
    // the game would read as the wheel held at full lock.
    slot.tilt = std::remainder(predicted + (1.0f - k) * error, 360.0f);
}

bool SameSecret(const std::string& a, const std::string& b) {
    if (a.size() != b.size() || a.empty()) return false;
    unsigned diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff |= static_cast<unsigned>(a[i] ^ b[i]);
    return diff == 0;
}
} // namespace

struct Hub::Impl {
    mutable std::mutex mutex;
    Slot slots[4];                 // by Wii Remote channel; 0 is never used by a phone
    bool gameController[4] = {};
    std::string token;
    uint64_t tokenExpiresMs = 0;
    bool pairingOpen = false;
    bool everOpened = false;
    uint32_t nextConnection = 1;

    void NewTokenLocked(uint64_t nowMs) {
        uint8_t bytes[16];
        RandomBytes(bytes, sizeof(bytes));
        token = HexEncode(bytes, sizeof(bytes));
        tokenExpiresMs = nowMs + kTokenLifeMs;
    }
    bool SlotLiveLocked(const Slot& slot, uint64_t nowMs) const {
        return slot.used && (slot.connected || nowMs - slot.lastDisconnectMs <= kSessionLifeMs);
    }
    bool PresentLocked(const Slot& slot, uint64_t nowMs) const {
        return slot.used && slot.connected && nowMs - slot.lastFrameMs <= kStaleMs;
    }
};

Hub::Hub() : m(new Impl) {}

Hub& Hub::Instance() {
    static Hub* hub = new Hub;  // never destroyed: the server thread may outlive static destruction
    return *hub;
}

void Hub::OpenPairing(uint64_t nowMs) {
    std::lock_guard<std::mutex> lock(m->mutex);
    m->pairingOpen = true;
    m->everOpened = true;
    m->NewTokenLocked(nowMs);
}
void Hub::ClosePairing() {
    std::lock_guard<std::mutex> lock(m->mutex);
    m->pairingOpen = false;
}
bool Hub::PairingOpen() const {
    std::lock_guard<std::mutex> lock(m->mutex);
    return m->pairingOpen;
}
bool Hub::EverOpened() const {
    std::lock_guard<std::mutex> lock(m->mutex);
    return m->everOpened;
}

std::string Hub::Token(uint64_t nowMs) {
    std::lock_guard<std::mutex> lock(m->mutex);
    if (m->token.empty() || nowMs > m->tokenExpiresMs) m->NewTokenLocked(nowMs);
    return m->token;
}

Join Hub::Connect(const std::string& token, const std::string& session, uint64_t nowMs) {
    std::lock_guard<std::mutex> lock(m->mutex);
    Join join;
    if (!session.empty()) {
        for (int chan = 1; chan <= kMaxPhones; ++chan) {
            Slot& slot = m->slots[chan];
            if (m->SlotLiveLocked(slot, nowMs) && SameSecret(slot.session, session)) {
                slot.connection = m->nextConnection++;
                slot.connected = true;
                slot.lastFrameMs = nowMs;
                slot.state = {};
                slot.haveGravity = false;
                join.ok = true;
                join.player = chan + 1;
                join.session = slot.session;
                join.connection = slot.connection;
                return join;
            }
        }
    }
    const bool tokenOk = !m->token.empty() && nowMs <= m->tokenExpiresMs && SameSecret(m->token, token);
    if (!tokenOk) {
        join.reason = session.empty() ? "pairing code expired, scan the QR code again" : "session expired, scan the QR code again";
        return join;
    }
    for (int chan = 1; chan <= kMaxPhones; ++chan) {
        Slot& slot = m->slots[chan];
        if (m->SlotLiveLocked(slot, nowMs) || m->gameController[chan]) continue;
        slot = {};
        uint8_t bytes[16];
        RandomBytes(bytes, sizeof(bytes));
        slot.used = true;
        slot.connected = true;
        slot.session = HexEncode(bytes, sizeof(bytes));
        slot.connection = m->nextConnection++;
        slot.lastFrameMs = nowMs;
        m->tokenExpiresMs = nowMs + kTokenLifeMs;  // used: valid for two more minutes
        join.ok = true;
        join.player = chan + 1;
        join.session = slot.session;
        join.connection = slot.connection;
        return join;
    }
    join.reason = "all player slots are taken";
    return join;
}

void Hub::Disconnect(int player, uint32_t connection, uint64_t nowMs) {
    std::lock_guard<std::mutex> lock(m->mutex);
    if (player < 2 || player > 4) return;
    Slot& slot = m->slots[player - 1];
    if (!slot.used || slot.connection != connection) return;
    slot.connected = false;
    slot.lastDisconnectMs = nowMs;
    slot.state = {};
    slot.shakeUntilMs = 0;
    slot.rumbleOn = false;
    slot.rumbleDirty = false;
}

bool Hub::IsCurrent(int player, uint32_t connection) const {
    std::lock_guard<std::mutex> lock(m->mutex);
    if (player < 2 || player > 4) return false;
    const Slot& slot = m->slots[player - 1];
    return slot.used && slot.connected && slot.connection == connection;
}

bool Hub::OnMessage(int player, uint32_t connection, const char* text, size_t size, uint64_t nowMs) {
    PhoneState state;
    const MessageType type = ParseMessage(text, size, state);
    if (type == MessageType::Bad) return false;
    std::lock_guard<std::mutex> lock(m->mutex);
    if (player < 2 || player > 4) return false;
    Slot& slot = m->slots[player - 1];
    if (!slot.used || !slot.connected || slot.connection != connection) return false;
    slot.lastFrameMs = nowMs;
    if (type == MessageType::Shake) {
        slot.shakeUntilMs = nowMs + kShakeHoldMs;
    } else if (type == MessageType::State) {
        slot.state = state;
        if (state.hasAccel) {
            if (!slot.haveGravity) {
                std::copy(state.accel, state.accel + 3, slot.gravity);
                slot.haveGravity = true;
            }
            for (int i = 0; i < 3; ++i) slot.gravity[i] += (state.accel[i] - slot.gravity[i]) * kGravityFollow;
            const float lx = state.accel[0] - slot.gravity[0];
            const float ly = state.accel[1] - slot.gravity[1];
            const float lz = state.accel[2] - slot.gravity[2];
            if (lx * lx + ly * ly + lz * lz > kShakeThreshold * kShakeThreshold) {
                slot.shakeUntilMs = nowMs + kShakeHoldMs;
            }
        }
        if (state.hasAccel) UpdateTilt(slot, state, nowMs);
    }
    return true;
}

bool Hub::TakeRumble(int player, bool& on) {
    std::lock_guard<std::mutex> lock(m->mutex);
    if (player < 2 || player > 4) return false;
    Slot& slot = m->slots[player - 1];
    if (!slot.rumbleDirty) return false;
    slot.rumbleDirty = false;
    on = slot.rumbleOn;
    return true;
}

void Hub::NoteGameController(uint32_t channel, bool present) {
    if (channel >= 4) return;
    std::lock_guard<std::mutex> lock(m->mutex);
    m->gameController[channel] = present;
}

void Hub::SetRumble(uint32_t channel, bool on) {
    if (channel < 1 || channel > 3) return;
    std::lock_guard<std::mutex> lock(m->mutex);
    Slot& slot = m->slots[channel];
    if (!slot.used || slot.rumbleOn == on) return;
    slot.rumbleOn = on;
    slot.rumbleDirty = true;
}

bool Hub::Present(uint32_t channel, uint64_t nowMs) const {
    if (channel < 1 || channel > 3) return false;
    std::lock_guard<std::mutex> lock(m->mutex);
    return m->PresentLocked(m->slots[channel], nowMs);
}

bool Hub::Read(uint32_t channel, uint64_t nowMs, PhoneInput& input) {
    input = {};
    if (channel < 1 || channel > 3) return false;
    std::lock_guard<std::mutex> lock(m->mutex);
    const Slot& slot = m->slots[channel];
    if (!m->PresentLocked(slot, nowMs)) return false;
    input.buttons = slot.state.buttons;
    input.shake = nowMs < slot.shakeUntilMs;
    if (slot.haveTilt) input.tiltDegrees = std::clamp(slot.tilt, -90.0f, 90.0f);
    return true;
}

std::vector<PhoneInfo> Hub::Phones(uint64_t nowMs) const {
    std::lock_guard<std::mutex> lock(m->mutex);
    std::vector<PhoneInfo> phones;
    for (int chan = 1; chan <= kMaxPhones; ++chan) {
        const Slot& slot = m->slots[chan];
        if (m->SlotLiveLocked(slot, nowMs)) phones.push_back({chan + 1, m->PresentLocked(slot, nowMs)});
    }
    return phones;
}

int Hub::ConnectedCount(uint64_t nowMs) const {
    std::lock_guard<std::mutex> lock(m->mutex);
    int count = 0;
    for (int chan = 1; chan <= kMaxPhones; ++chan) count += m->PresentLocked(m->slots[chan], nowMs) ? 1 : 0;
    return count;
}

void Hub::ResetForTest() {
    std::lock_guard<std::mutex> lock(m->mutex);
    for (Slot& slot : m->slots) slot = {};
    for (bool& b : m->gameController) b = false;
    m->token.clear();
    m->tokenExpiresMs = 0;
    m->pairingOpen = false;
    m->everOpened = false;
}

} // namespace PhoneRemote
