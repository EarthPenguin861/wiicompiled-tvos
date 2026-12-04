// Audio DMA blocks delivered between the big steps of a race update.
//
// The 3 ms audio DMA blocks are delivered where the game thread waits: the scheduler's idle loop,
// the VI pacing wait and GX syncs. In a race on the Apple TV HD the game thread computes for about
// 34 ms per drawn frame with few such waits, so blocks come due in bunches, and every block after
// the first in a bunch waits in JoinMixWorker for the AX mix the one before it started: about
// 1-1.6 ms of the game thread per drawn frame in 2P 30 fps races (profile 2220, build 79).
//
// The wrappers below deliver one due block at the start of each kart's update, the effects
// update, the scene calc and the race model draw, where an AI interrupt could arrive on hardware
// too, so its mix runs on the other core while the game thread keeps going. A block is delivered
// only when that cannot make anything wait (Audio_HLE_PollBetweenUpdates: no mix in flight) and
// SoundThread's message queue has room: each block's callback queues one SoundThread frame, and
// SoundThread only runs once the game thread next blocks.
//
// MKW_AUDIO_UPDATE_PUMP=0 turns the delivery off (for A/B).

#include "abi_bridge.h"
#include "guest_abi/guest_region.h"
#include "guest_function_imports.h"
#include "hle_stubs.h"
#include "perf_stats.h"

#include <chrono>
#include <cstdlib>
#include <cstring>

namespace {

bool PumpEnabled() {
    static const bool enabled = [] {
        const char* value = std::getenv("MKW_AUDIO_UPDATE_PUMP");
        return value == nullptr || value[0] == '\0' || std::strcmp(value, "0") != 0;
    }();
    return enabled;
}

// The wrapped update and draw functions all run on the game thread.
void PumpAudio() {
    using Clock = std::chrono::steady_clock;
    static Clock::time_point nextCheck{};
    if (!PumpEnabled()) {
        return;
    }
    // Blocks are 3 ms apart; checking at most every 1 ms keeps the cost to a clock read on most
    // of the ~50 calls per drawn frame.
    const Clock::time_point now = Clock::now();
    if (now < nextCheck) {
        return;
    }
    nextCheck = now + std::chrono::milliseconds(1);
    if (const int delivered = Audio_HLE_PollBetweenUpdates(); delivered > 0) {
        PerfStats::AddCount(PerfStats::Counter::AudioUpdatePump, static_cast<uint64_t>(delivered));
    }
}

} // namespace

// Kart::Player::Update2 (each kart)
extern "C" void KartPlayer_Update2_8058eebc(CpuContext* ctx) {
    PumpAudio();
    MKW_GUEST_NEXT(8058EEBC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8058EEBC, KartPlayer_Update2_8058eebc, "KartPlayer_Update2_8058eebc");

// Kart::Sub::Update (each kart)
extern "C" void KartSub_Update_80596480(CpuContext* ctx) {
    PumpAudio();
    MKW_GUEST_NEXT(80596480)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80596480, KartSub_Update_80596480, "KartSub_Update_80596480");

// Effects::Mgr::Update
extern "C" void EffectsMgr_Update_8067cb88(CpuContext* ctx) {
    PumpAudio();
    MKW_GUEST_NEXT(8067CB88)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8067CB88, EffectsMgr_Update_8067cb88, "EffectsMgr_Update_8067cb88");

// ScnMgr::CalcAll
extern "C" void ScnMgr_CalcAll_80564adc(CpuContext* ctx) {
    PumpAudio();
    MKW_GUEST_NEXT(80564ADC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80564ADC, ScnMgr_CalcAll_80564adc, "ScnMgr_CalcAll_80564adc");

// RendererRaceModels::DrawModels
extern "C" void RendererRaceModels_DrawModels_805b4368(CpuContext* ctx) {
    PumpAudio();
    MKW_GUEST_NEXT(805B4368)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805B4368, RendererRaceModels_DrawModels_805b4368,
                           "RendererRaceModels_DrawModels_805b4368");
