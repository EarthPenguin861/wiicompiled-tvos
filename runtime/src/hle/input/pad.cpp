#include "hle_stubs.h"
#include "memory.h"
#include "hle/controller_status_contract.h"
#include "input_bindings.h"
#include "motion_trick.h"
#include "platform/apple_target.h"
#if MKW_HOST_TVOS
#include "platform/siri_remote.h"
#include "phone_remote.h"
#endif

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <SDL3/SDL_gamepad.h>
#include <dolphin/pad.h>

namespace {

std::atomic<bool> g_rumbleEnabled{true};

bool NativeButtonHeld(SDL_Gamepad* gamepad, uint32_t nativeButton) {
    if (gamepad == nullptr || nativeButton == PAD_NATIVE_BUTTON_INVALID ||
        nativeButton >= SDL_GAMEPAD_BUTTON_COUNT) {
        return false;
    }
    return SDL_GetGamepadButton(gamepad, static_cast<SDL_GamepadButton>(nativeButton));
}

// A digital button bound to L or R has no analog travel of its own. On real
// hardware the click only engages at full depression, so report a full pull.
void FillTriggersHeldByButtons(PADStatus* statuses) {
    if (InputBindings::InputBlocked()) {
        return;
    }
    for (uint32_t port = 0; port < PAD_CHANMAX; ++port) {
        if (statuses[port].err != PAD_ERR_NONE) {
            continue;
        }
        const s32 index = PADGetIndexForPort(port);
        if (index < 0) {
            continue;
        }
        SDL_Gamepad* gamepad = PADGetSDLGamepadForIndex(static_cast<u32>(index));
        if (gamepad == nullptr) {
            continue;
        }
        const auto scan = [&](PADButtonMapping* mappings, u32 count) {
            if (mappings == nullptr) {
                return;
            }
            for (u32 i = 0; i < count; ++i) {
                const PADButtonMapping& mapping = mappings[i];
                if (mapping.padButton != PAD_TRIGGER_L && mapping.padButton != PAD_TRIGGER_R) {
                    continue;
                }
                if (!NativeButtonHeld(gamepad, mapping.nativeButton)) {
                    continue;
                }
                if (mapping.padButton == PAD_TRIGGER_L) {
                    statuses[port].triggerLeft = 255;
                } else {
                    statuses[port].triggerRight = 255;
                }
            }
        };
        u32 count = 0;
        scan(PADGetButtonMappings(port, &count), count);
        count = 0;
        scan(PADGetAltButtonMappings(port, &count), count);
    }
}

void WritePadStatus(uint32_t base, const PADStatus& status) {
    const auto guestStatus = PadStatusContract::Encode({
        status.button,
        status.stickX,
        status.stickY,
        status.substickX,
        status.substickY,
        status.triggerL,
        status.triggerR,
        status.analogA,
        status.analogB,
        status.err,
    });
    uint8_t* dst = Memory::GetPointer(base, guestStatus.size());
    std::memcpy(dst, guestStatus.data(), guestStatus.size());
}

} // namespace


#if MKW_HOST_TVOS
// Phones paired through "Pair phone" (phone_remote.h) drive the GameCube ports no controller or
// Siri Remote holds: hub channel N is port N (port 0 always belongs to a controller or the Siri
// Remote). The page is a Wii Remote held sideways, like a Wii Wheel:
//   race: tilt steers (the Siri Remote's sensitivity), 2 or A accelerate, 1 brakes, B drifts,
//         D-pad up/down uses the item (thrown forward/back), shake does a trick, + pauses
//   menus: D-pad moves, 2 or A confirm, 1 goes back, + pauses (tilt is ignored)
static void ApplyPhones(PADStatus* statuses) {
    using namespace PhoneRemote;
    Hub& hub = Hub::Instance();
    if (!hub.EverOpened()) {
        return; // no phone can be paired before "Pair phone" was opened
    }
    const uint64_t now = NowMs();
    const int stage = SiriRemote::RaceStageNow();
    const bool racing = stage >= 1 && stage <= 2;
    for (uint32_t port = 1; port < PAD_CHANMAX; ++port) {
        PADStatus& status = statuses[port];
        const bool held = status.err == PAD_ERR_NONE;
        hub.NoteGameController(port, held);
        PhoneInput in;
        if (held || !hub.Read(port, now, in)) {
            continue;
        }
        PADStatus out{};
        out.err = PAD_ERR_NONE;
        uint16_t b = 0;
        if (in.buttons & (kBtnTwo | kBtnA)) b |= PAD_BUTTON_A;
        if (in.buttons & kBtnOne) b |= PAD_BUTTON_B;
        if (in.buttons & kBtnPlus) b |= PAD_BUTTON_START;
        if (racing) {
            if (in.buttons & kBtnB) {
                b |= PAD_TRIGGER_R;
                out.triggerRight = 255;
            }
            if (in.buttons & (kBtnUp | kBtnDown)) {
                b |= PAD_TRIGGER_L;
                out.triggerLeft = 255;
                out.stickY = (in.buttons & kBtnUp) ? 100 : -100;
            }
            if (in.shake) b |= PAD_BUTTON_UP;
            const float lock = static_cast<float>(SiriRemote::SteeringLockDegrees(SiriRemote::Steering()));
            float tilt = in.tiltDegrees;
            constexpr float kDeadzone = 5.0f;
            tilt = tilt > kDeadzone ? tilt - kDeadzone : tilt < -kDeadzone ? tilt + kDeadzone : 0.0f;
            const float x = std::clamp(tilt / (lock - kDeadzone), -1.0f, 1.0f);
            out.stickX = static_cast<int8_t>(x * 127.0f);
        } else {
            if (in.buttons & kBtnLeft) b |= PAD_BUTTON_LEFT;
            if (in.buttons & kBtnRight) b |= PAD_BUTTON_RIGHT;
            if (in.buttons & kBtnUp) b |= PAD_BUTTON_UP;
            if (in.buttons & kBtnDown) b |= PAD_BUTTON_DOWN;
        }
        out.button = b;
        status = out;
    }
}
#endif

