// The LAN server for the phone remote (see platform/phone_server.h and phone_remote.h).
//
// Threads: one accept thread per listener (HTTPS, plain HTTP) and one short-lived thread per connection (at
// most kMaxConnections). Nothing here runs on the game thread or takes a lock the game thread holds for long;
// the game only touches PhoneRemote::Hub, whose mutex is held for microseconds.
//
// TLS is mbed TLS (already linked for the Wii network HLE). The self-signed ECDSA P-256 certificate is made
// on first use and kept in Library/Caches/WiiCompiled so a phone's "continue anyway" choice survives launches.

#include "platform/apple_target.h"

#if MKW_HOST_TVOS || defined(MKW_PHONE_SERVER_TEST)

#include "platform/phone_server.h"
#include "phone_remote.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#if !defined(MKW_PHONE_NO_TLS)
#include <mbedtls/build_info.h>
#include <mbedtls/bignum.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecp.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/oid.h>
#include <mbedtls/pk.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#if defined(MBEDTLS_PSA_CRYPTO_C)
#include <psa/crypto.h>
#endif
#endif

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

namespace PhoneServer {
namespace {

using PhoneRemote::Hub;
using PhoneRemote::NowMs;

constexpr int kFirstHttpsPort = 8790;
constexpr int kFirstHttpPort = 8791;
constexpr int kMaxConnections = 8;
constexpr uint64_t kHandshakeMs = 8000;
constexpr uint64_t kRequestMs = 5000;
#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;  // Apple: SO_NOSIGPIPE is set on every socket instead
#endif
constexpr int kPollSliceMs = 30;  // how often a WebSocket thread looks for rumble requests and silence

std::atomic<int> g_httpsPort{0};
std::atomic<int> g_httpPort{0};
std::atomic<bool> g_tlsAvailable{false};
std::atomic<int> g_connections{0};
std::once_flag g_started;
std::atomic<bool> g_running{false};
std::mutex g_pathMutex;
std::string g_pagePath;

// ---- Local address ---------------------------------------------------------------------------

std::string FindLocalAddress() {
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return {};
    std::string best;
    int bestScore = -1;
    for (ifaddrs* it = list; it != nullptr; it = it->ifa_next) {
        if (it->ifa_addr == nullptr || it->ifa_addr->sa_family != AF_INET) continue;
        if ((it->ifa_flags & IFF_UP) == 0 || (it->ifa_flags & IFF_LOOPBACK) != 0) continue;
        const auto* sin = reinterpret_cast<const sockaddr_in*>(it->ifa_addr);
        const uint32_t ip = ntohl(sin->sin_addr.s_addr);
        if ((ip >> 16) == 0xA9FE) continue;  // 169.254.x.x: no DHCP lease
        const std::string name = it->ifa_name != nullptr ? it->ifa_name : "";
        int score = 1;
        if (name == "en0") score = 4;
        else if (name.compare(0, 2, "en") == 0) score = 3;
        else if (name.compare(0, 4, "utun") == 0 || name.compare(0, 4, "awdl") == 0 || name.compare(0, 3, "llw") == 0) continue;
        if (score > bestScore) {
            char text[INET_ADDRSTRLEN] = {};
            inet_ntop(AF_INET, &sin->sin_addr, text, sizeof(text));
            best = text;
            bestScore = score;
        }
    }
    freeifaddrs(list);
    return best;
}

// ---- Connections -----------------------------------------------------------------------------

// A byte stream with timeouts: plain TCP, or TLS over it.
class Stream {
public:
    virtual ~Stream() = default;
    enum : int { kTimeout = -2, kClosed = 0, kError = -1 };
    // > 0 bytes read; kTimeout when nothing arrived within the socket's receive timeout.
    virtual int Read(uint8_t* data, size_t size) = 0;
    virtual bool WriteAll(const void* data, size_t size, uint64_t deadlineMs) = 0;
};

class PlainStream : public Stream {
public:
    explicit PlainStream(int fd) : m_fd(fd) {}
    int Read(uint8_t* data, size_t size) override {
        const ssize_t n = ::recv(m_fd, data, size, 0);
        if (n > 0) return static_cast<int>(n);
        if (n == 0) return kClosed;
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return kTimeout;
        return kError;
    }
    bool WriteAll(const void* data, size_t size, uint64_t deadlineMs) override {
        const uint8_t* p = static_cast<const uint8_t*>(data);
        while (size > 0) {
            const ssize_t n = ::send(m_fd, p, size, kSendFlags);
            if (n > 0) {
                p += n;
                size -= static_cast<size_t>(n);
            } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                if (NowMs() > deadlineMs) return false;
            } else {
                return false;
            }
        }
        return true;
    }

private:
    int m_fd;
};

#if !defined(MKW_PHONE_NO_TLS)

// One RNG and one certificate for all connections. ctr_drbg is not thread safe, so every use goes through a lock.
struct TlsShared {
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_pk_context key;
    mbedtls_x509_crt cert;
    mbedtls_ssl_config conf;
    std::mutex rngMutex;
    bool ok = false;
};
TlsShared* g_tls = nullptr;

int LockedRandom(void*, unsigned char* out, size_t size) {
    std::lock_guard<std::mutex> lock(g_tls->rngMutex);
    return mbedtls_ctr_drbg_random(&g_tls->drbg, out, size);
}

std::string CacheDirectory() {
    const char* home = std::getenv("HOME");
    if (home == nullptr || *home == '\0') return {};
    std::string dir = std::string(home) + "/Library";
    mkdir(dir.c_str(), 0700);
    dir += "/Caches";
    mkdir(dir.c_str(), 0700);
    dir += "/WiiCompiled";
    mkdir(dir.c_str(), 0700);
    return dir;
}

bool ReadFile(const std::string& path, std::vector<unsigned char>& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !out.empty() && out.size() < 8192;
}

void WriteFile(const std::string& path, const unsigned char* data, size_t size, mode_t mode) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0) return;
    size_t done = 0;
    while (done < size) {
        const ssize_t n = ::write(fd, data + done, size - done);
        if (n <= 0) break;
        done += static_cast<size_t>(n);
    }
    ::close(fd);
}

