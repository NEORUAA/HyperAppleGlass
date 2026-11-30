// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "glass_hooks.h"

#include <android/log.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstring>

namespace hyperapple {

// Both resolvers require at least this much readable code at a detour entry.
inline constexpr std::size_t kHookEntryBytes = 24;

struct InlineHook {
    void* target;
    void* replacement;
    void** original;
    std::array<std::byte, kHookEntryBytes> entry{};
    bool accepted = false;

    int install(GlassHookBackend backend) {
        std::memcpy(entry.data(), target, entry.size());
        *original = nullptr;
        const int status = backend.hook(target, replacement, original);
        accepted = status == 0;
        if (!accepted) {
            return status;
        }
        return *original && *original != target && *original != replacement && entryChanged() ? 0 : -EIO;
    }

    bool restore(GlassHookBackend backend) const {
        // A duplicate-target rejection can leave another module's patch intact.
        if (!accepted && !entryChanged()) {
            return true;
        }
        const int status = backend.unhook(target);
        if (!entryChanged()) {
            return true;
        }
        __android_log_print(ANDROID_LOG_WARN, "HyperAppleGlass", "Could not restore inline hook entry (%d)", status);
        return false;
    }

private:
    bool entryChanged() const {
        return std::memcmp(entry.data(), target, entry.size()) != 0;
    }
};

} // namespace hyperapple
