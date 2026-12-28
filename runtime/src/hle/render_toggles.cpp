// Optional cuts to the race renderer for slow hosts: the kart and object shadow models, and the
// drawing of particle effects (they are still simulated, so emitters keep their normal lifetimes;
// see MKW_SKIP_HIDDEN_PARTICLES below).
// Chosen in the settings bar ([video] shadows / particles). Both are off by default on the Apple TV
// HD, where they cost about 1.5 fps, and on for an Apple TV 4K (platform/host_device.h). MKW_NO_SHADOWS / MKW_NO_PARTICLES (1 or 0) override the setting.

#include "abi_bridge.h"
#include "guest_abi/guest_region.h"
#include "guest_function_imports.h"
#include "platform/apple_target.h"
#include "platform/host_device.h"
#include "render_toggles.h"
#include "runtime_config.h"

#include <atomic>
#include <cstdlib>

namespace {


bool Initial(const char* disableEnv, bool configured) {
    if (const char* value = std::getenv(disableEnv); value != nullptr && value[0] != '\0') {
        return value[0] == '0';
    }
    return configured;
}

std::atomic<bool>& Shadows() {
    static std::atomic<bool> enabled{
        Initial("MKW_NO_SHADOWS", RuntimeConfigFile::ShadowsEnabled(!HostDevice::IsSlowAppleTv()))};
    return enabled;
}

std::atomic<bool>& Particles() {
    static std::atomic<bool> enabled{
        Initial("MKW_NO_PARTICLES", RuntimeConfigFile::ParticlesEnabled(!HostDevice::IsSlowAppleTv()))};
    return enabled;
}

// MKW_SKIP_HIDDEN_PARTICLES=1: while particles are hidden, emitters also stop creating them. Off by
// default, because it is not proven neutral for gameplay. The effect library has its own random seeds
// (EffectSystem, one per emitter) and never calls the game's. But an emitter whose emission has ended
// stays alive until its last particle dies; without particles it is freed at once, so
// "is this effect still playing" turns false sooner. Course objects ask that (about 25 callers of
// HandleBase::GetPtr outside the effect code): most only to move the effect along, but the code
// beside the boss Wiggler (0x806CD994) picks the angle its path code (0x806F2490) turns by from it.
bool SkipHiddenParticles() {
    static const bool enabled = [] {
        const char* value = std::getenv("MKW_SKIP_HIDDEN_PARTICLES");
        return value != nullptr && value[0] != '\0' && value[0] != '0';
    }();
    return enabled;
}

} // namespace

namespace RenderToggles {

bool ShadowsEnabled() {
    return Shadows().load(std::memory_order_relaxed);
}

void SetShadowsEnabled(bool enabled) {
    Shadows().store(enabled, std::memory_order_relaxed);
    RuntimeConfigFile::SetShadowsEnabled(enabled);
}

bool ParticlesEnabled() {
    return Particles().load(std::memory_order_relaxed);
}

void SetParticlesEnabled(bool enabled) {
    Particles().store(enabled, std::memory_order_relaxed);
    RuntimeConfigFile::SetParticlesEnabled(enabled);
}

} // namespace RenderToggles

// ShadowModelsMgr::Draw
extern "C" void ShadowModelsMgr_Draw_805b8e70(CpuContext* ctx) {
    if (RenderToggles::ShadowsEnabled()) {
        MKW_GUEST_NEXT(805B8E70)(ctx);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x805B8E70, ShadowModelsMgr_Draw_805b8e70, "ShadowModelsMgr_Draw_805b8e70");

// ShadowModelsMgr::Draw2
extern "C" void ShadowModelsMgr_Draw2_805b8f40(CpuContext* ctx) {
    if (RenderToggles::ShadowsEnabled()) {
        MKW_GUEST_NEXT(805B8F40)(ctx);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x805B8F40, ShadowModelsMgr_Draw2_805b8f40, "ShadowModelsMgr_Draw2_805b8f40");

// nw4r::ef::EffectSystem::Draw
extern "C" void EffectSystem_Draw_800276c0(CpuContext* ctx) {
    if (RenderToggles::ParticlesEnabled()) {
        MKW_GUEST_NEXT(800276C0)(ctx);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x800276C0, EffectSystem_Draw_800276c0, "EffectSystem_Draw_800276c0");

// nw4r::ef::Emitter::Emission: works out how many particles are due and creates them. Emitter age and
// retirement are counted by its callers, so an emitter's own lifetime does not depend on it.
extern "C" void Emitter_Emission_80028e90(CpuContext* ctx) {
    if (!SkipHiddenParticles() || RenderToggles::ParticlesEnabled()) {
        MKW_GUEST_NEXT(80028E90)(ctx);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x80028E90, Emitter_Emission_80028e90, "Emitter_Emission_80028e90");