// A new P-256 key as a SEC1 ECPrivateKey DER (version, private scalar, curve OID, public point), built from the
// raw numbers so that only long-stable mbed TLS calls are needed.
bool MakeSec1Key(std::vector<unsigned char>& der) {
    mbedtls_ecp_keypair pair;
    mbedtls_ecp_group group;
    mbedtls_mpi scalar;
    mbedtls_ecp_point point;
    mbedtls_ecp_keypair_init(&pair);
    mbedtls_ecp_group_init(&group);
    mbedtls_mpi_init(&scalar);
    mbedtls_ecp_point_init(&point);
    unsigned char priv[32], pub[65];
    size_t pubLength = 0;
    bool ok = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, &pair, LockedRandom, nullptr) == 0 &&
              mbedtls_ecp_export(&pair, &group, &scalar, &point) == 0 &&
              mbedtls_mpi_write_binary(&scalar, priv, sizeof(priv)) == 0 &&
              mbedtls_ecp_point_write_binary(&group, &point, MBEDTLS_ECP_PF_UNCOMPRESSED, &pubLength, pub, sizeof(pub)) == 0 &&
              pubLength == sizeof(pub);
    if (ok) {
        static const unsigned char kHead[] = {0x30, 0x77, 0x02, 0x01, 0x01, 0x04, 0x20};
        static const unsigned char kCurve[] = {0xA0, 0x0A, 0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07,
                                               0xA1, 0x44, 0x03, 0x42, 0x00};
        der.assign(kHead, kHead + sizeof(kHead));
        der.insert(der.end(), priv, priv + sizeof(priv));
        der.insert(der.end(), kCurve, kCurve + sizeof(kCurve));
        der.insert(der.end(), pub, pub + sizeof(pub));
    }
    mbedtls_ecp_point_free(&point);
    mbedtls_mpi_free(&scalar);
    mbedtls_ecp_group_free(&group);
    mbedtls_ecp_keypair_free(&pair);
    return ok;
}

