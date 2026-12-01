#pragma once

#include "clarity_shm.h"

#include <jni.h>
#include <cstdint>

namespace hyperapple {

enum class InstallResult { Skipped, Installed, Retained };

inline constexpr float kDefaultGlassClarity = kDefaultClarityValue;

constexpr float glassTintAdjustment(float clarity) {
    return (clarity - kDefaultGlassClarity) / kDefaultGlassClarity;
}

struct GlassHookBackend {
    int (*hook)(void* target, void* replacement, void** original);
    int (*unhook)(void* target);
};

InstallResult installGlassMaterial(float clarity, GlassHookBackend backend = {}, JavaVM* vm = nullptr,
                                   bool systemUi = false, bool discoverWindows = false,
                                   const SharedClarityPage* sharedClarity = nullptr);
bool glassDiagnosticsEnabled();
bool windowBackdropDiscoverySupported();
void registerWindowBackdrop(std::uint64_t nodeId);
void unregisterWindowBackdrop(std::uint64_t nodeId);

} // namespace hyperapple
