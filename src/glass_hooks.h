#pragma once

#include <jni.h>
#include <cstdint>

namespace hyperapple {

enum class InstallResult { Skipped, Installed, Retained };

inline constexpr std::uint32_t kDefaultGlassClarity = 50;

constexpr float glassTintAdjustment(std::uint32_t clarity) {
    return (static_cast<float>(clarity) - kDefaultGlassClarity) / kDefaultGlassClarity;
}

struct GlassHookBackend {
    int (*hook)(void* target, void* replacement, void** original);
    int (*unhook)(void* target);
};

InstallResult installGlassMaterial(std::uint32_t clarity, GlassHookBackend backend = {}, JavaVM* vm = nullptr,
                                   bool systemUi = false, bool discoverWindows = false);
bool glassDiagnosticsEnabled();
bool windowBackdropDiscoverySupported();
void registerWindowBackdrop(std::uint64_t nodeId);
void unregisterWindowBackdrop(std::uint64_t nodeId);

} // namespace hyperapple
