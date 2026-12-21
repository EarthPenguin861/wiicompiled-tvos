// Standalone harness for the plain-HTTP half of the phone server (TLS needs mbed TLS, built only in the app):
//   c++ -std=c++20 -pthread -DMKW_PHONE_SERVER_TEST -DMKW_PHONE_NO_TLS -Iruntime/include runtime/tests/phone_server_tests.cpp runtime/src/phone_remote.cpp runtime/src/platform/tvos/phone_server_tvos.cpp -o phone_server_tests
//   python3 runtime/tests/phone_server_client.py ./phone_server_tests
// The harness starts the server, opens pairing and prints "PORT <n>" and "TOKEN <t>", then once a second prints what
// the game thread would read for channels 1..3.
#include "phone_remote.h"
#include "platform/phone_server.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

int main(int argc, char** argv) {
    if (argc > 1) PhoneServer::SetPagePath(argv[1]);
    PhoneRemote::Hub& hub = PhoneRemote::Hub::Instance();
    hub.OpenPairing(PhoneRemote::NowMs());
    PhoneServer::Start();
    for (int i = 0; i < 50 && PhoneServer::HttpPort() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    std::printf("PORT %d\nTOKEN %s\nURL %s\n", PhoneServer::HttpPort(), hub.Token(PhoneRemote::NowMs()).c_str(),
                PhoneServer::PairingUrl("x").c_str());
    std::fflush(stdout);
    bool rumbled = false;
    for (int tick = 0; tick < 400; ++tick) {  // 40 s at most; the client kills us earlier
        const uint64_t now = PhoneRemote::NowMs();
        for (uint32_t chan = 1; chan <= 3; ++chan) {
            PhoneRemote::PhoneInput in;
            if (hub.Read(chan, now, in)) {
                std::printf("CH%u buttons=%u shake=%d tilt=%.1f\n", chan, in.buttons, in.shake ? 1 : 0, in.tiltDegrees);
                if (!rumbled) { hub.SetRumble(chan, true); rumbled = true; }
            }
        }
        std::fflush(stdout);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return 0;
}
