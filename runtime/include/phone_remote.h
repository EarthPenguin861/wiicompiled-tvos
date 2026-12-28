#pragma once

// A phone as a Wii Remote (Apple TV app side). The phone opens a web page served by the app over the
// LAN and streams buttons and accelerometer samples over a WebSocket (protocol: see the comment block
// on Hub below). This header is the platform-neutral half: HTTP/WebSocket/JSON parsing and the table
// of paired phones. The socket server (src/platform/tvos/phone_server_tvos.cpp) feeds it; the game
// thread reads it through VirtualRemote.

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace PhoneRemote {

// ---- Encoding helpers ------------------------------------------------------------------------

void Sha1(const uint8_t* data, size_t size, uint8_t out[20]);
std::string Base64(const uint8_t* data, size_t size);
// Sec-WebSocket-Accept for a client's Sec-WebSocket-Key.
std::string WebSocketAccept(const std::string& clientKey);
std::string UrlDecode(const std::string& text);
std::string HexEncode(const uint8_t* data, size_t size);
// Cryptographically random bytes (arc4random_buf / getentropy / /dev/urandom).
void RandomBytes(uint8_t* out, size_t size);

// ---- HTTP ------------------------------------------------------------------------------------

struct HttpRequest {
    std::string method;
    std::string path;                           // without the query string
    std::map<std::string, std::string> query;   // percent-decoded
    std::map<std::string, std::string> headers; // names lower-cased, values trimmed
};
enum class HttpParse { Incomplete, Ok, Bad };
constexpr size_t kMaxHttpHeaderBytes = 8192;
// Parses a request head from the start of `data`; on Ok `consumed` is the head's length.
HttpParse ParseHttpRequest(const char* data, size_t size, HttpRequest& request, size_t& consumed);
bool IsWebSocketUpgrade(const HttpRequest& request);

// ---- WebSocket (RFC 6455, server side) --------------------------------------------------------

enum : uint8_t { kWsText = 1, kWsBinary = 2, kWsClose = 8, kWsPing = 9, kWsPong = 10 };
struct WsMessage {
    uint8_t opcode = 0;
    std::string payload;
};
constexpr size_t kMaxWsMessage = 16 * 1024;
// Incremental decoder of client (masked) frames; reassembles fragmented text/binary messages.
class WsReader {
public:
    void Feed(const uint8_t* data, size_t size);
    enum class Result { NeedMore, Message, Error };
    Result Next(WsMessage& message);
private:
    std::string m_buffer;
    std::string m_fragments;
    uint8_t m_fragmentOpcode = 0;
    bool m_error = false;
};
// One unmasked server frame.
std::string WsEncode(uint8_t opcode, const std::string& payload);

// ---- Messages ---------------------------------------------------------------------------------

struct PhoneState {
    uint32_t seq = 0;
    uint32_t buttons = 0;    // kBtn* bits
    float accel[3] = {};     // m/s^2 including gravity, x right, y up, z out of the screen
    float gyro[3] = {};
    bool hasAccel = false;
    bool hasGyro = false;
};
enum class MessageType { Bad, State, Shake, Other };
MessageType ParseMessage(const char* text, size_t size, PhoneState& state);

enum Button : uint32_t {
    kBtnLeft = 1u << 0, kBtnRight = 1u << 1, kBtnUp = 1u << 2, kBtnDown = 1u << 3,
    kBtnOne = 1u << 4, kBtnTwo = 1u << 5, kBtnA = 1u << 6, kBtnB = 1u << 7,
    kBtnPlus = 1u << 8, kBtnMinus = 1u << 9, kBtnHome = 1u << 10,
    kBtnAll = (1u << 11) - 1,
};

std::string HelloJson(int player, const std::string& session);
std::string ErrorJson(const std::string& reason);
std::string RumbleJson(bool on);
std::string PlayerJson(int player);

// ---- The table of paired phones -----------------------------------------------------------------

// Phones take Wii Remote channels 1..3 (players 2..4); channel 0 belongs to the Siri Remote.
constexpr int kMaxPhones = 3;
constexpr uint64_t kTokenLifeMs = 2 * 60 * 1000;      // after opening the pairing screen, or after its last use
constexpr uint64_t kSessionLifeMs = 10 * 60 * 1000;   // a dropped phone keeps its slot this long
constexpr uint64_t kStaleMs = 3000;                   // without frames the buttons are released

// What the game thread reads for one phone.
struct PhoneInput {
    uint32_t buttons = 0;
    bool shake = false;
    float tiltDegrees = 0.0f;  // + clockwise (right end down): gyroscope, corrected toward gravity
};

struct PhoneInfo {
    int player = 0;        // 2..4
    bool connected = false;
};

struct Join {
    bool ok = false;
    int player = 0;        // 1-based Wii Remote number
    std::string session;
    std::string reason;    // when !ok
    uint32_t connection = 0;
};

class Hub {
public:
    static Hub& Instance();

    // The pairing screen. Opening it enables the server (for the rest of the app session) and
    // makes a fresh token; Close() only hides the screen (the token keeps working for its life).
    void OpenPairing(uint64_t nowMs);
    void ClosePairing();
    bool PairingOpen() const;
    bool EverOpened() const;
    // The token to show; makes a new one when the last has expired.
    std::string Token(uint64_t nowMs);

    // Server thread. `token` and `session` come from the query of /ws.
    Join Connect(const std::string& token, const std::string& session, uint64_t nowMs);
    void Disconnect(int player, uint32_t connection, uint64_t nowMs);
    // False once another connection took over the slot.
    bool IsCurrent(int player, uint32_t connection) const;
    // Feeds one text message from the phone. False for a message that is not valid.
    bool OnMessage(int player, uint32_t connection, const char* text, size_t size, uint64_t nowMs);
    // True when the phone should now be told to start or stop vibrating (consumes the request).
    bool TakeRumble(int player, bool& on);

    // Game thread.
    void NoteGameController(uint32_t channel, bool present);   // a pad or real remote holds this channel
    void SetRumble(uint32_t channel, bool on);
    bool Present(uint32_t channel, uint64_t nowMs) const;
    bool Read(uint32_t channel, uint64_t nowMs, PhoneInput& input);

    // UI.
    std::vector<PhoneInfo> Phones(uint64_t nowMs) const;
    int ConnectedCount(uint64_t nowMs) const;

    // For tests: forgets everything.
    void ResetForTest();

private:
    Hub();
    struct Impl;
    Impl* m;
};

// Milliseconds on a monotonic clock.
uint64_t NowMs();

} // namespace PhoneRemote
