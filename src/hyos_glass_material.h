// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "glass_hooks.h"

namespace hyperapple {

using HyosPltHook = int (*)(void* base, const char* symbol, void* replacement, void** original);

void installHyosGlassMaterial(std::uint32_t clarity, GlassHookBackend backend, HyosPltHook pltHook);

} // namespace hyperapple
