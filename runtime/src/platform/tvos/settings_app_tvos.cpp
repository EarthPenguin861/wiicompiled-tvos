// WiiCompiled's page in the Apple TV's Settings app (Settings > Apps > WiiCompiled).
//
// runtime/resources/tvos/Settings.bundle lists the options; tvOS stores what is chosen there in
// the app's preferences (NSUserDefaults, read here through CFPreferences). At launch, before
// anything reads the config, a value changed in the Settings app is applied to Config.toml; then
// every option is written back to the preferences so the page shows what the game really uses
// (including changes made in the in-game settings bar, and the per-device defaults).
//
// "Changed in the Settings app" = the value differs from the one this file last wrote (kept under
// "seen.<key>"), so an old value on the page never undoes a newer choice made in the game.

#include "platform/apple_target.h"

#if MKW_HOST_TVOS

#include "runtime_config.h"
#include "platform/host_device.h"
#include "platform/siri_remote.h"

#include <CoreFoundation/CoreFoundation.h>

#include <cstdio>
#include <cstdlib>
#include <optional>
#include <set>
#include <string>
#include <utility>

namespace RuntimeSettingsApp {
namespace {

CFStringRef MakeString(const std::string& text) {
    return CFStringCreateWithCString(kCFAllocatorDefault, text.c_str(), kCFStringEncodingUTF8);
}

// The page stores every value as a string (toggles use TrueValue "1" / FalseValue "0"); a number
// is accepted too, in case a value was ever stored as one.
std::optional<std::string> Read(const std::string& key) {
    const CFStringRef name = MakeString(key);
    if (name == nullptr) {
        return std::nullopt;
    }
    const CFPropertyListRef value = CFPreferencesCopyAppValue(name, kCFPreferencesCurrentApplication);
    CFRelease(name);
    if (value == nullptr) {
        return std::nullopt;
    }
    std::optional<std::string> result;
    if (CFGetTypeID(value) == CFStringGetTypeID()) {
        char buffer[64] = {};
        if (CFStringGetCString(static_cast<CFStringRef>(value), buffer, sizeof(buffer), kCFStringEncodingUTF8)) {
            result = buffer;
        }
    } else if (CFGetTypeID(value) == CFBooleanGetTypeID()) {
        result = CFBooleanGetValue(static_cast<CFBooleanRef>(value)) ? "1" : "0";
    } else if (CFGetTypeID(value) == CFNumberGetTypeID()) {
        double number = 0.0;
        if (CFNumberGetValue(static_cast<CFNumberRef>(value), kCFNumberDoubleType, &number)) {
            char buffer[32];
            std::snprintf(buffer, sizeof(buffer), "%g", number);
            result = buffer;
        }
    }
    CFRelease(value);
    return result;
}

void Write(const std::string& key, const std::string& text) {
    const CFStringRef name = MakeString(key);
    const CFStringRef value = MakeString(text);
    if (name != nullptr && value != nullptr) {
        CFPreferencesSetAppValue(name, value, kCFPreferencesCurrentApplication);
    }
    if (name != nullptr) CFRelease(name);
    if (value != nullptr) CFRelease(value);
}

std::string FormatScale(float scale) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%g", static_cast<double>(scale));
    return buffer;
}

// A value the user picked on the page since the last launch, or nothing.
std::optional<std::string> Changed(const std::string& key) {
    const auto value = Read(key);
    if (!value) {
        return std::nullopt;
    }
    const auto seen = Read("seen." + key);
    if (seen && *seen == *value) {
        return std::nullopt;
    }
    return value;
}

std::optional<bool> ParseBool(const std::string& text) {
    if (text == "1" || text == "true" || text == "YES") return true;
    if (text == "0" || text == "false" || text == "NO") return false;
    return std::nullopt;
}

// Keys whose choice could not be saved to Config.toml this launch: their page value and "seen"
// copy are left alone, so the choice is applied again next time instead of being lost.
std::set<std::string>& Unsaved() {
    static std::set<std::string> keys;
    return keys;
}

void ApplyBool(const char* key, std::optional<bool>& field, const char* section, const char* configKey) {
    if (const auto text = Changed(key)) {
        if (const auto value = ParseBool(*text)) {
            field = *value;
            if (!RuntimeConfigFile::WriteSetting(section, configKey, *value ? "true" : "false")) {
                Unsaved().insert(key);
            }
            std::fprintf(stderr, "[settings-app] %s = %s (chosen in the Settings app)\n", configKey,
                         *value ? "true" : "false");
        }
    }
}

} // namespace

void Sync(RuntimeUserConfig& config) noexcept {
    // Values chosen in the Settings app since the last launch.
    if (const auto text = Changed("resolution")) {
        const float scale = std::strtof(text->c_str(), nullptr);
        if (RuntimeConfigFile::IsSupportedResolutionMultiplier(scale)) {  // 0 = Auto
            config.resolutionMultiplier = scale;
            if (!RuntimeConfigFile::WriteSetting("video", "resolution_multiplier", FormatScale(scale))) {
                Unsaved().insert("resolution");
            }
            std::fprintf(stderr, "[settings-app] resolution_multiplier = %s (chosen in the Settings app)\n",
                         FormatScale(scale).c_str());
        }
    }
    ApplyBool("race_30fps", config.race30Fps, "video", "race_30fps");
    ApplyBool("shadows", config.shadows, "video", "shadows");
    ApplyBool("particles", config.particles, "video", "particles");
    if (const auto text = Changed("steering")) {
        const int level = std::atoi(text->c_str());
        if (level >= SiriRemote::kMinSteering && level <= SiriRemote::kMaxSteering) {
            config.siriRemoteSteering = level;
            if (!RuntimeConfigFile::WriteSetting("controller", "siri_remote_steering", std::to_string(level))) {
                Unsaved().insert("steering");
            }
            std::fprintf(stderr, "[settings-app] siri_remote_steering = %d (chosen in the Settings app)\n", level);
        }
    }
    Publish(config);
}

void Publish(const RuntimeUserConfig& config, const char* savedKey) noexcept {
    if (savedKey != nullptr) {
        Unsaved().erase(savedKey);
    }
    // Show what the game uses now, with the same per-device defaults the game falls back to.
    const bool slow = HostDevice::IsSlowAppleTv();
    const std::pair<const char*, std::string> current[] = {
        {"resolution",
         FormatScale(config.resolutionMultiplier.value_or(HostDevice::DefaultResolutionMultiplier()))},
        {"race_30fps", config.race30Fps.value_or(slow) ? "1" : "0"},
        {"shadows", config.shadows.value_or(!slow) ? "1" : "0"},
        {"particles", config.particles.value_or(!slow) ? "1" : "0"},
        {"steering", std::to_string(config.siriRemoteSteering.value_or(SiriRemote::kDefaultSteering))},
    };
    for (const auto& [key, value] : current) {
        // After a settings-bar change only that option is refreshed: another option chosen on the
        // page while the game was in the background stays pending for the next launch.
        if (Unsaved().count(key) != 0 || (savedKey != nullptr && std::string(savedKey) != key)) {
            continue;
        }
        Write(key, value);
        Write(std::string("seen.") + key, value);
    }
    CFPreferencesAppSynchronize(kCFPreferencesCurrentApplication);
}

} // namespace RuntimeSettingsApp

#endif // MKW_HOST_TVOS