// Makes a fresh key and certificate (valid one year, SAN = the TV's address and localhost) into `tls`.
bool GenerateIdentity(TlsShared& tls, const std::string& address, std::vector<unsigned char>& certDer,
                      std::vector<unsigned char>& keyDer) {
    if (!MakeSec1Key(keyDer)) return false;
    mbedtls_pk_free(&tls.key);
    mbedtls_pk_init(&tls.key);
    if (mbedtls_pk_parse_key(&tls.key, keyDer.data(), keyDer.size(), nullptr, 0, LockedRandom, nullptr) != 0) return false;

    mbedtls_x509write_cert crt;
    mbedtls_x509write_crt_init(&crt);
    bool ok = false;
    do {
        const std::time_t now = std::time(nullptr);
        char from[16] = {}, to[16] = {};
        const std::time_t start = now - 24 * 3600, end = now + 365 * 24 * 3600;
        std::tm tmFrom{}, tmTo{};
        gmtime_r(&start, &tmFrom);
        gmtime_r(&end, &tmTo);
        std::strftime(from, sizeof(from), "%Y%m%d%H%M%S", &tmFrom);
        std::strftime(to, sizeof(to), "%Y%m%d%H%M%S", &tmTo);
        unsigned char serial[8];
        LockedRandom(nullptr, serial, sizeof(serial));
        serial[0] &= 0x7F;
        serial[0] |= 0x01;

        mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
        mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
        mbedtls_x509write_crt_set_subject_key(&crt, &tls.key);
        mbedtls_x509write_crt_set_issuer_key(&crt, &tls.key);
        if (mbedtls_x509write_crt_set_subject_name(&crt, "CN=WiiCompiled phone remote,O=WiiCompiled") != 0) break;
        if (mbedtls_x509write_crt_set_issuer_name(&crt, "CN=WiiCompiled phone remote,O=WiiCompiled") != 0) break;
        if (mbedtls_x509write_crt_set_serial_raw(&crt, serial, sizeof(serial)) != 0) break;
        if (mbedtls_x509write_crt_set_validity(&crt, from, to) != 0) break;
        if (mbedtls_x509write_crt_set_basic_constraints(&crt, 0, -1) != 0) break;
        if (mbedtls_x509write_crt_set_key_usage(&crt, MBEDTLS_X509_KU_DIGITAL_SIGNATURE) != 0) break;
        mbedtls_asn1_sequence serverAuth{};
        serverAuth.buf.tag = MBEDTLS_ASN1_OID;
        serverAuth.buf.p = reinterpret_cast<unsigned char*>(const_cast<char*>(MBEDTLS_OID_SERVER_AUTH));
        serverAuth.buf.len = sizeof(MBEDTLS_OID_SERVER_AUTH) - 1;
        serverAuth.next = nullptr;
        if (mbedtls_x509write_crt_set_ext_key_usage(&crt, &serverAuth) != 0) break;
        // Subject alternative names are best effort: without them the phone's warning also says "name mismatch".
        in_addr ip{};
        unsigned char localhostName[] = "localhost";
        mbedtls_x509_san_list dns{}, ipEntry{};
        dns.node.type = MBEDTLS_X509_SAN_DNS_NAME;
        dns.node.san.unstructured_name.p = localhostName;
        dns.node.san.unstructured_name.len = sizeof(localhostName) - 1;
        dns.next = nullptr;
        const mbedtls_x509_san_list* sans = &dns;
        if (inet_pton(AF_INET, address.c_str(), &ip) == 1) {
            ipEntry.node.type = MBEDTLS_X509_SAN_IP_ADDRESS;
            ipEntry.node.san.unstructured_name.p = reinterpret_cast<unsigned char*>(&ip);
            ipEntry.node.san.unstructured_name.len = 4;
            ipEntry.next = &dns;
            sans = &ipEntry;
        }
        mbedtls_x509write_crt_set_subject_alternative_name(&crt, sans);
        std::vector<unsigned char> buffer(2048);
        const int length = mbedtls_x509write_crt_der(&crt, buffer.data(), buffer.size(), LockedRandom, nullptr);
        if (length <= 0) break;
        certDer.assign(buffer.end() - length, buffer.end());
        ok = true;
    } while (false);
    mbedtls_x509write_crt_free(&crt);
    return ok;
}

