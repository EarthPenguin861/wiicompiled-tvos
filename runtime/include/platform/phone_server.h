#pragma once

#include <string>

// The LAN server behind "Pair phone" (src/platform/tvos/phone_server_tvos.cpp): an HTTPS listener (self-signed
// certificate, generated on first use), a plain HTTP listener with the same page for phones that refuse the
// certificate (no motion sensors there), and the WebSocket the phone page talks to. It runs on its own threads
// and only talks to the game through PhoneRemote::Hub.
namespace PhoneServer {

// Starts the listeners; idempotent. Called when the pairing screen opens for the first time.
void Start();
bool Running();

// The address phones should use: "https://<ip>:<port>/?t=<token>", or "" without a network address.
std::string PairingUrl(const std::string& token);
// Plain text for the screen: "<ip>:<port>"; "" without a network address.
std::string HostText();
// The Apple TV's LAN IPv4 address as text, "" if there is none.
std::string LocalAddress();
int HttpsPort();  // 0 until listening
int HttpPort();
// Whether the HTTPS listener could start (a certificate and key were made); false when it fell back to HTTP only.
bool TlsAvailable();

// Where the phone page is read from; defaults to <app directory>/phone_remote/index.html (override: env MKW_PHONE_PAGE).
void SetPagePath(const std::string& path);

} // namespace PhoneServer
