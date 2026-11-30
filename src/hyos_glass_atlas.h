// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>

namespace hyperapple {

struct HyosGlassProfile;

// References always belong to the mapped Impeller engine and use its deleter.
struct HyosSharedRef {
    void* object = nullptr;
    void* control = nullptr;
};

struct HyosAtlasSize {
    long width = 0;
    long height = 0;

    bool operator==(const HyosAtlasSize&) const = default;
};

struct HyosAtlasRect {
    long x = 0;
    long y = 0;
    HyosAtlasSize size;
};

struct HyosAtlasLayout {
    HyosAtlasSize texture;
    std::array<HyosAtlasRect, 32> levels;
    unsigned levelCount = 0;
    bool horizontalStrip = false;
};

struct HyosGlassAtlas {
    HyosSharedRef texture;
    HyosAtlasLayout layout;
};

// The encoder records one fullscreen Compute13Tap draw into the supplied Impeller pass.
// The source is a borrowed engine reference. The pass owns the GPU resources it binds.
using HyosEncodeDownsample = bool (*)(void* userData, const void* context, void* pass,
                                      const HyosSharedRef& source, HyosAtlasSize output);

struct HyosAtlasApi {
    void (*release)(void* control) = nullptr;
    void (*retain)(HyosSharedRef* destination, const HyosSharedRef* source) = nullptr;
    void (*createBlitPass)(HyosSharedRef* result, void* commandBuffer) = nullptr;
    const void* vulkanCreateBlitPass = nullptr;
    const void* vulkanCopy = nullptr;
    const void* vulkanBlitEncode = nullptr;
    bool (*vulkanMakeShaderReadable)(void* pass, const HyosSharedRef* texture) = nullptr;
    bool (*validateVulkanTexture)(const void* texture) = nullptr;
    const void* createOffscreenTarget = nullptr;
    const void* createCachedTarget = nullptr;
    void (*makeSubpass)(void* result, const void* context, const char* label,
                        std::size_t labelLength, long width, long height, unsigned format,
                        const HyosSharedRef* commandBuffer, const void* callback) = nullptr;
    void (*destroyRenderTarget)(void* target) = nullptr;
    bool (*blitCopy)(void* pass, HyosSharedRef* source, HyosSharedRef* destination, void* sourceRect,
                     long destinationX, long destinationY, const char* label, std::size_t labelLength,
                     unsigned targetMip) = nullptr;

    explicit operator bool() const { return makeSubpass != nullptr; }
};

HyosAtlasApi resolveHyosAtlasApi(const HyosGlassProfile& profile);
HyosAtlasLayout makeHyosAtlasLayout(HyosAtlasSize size, unsigned maximumLod);

// The input is the original capture at native mip zero. Its format is retained.
// On success the caller owns atlas.texture.control and releases it through api.release.
// The GPU operations use only this native command buffer and leave source texels unchanged.
HyosGlassAtlas buildHyosGlassAtlas(const HyosAtlasApi& api, const void* context,
                                  const HyosSharedRef& commandBuffer, const HyosSharedRef& source,
                                  unsigned maximumLod, HyosEncodeDownsample encode, void* userData);

} // namespace hyperapple