bool LoadIdentity(TlsShared& tls, const std::string& address) {
    const std::string dir = CacheDirectory();
    const std::string certPath = dir + "/phone_remote_cert.der", keyPath = dir + "/phone_remote_key.der",
                      ipPath = dir + "/phone_remote_ip.txt";
    std::vector<unsigned char> certDer, keyDer, ipText;
    bool loaded = false;
    struct stat info {};
    if (!dir.empty() && ReadFile(certPath, certDer) && ReadFile(keyPath, keyDer) && ReadFile(ipPath, ipText) &&
        std::string(ipText.begin(), ipText.end()) == address && stat(certPath.c_str(), &info) == 0 &&
        std::time(nullptr) - info.st_mtime < 300 * 24 * 3600) {
        mbedtls_pk_free(&tls.key);
        mbedtls_pk_init(&tls.key);
        loaded = mbedtls_pk_parse_key(&tls.key, keyDer.data(), keyDer.size(), nullptr, 0, LockedRandom, nullptr) == 0 &&
                 mbedtls_x509_crt_parse_der(&tls.cert, certDer.data(), certDer.size()) == 0;
        if (!loaded) {
            mbedtls_x509_crt_free(&tls.cert);
            mbedtls_x509_crt_init(&tls.cert);
        }
    }
    if (!loaded) {
        if (!GenerateIdentity(tls, address, certDer, keyDer)) return false;
        if (mbedtls_x509_crt_parse_der(&tls.cert, certDer.data(), certDer.size()) != 0) return false;
        if (!dir.empty()) {
            WriteFile(certPath, certDer.data(), certDer.size(), 0600);
            WriteFile(keyPath, keyDer.data(), keyDer.size(), 0600);
            WriteFile(ipPath, reinterpret_cast<const unsigned char*>(address.data()), address.size(), 0600);
        }
    }
    return mbedtls_ssl_conf_own_cert(&tls.conf, &tls.cert, &tls.key) == 0;
}