extern "C" bool PAD_HLE_RumbleEnabled()
{
    return g_rumbleEnabled.load(std::memory_order_relaxed);
}

extern "C" void PAD_HLE_SetRumbleEnabled(bool enabled)
{
    g_rumbleEnabled.store(enabled, std::memory_order_relaxed);
}

extern "C" uint32_t PAD__Init_HLE()
{
    return PADInit() ? 1u : 0u;
}
PPC_NATIVE_OVERRIDE(801AF2F0, PAD__Init_HLE, uint32_t, (), ());

// PADRead: gathers every GameCube pad source for the frame and writes the statuses to guest memory.
extern "C" uint32_t PAD__Read_HLE(uint32_t statusPtr)
{
    if (statusPtr == 0) {
        return 0;
    }

    PADStatus statuses[PAD_CHANMAX]{};
    uint32_t rumbleMask = PADRead(statuses);

    FillTriggersHeldByButtons(statuses);
    InputBindings::Apply(statuses);
#if MKW_HOST_TVOS
    // Held sideways during a race, the Siri Remote replaces port 1 (platform/siri_remote.h).
    SiriRemote::Apply(statuses);
    ApplyPhones(statuses);
#endif
    MotionTrick::Apply(statuses);

    // A real GameCube pad reports a pressed A or B with full analog travel as well; SDL gamepads
    // only give the digital press, so match what the Siri Remote path already reports.
    for (PADStatus& status : statuses) {
        if (status.err != PAD_ERR_NONE) {
            continue;
        }
        if ((status.button & PAD_BUTTON_A) != 0 && status.analogA == 0) {
            status.analogA = 255;
        }
        if ((status.button & PAD_BUTTON_B) != 0 && status.analogB == 0) {
            status.analogB = 255;
        }
    }

    try {
        for (uint32_t i = 0; i < PAD_CHANMAX; ++i) {
            WritePadStatus(statusPtr + static_cast<uint32_t>(i * PadStatusContract::kGuestStatusSize),
                           statuses[i]);
        }
    } catch (const Memory::AccessViolation&) {
        return 0;
    }

    return rumbleMask;
}
PPC_NATIVE_OVERRIDE(801AF44C, PAD__Read_HLE, uint32_t, (uint32_t statusPtr), (statusPtr));

extern "C" uint32_t PAD__Reset_HLE(uint32_t mask)
{
    return PADReset(mask) ? 1u : 0u;
}
PPC_NATIVE_OVERRIDE(801AF0DC, PAD__Reset_HLE, uint32_t, (uint32_t mask), (mask));

extern "C" uint32_t PAD__Recalibrate_HLE(uint32_t mask)
{
    return PADRecalibrate(mask) ? 1u : 0u;
}
PPC_NATIVE_OVERRIDE(801AF1E4, PAD__Recalibrate_HLE, uint32_t, (uint32_t mask), (mask));

extern "C" void PAD__ControlMotor_HLE(int32_t chan, uint32_t command)
{
    if (command == PAD_MOTOR_RUMBLE && !g_rumbleEnabled.load(std::memory_order_relaxed)) {
        command = PAD_MOTOR_STOP;
    }
    PADControlMotor(chan, command);
#if MKW_HOST_TVOS
    if (chan > 0) {
        PhoneRemote::Hub::Instance().SetRumble(static_cast<uint32_t>(chan), command == PAD_MOTOR_RUMBLE);
    }
#endif
}
PPC_NATIVE_OVERRIDE_VOID(801AF908, PAD__ControlMotor_HLE, (int32_t chan, uint32_t command), (chan, command));
