// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

struct dl_phdr_info;

namespace hyperapple {

enum class HyosSite : std::uint8_t {
#define HYPERAPPLE_HYOS_SITE(name) name,
#include "hyos_glass_signatures.inc"
#undef HYPERAPPLE_HYOS_SITE
    Count,
};

enum class HyosBackdropAbi : std::uint8_t {
    Compact,
    Extended,
    SharedTexture, // Extended arguments plus a shared texture lease and a cache query flag.
};

struct HyosGlassProfile {
    std::array<std::uintptr_t, static_cast<std::size_t>(HyosSite::Count)> code{};
    const double* density = nullptr;

    std::uintptr_t address(HyosSite site) const { return code[static_cast<std::size_t>(site)]; }
    void* at(HyosSite site) const { return reinterpret_cast<void*>(address(site)); }
    void* at(HyosSite site, std::size_t verifiedBytes) const;
    const void* afterCall(HyosSite site, std::size_t instructionOffset) const;
    HyosBackdropAbi backdropAbi() const;
    explicit operator bool() const { return density != nullptr; }

private:
    std::uint8_t signatureSet_ = 0;
    friend HyosGlassProfile resolveHyosGlassProfile(const dl_phdr_info& image);
};

HyosGlassProfile resolveHyosGlassProfile(const dl_phdr_info& image);

} // namespace hyperapple