bool InitTls(const std::string& address) {
    auto* tls = new TlsShared;  // lives for the whole process: connection threads may still be using it
    mbedtls_entropy_init(&tls->entropy);
    mbedtls_ctr_drbg_init(&tls->drbg);
    mbedtls_pk_init(&tls->key);
    mbedtls_x509_crt_init(&tls->cert);
    mbedtls_ssl_config_init(&tls->conf);
    g_tls = tls;
#if defined(MBEDTLS_PSA_CRYPTO_C)
    if (psa_crypto_init() != PSA_SUCCESS) return false;
#endif
    static const char kPersonalisation[] = "mkw-phone-remote";
    if (mbedtls_ctr_drbg_seed(&tls->drbg, mbedtls_entropy_func, &tls->entropy,
                              reinterpret_cast<const unsigned char*>(kPersonalisation), sizeof(kPersonalisation) - 1) != 0) {
        return false;
    }
    if (mbedtls_ssl_config_defaults(&tls->conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        return false;
    }
    mbedtls_ssl_conf_rng(&tls->conf, LockedRandom, nullptr);
    mbedtls_ssl_conf_min_tls_version(&tls->conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&tls->conf, MBEDTLS_SSL_VERSION_TLS1_2);  // what every phone browser offers
    mbedtls_ssl_conf_authmode(&tls->conf, MBEDTLS_SSL_VERIFY_NONE);
    if (!LoadIdentity(*tls, address)) return false;
    tls->ok = true;
    return true;
}

class TlsStream : public Stream {
public:
    explicit TlsStream(int fd) : m_fd(fd) {
        mbedtls_ssl_init(&m_ssl);
        if (mbedtls_ssl_setup(&m_ssl, &g_tls->conf) == 0) {
            m_ready = true;
            mbedtls_ssl_set_bio(&m_ssl, this, &TlsStream::Send, &TlsStream::Recv, nullptr);
        }
    }
    ~TlsStream() override {
        if (m_ready) mbedtls_ssl_close_notify(&m_ssl);
        mbedtls_ssl_free(&m_ssl);
    }
    bool Handshake(uint64_t deadlineMs) {
        while (m_ready) {
            const int ret = mbedtls_ssl_handshake(&m_ssl);
            if (ret == 0) return true;
            if ((ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) || NowMs() > deadlineMs) return false;
        }
        return false;
    }
    int Read(uint8_t* data, size_t size) override {
        const int ret = mbedtls_ssl_read(&m_ssl, data, size);
        if (ret > 0) return ret;
        if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) return kTimeout;
        if (ret == 0 || ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return kClosed;
        return kError;
    }
    bool WriteAll(const void* data, size_t size, uint64_t deadlineMs) override {
        const uint8_t* p = static_cast<const uint8_t*>(data);
        while (size > 0) {
            const int ret = mbedtls_ssl_write(&m_ssl, p, size);
            if (ret > 0) {
                p += ret;
                size -= static_cast<size_t>(ret);
            } else if ((ret == MBEDTLS_ERR_SSL_WANT_WRITE || ret == MBEDTLS_ERR_SSL_WANT_READ) && NowMs() <= deadlineMs) {
                continue;
            } else {
                return false;
            }
        }
        return true;
    }

private:
    mbedtls_ssl_context m_ssl;
    int m_fd;
    bool m_ready = false;

    static int Send(void* context, const unsigned char* data, size_t size) {
        const ssize_t n = ::send(static_cast<TlsStream*>(context)->m_fd, data, size, kSendFlags);
        if (n >= 0) return static_cast<int>(n);
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? MBEDTLS_ERR_SSL_WANT_WRITE
                                                                        : MBEDTLS_ERR_NET_SEND_FAILED;
    }
    static int Recv(void* context, unsigned char* data, size_t size) {
        const ssize_t n = ::recv(static_cast<TlsStream*>(context)->m_fd, data, size, 0);
        if (n > 0) return static_cast<int>(n);
        if (n == 0) return 0;  // end of stream: mbedtls reports it as a closed connection
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? MBEDTLS_ERR_SSL_WANT_READ
                                                                       : MBEDTLS_ERR_NET_RECV_FAILED;
    }
};

#endif  // !MKW_PHONE_NO_TLS

// ---- The page --------------------------------------------------------------------------------

std::string PagePath() {
    {
        std::lock_guard<std::mutex> lock(g_pathMutex);
        if (!g_pagePath.empty()) return g_pagePath;
    }
    if (const char* env = std::getenv("MKW_PHONE_PAGE")) return env;
#if defined(__APPLE__)
    char buffer[2048];
    uint32_t size = sizeof(buffer);
    if (_NSGetExecutablePath(buffer, &size) == 0) {
        std::string path = buffer;
        const size_t slash = path.rfind('/');
        if (slash != std::string::npos) return path.substr(0, slash) + "/phone_remote/index.html";
    }
#endif
    return "phone_remote/index.html";
}

bool LoadPage(std::string& out) {
    std::ifstream in(PagePath(), std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !out.empty() && out.size() < (1u << 20);
}

bool SendResponse(Stream& stream, int code, const char* reason, const char* type, const std::string& body, bool isHead = false) {
    std::ostringstream head;
    head << "HTTP/1.1 " << code << ' ' << reason << "\r\nContent-Type: " << type << "\r\nContent-Length: " << body.size()
         << "\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\n"
            "Connection: close\r\n\r\n";
    const std::string text = head.str() + (isHead ? std::string() : body);
    return stream.WriteAll(text.data(), text.size(), NowMs() + 3000);
}

// ---- One connection ----------------------------------------------------------------------------

bool SameOrigin(const PhoneRemote::HttpRequest& request) {
    const auto origin = request.headers.find("origin");
    if (origin == request.headers.end()) return true;  // not a browser page (or an old one)
    const auto host = request.headers.find("host");
    if (host == request.headers.end()) return false;
    const size_t scheme = origin->second.find("://");
    return scheme != std::string::npos && origin->second.substr(scheme + 3) == host->second;
}

void RunWebSocket(Stream& stream, const PhoneRemote::HttpRequest& request, std::vector<uint8_t>& pending) {
    const auto query = [&](const char* key) {
        const auto it = request.query.find(key);
        return it == request.query.end() ? std::string() : it->second;
    };
    const std::string accept = PhoneRemote::WebSocketAccept(request.headers.at("sec-websocket-key"));
    const std::string upgrade = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                                "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
    if (!stream.WriteAll(upgrade.data(), upgrade.size(), NowMs() + 3000)) return;
    const auto send = [&](uint8_t opcode, const std::string& payload) {
        const std::string frame = PhoneRemote::WsEncode(opcode, payload);
        return stream.WriteAll(frame.data(), frame.size(), NowMs() + 2000);
    };

    Hub& hub = Hub::Instance();
    const PhoneRemote::Join join = hub.Connect(query("t"), query("s"), NowMs());
    if (!join.ok) {
        send(PhoneRemote::kWsText, PhoneRemote::ErrorJson(join.reason));
        send(PhoneRemote::kWsClose, std::string("\x03\xE8", 2));
        return;
    }
    std::fprintf(stderr, "[phone] player %d connected\n", join.player);
    if (!send(PhoneRemote::kWsText, PhoneRemote::HelloJson(join.player, join.session))) {
        hub.Disconnect(join.player, join.connection, NowMs());
        return;
    }

    PhoneRemote::WsReader reader;
    reader.Feed(pending.data(), pending.size());
    uint64_t lastFrame = NowMs();
    int badMessages = 0;
    uint8_t buffer[2048];
    for (;;) {
        if (!hub.IsCurrent(join.player, join.connection)) {
            send(PhoneRemote::kWsClose, std::string("\x03\xE8", 2));
            return;  // another connection took the slot over
        }
        bool rumble = false;
        if (hub.TakeRumble(join.player, rumble) && !send(PhoneRemote::kWsText, PhoneRemote::RumbleJson(rumble))) break;
        PhoneRemote::WsMessage message;
        PhoneRemote::WsReader::Result result;
        while ((result = reader.Next(message)) == PhoneRemote::WsReader::Result::Message) {
            if (message.opcode == PhoneRemote::kWsText) {
                lastFrame = NowMs();
                if (hub.OnMessage(join.player, join.connection, message.payload.data(), message.payload.size(), lastFrame)) {
                    badMessages = 0;
                } else if (++badMessages > 20) {
                    send(PhoneRemote::kWsClose, std::string("\x03\xEA", 2));
                    hub.Disconnect(join.player, join.connection, NowMs());
                    return;
                }
            } else if (message.opcode == PhoneRemote::kWsPing) {
                send(PhoneRemote::kWsPong, message.payload);
            } else if (message.opcode == PhoneRemote::kWsClose) {
                send(PhoneRemote::kWsClose, message.payload.substr(0, 2));
                hub.Disconnect(join.player, join.connection, NowMs());
                std::fprintf(stderr, "[phone] player %d closed\n", join.player);
                return;
            }
        }
        if (result == PhoneRemote::WsReader::Result::Error) break;
        const int n = stream.Read(buffer, sizeof(buffer));
        if (n > 0) {
            reader.Feed(buffer, static_cast<size_t>(n));
        } else if (n != Stream::kTimeout) {
            break;  // closed or failed
        }
        if (NowMs() - lastFrame > PhoneRemote::kStaleMs) break;  // silent for three seconds
    }
    hub.Disconnect(join.player, join.connection, NowMs());
    std::fprintf(stderr, "[phone] player %d disconnected\n", join.player);
}

void HandleRequest(Stream& stream) {
    std::vector<uint8_t> received;
    PhoneRemote::HttpRequest request;
    size_t consumed = 0;
    const uint64_t deadline = NowMs() + kRequestMs;
    uint8_t buffer[2048];
    for (;;) {
        const PhoneRemote::HttpParse parsed =
            PhoneRemote::ParseHttpRequest(reinterpret_cast<const char*>(received.data()), received.size(), request, consumed);
        if (parsed == PhoneRemote::HttpParse::Ok) break;
        if (parsed == PhoneRemote::HttpParse::Bad) {
            SendResponse(stream, 400, "Bad Request", "text/plain", "bad request\n");
            return;
        }
        if (NowMs() > deadline) return;
        const int n = stream.Read(buffer, sizeof(buffer));
        if (n > 0) received.insert(received.end(), buffer, buffer + n);
        else if (n != Stream::kTimeout) return;
    }
    if (request.path == "/ws") {
        if (!PhoneRemote::IsWebSocketUpgrade(request) || !SameOrigin(request)) {
            SendResponse(stream, 400, "Bad Request", "text/plain", "websocket expected\n");
            return;
        }
        std::vector<uint8_t> pending(received.begin() + static_cast<ptrdiff_t>(consumed), received.end());
        RunWebSocket(stream, request, pending);
        return;
    }
    const bool head = request.method == "HEAD";
    if (request.method != "GET" && !head) {
        SendResponse(stream, 405, "Method Not Allowed", "text/plain", "GET only\n");
    } else if (request.path == "/") {
        std::string page;
        if (LoadPage(page)) SendResponse(stream, 200, "OK", "text/html; charset=utf-8", page, head);
        else SendResponse(stream, 503, "Service Unavailable", "text/plain", "phone page missing from the app\n", head);
    } else if (request.path == "/favicon.ico") {
        SendResponse(stream, 204, "No Content", "image/x-icon", "", true);
    } else {
        SendResponse(stream, 404, "Not Found", "text/plain", "not found\n", head);
    }
}

void ConfigureSocket(int fd) {
    const timeval receive{0, kPollSliceMs * 1000};
    const timeval send{2, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &receive, sizeof(receive));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send, sizeof(send));
    const int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#if defined(SO_NOSIGPIPE)
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
}

void HandleConnection(int fd, bool tls) {
    ConfigureSocket(fd);
    if (tls) {
#if !defined(MKW_PHONE_NO_TLS)
        TlsStream stream(fd);
        if (stream.Handshake(NowMs() + kHandshakeMs)) HandleRequest(stream);
#endif
    } else {
        PlainStream stream(fd);
        HandleRequest(stream);
    }
    ::shutdown(fd, SHUT_RDWR);
    ::close(fd);
    g_connections.fetch_sub(1);
}

int Listen(int firstPort, std::atomic<int>& chosen) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    for (int port = firstPort; port < firstPort + 8; port += 2) {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_ANY);
        address.sin_port = htons(static_cast<uint16_t>(port));
        if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 && ::listen(fd, 8) == 0) {
            chosen.store(port);
            return fd;
        }
    }
    ::close(fd);
    return -1;
}

void AcceptLoop(int firstPort, bool tls, std::atomic<int>& chosen) {
    for (;;) {
        const int listener = Listen(firstPort, chosen);
        if (listener < 0) {
            chosen.store(0);
            std::this_thread::sleep_for(std::chrono::seconds(2));  // no network yet, or the OS closed our sockets
            continue;
        }
        for (;;) {
            pollfd waiting{listener, POLLIN, 0};
            const int ready = ::poll(&waiting, 1, 1000);
            if (ready < 0 && errno != EINTR) break;
            if (ready <= 0) continue;
            if ((waiting.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) break;
            const int fd = ::accept(listener, nullptr, nullptr);
            if (fd < 0) {
                if (errno == EAGAIN || errno == EINTR || errno == ECONNABORTED) continue;
                break;  // listener gone (the app was suspended): make a new one
            }
            if (g_connections.fetch_add(1) >= kMaxConnections) {
                g_connections.fetch_sub(1);
                ::close(fd);
                continue;
            }
            try {
                std::thread(HandleConnection, fd, tls).detach();
            } catch (...) {
                g_connections.fetch_sub(1);
                ::close(fd);
            }
        }
        ::close(listener);
        chosen.store(0);
    }
}

} // namespace

void Start() {
    std::call_once(g_started, [] {
        bool tls = false;
#if !defined(MKW_PHONE_NO_TLS)
        // The certificate names the address the phone will type, so make it once the address is known.
        std::string address = FindLocalAddress();
        tls = InitTls(address.empty() ? "127.0.0.1" : address);
        if (!tls) std::fprintf(stderr, "[phone] TLS setup failed; plain HTTP only\n");
#endif
        g_tlsAvailable.store(tls);
        g_running.store(true);
        try {
            if (tls) std::thread(AcceptLoop, kFirstHttpsPort, true, std::ref(g_httpsPort)).detach();
            std::thread(AcceptLoop, kFirstHttpPort, false, std::ref(g_httpPort)).detach();
        } catch (...) {
            g_running.store(false);
        }
    });
}

bool Running() { return g_running.load(); }
std::string LocalAddress() { return FindLocalAddress(); }
int HttpsPort() { return g_httpsPort.load(); }
int HttpPort() { return g_httpPort.load(); }
bool TlsAvailable() { return g_tlsAvailable.load(); }

std::string HostText() {
    const std::string address = FindLocalAddress();
    const bool secure = TlsAvailable() && HttpsPort() != 0;
    const int port = secure ? HttpsPort() : HttpPort();
    if (address.empty() || port == 0) return {};
    return address + ":" + std::to_string(port);
}

std::string PairingUrl(const std::string& token) {
    const std::string host = HostText();
    if (host.empty()) return {};
    return std::string(TlsAvailable() && HttpsPort() != 0 ? "https://" : "http://") + host + "/?t=" + token;
}

void SetPagePath(const std::string& path) {
    std::lock_guard<std::mutex> lock(g_pathMutex);
    g_pagePath = path;
}

} // namespace PhoneServer

#endif
