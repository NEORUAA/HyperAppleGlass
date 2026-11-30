// SPDX-License-Identifier: Apache-2.0
#include "hyos_glass_atlas.h"
#include "hyos_glass_profile.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <utility>

namespace hyperapple {
namespace {

constexpr long kMaxTextureDimension = 8192;
constexpr std::size_t kContentContextAllocator = 0x68;
constexpr std::size_t kAllocatorCreateOffscreenSlot = 0x10;
constexpr std::size_t kTextureValidSlot = 0x20;
constexpr std::size_t kTextureFormat = 0x18;
constexpr std::size_t kTextureSize = 0x20;
constexpr std::size_t kTextureMipCount = 0x30;
constexpr std::size_t kTextureSamples = 0x3c;
constexpr std::size_t kCommandCreateBlitSlot = 0x28;
constexpr std::size_t kBlitEncodeSlot = 0x28;
constexpr std::size_t kBlitShaderReadableSlot = 0x18;
constexpr std::size_t kBlitCopySlot = 0x38;
constexpr std::size_t kStatusHasTarget = 0x100;
constexpr std::size_t kStatusTarget = 0x18;
constexpr std::size_t kTargetResolveTexture = 0x10;
constexpr std::size_t kTargetHasColor = 0x38;
constexpr char kAtlasLabel[] = "Glasmio mip atlas";

template<typename T>
T read(const void* object, std::size_t offset = 0) {
    T value;
    std::memcpy(&value, static_cast<const std::byte*>(object) + offset, sizeof(T));
    return value;
}

const void* method(const void* object, std::size_t slot) {
    const auto* table = object ? read<const void*>(object) : nullptr;
    return table ? read<const void*>(table, slot) : nullptr;
}

bool validSize(HyosAtlasSize size) {
    return size.width > 0 && size.height > 0 &&
           size.width <= kMaxTextureDimension && size.height <= kMaxTextureDimension;
}

struct OwnedReference {
    explicit OwnedReference(const HyosAtlasApi& api) : api(api) {}
    ~OwnedReference() { api.release(value.control); }
    OwnedReference(const OwnedReference&) = delete;
    OwnedReference& operator=(const OwnedReference&) = delete;

    HyosSharedRef take() { return std::exchange(value, {}); }
    const HyosAtlasApi& api;
    HyosSharedRef value;
};

struct SourceRect {
    long left = 0;
    long top = 0;
    long right;
    long bottom;
    bool engaged = true;
};

struct RenderTargetStorage {
    alignas(8) std::array<std::byte, 0xe8> bytes;
};

// The same single-sample device-private color attachment as MakeSubpassWithFormat.
// Reuse the renderer's target pool, without recording a clear pass for the atlas.
using CreateTarget = RenderTargetStorage (*)(void* allocator, const void* context, long width,
                                             long height, int mipLevels, const char* label,
                                             std::size_t labelLength, const void* colorAttachment,
                                             const void* stencilAttachment,
                                             const HyosSharedRef* color, const HyosSharedRef* resolve,
                                             unsigned gamut, bool depth, int alignment, unsigned format);

// std::_fl::function's stock subpass call accesses only [function+0x20], then the
// callable's virtual operator() at +0x30. The stock call is synchronous and borrows both.
struct SubpassCall {
    using Invoke = bool (*)(const SubpassCall*, const void*, void*);
    struct Table {
        std::array<void*, 6> unused{};
        Invoke invoke;
    };
    struct Function {
        alignas(16) std::array<std::byte, 32> storage{};
        const SubpassCall* target;
    };

    static bool invoke(const SubpassCall* call, const void* context, void* pass) {
        call->encoded = call->encode(call->userData, context, pass, *call->source, call->output);
        // The Vulkan constructor begins the render pass before invoking us.
        // Let MakeSubpass close it on every path and propagate failure separately.
        return true;
    }

    inline static const Table table{{}, invoke};
    const Table* vptr = &table;
    HyosEncodeDownsample encode;
    void* userData;
    const HyosSharedRef* source;
    HyosAtlasSize output;
    mutable bool encoded = false;
};

static_assert(sizeof(HyosSharedRef) == 16);
static_assert(offsetof(SourceRect, engaged) == 0x20);
static_assert(offsetof(SubpassCall::Table, invoke) == 0x30);
static_assert(offsetof(SubpassCall::Function, target) == 0x20);

bool compatibleTexture(const HyosAtlasApi& api, const HyosSharedRef& texture,
                       unsigned format, HyosAtlasSize size) {
    return texture.control &&
        method(texture.object, kTextureValidSlot) ==
            reinterpret_cast<const void*>(api.validateVulkanTexture) &&
        api.validateVulkanTexture(texture.object) &&
        read<HyosAtlasSize>(texture.object, kTextureSize) == size &&
        read<std::uint8_t>(texture.object, kTextureFormat) == format &&
        read<std::uint8_t>(texture.object, kTextureSamples) == 1 &&
        read<std::uint64_t>(texture.object, kTextureMipCount) == 1;
}

bool retainTargetTexture(const HyosAtlasApi& api, void* target, unsigned format,
                         HyosAtlasSize size, HyosSharedRef& output) {
    if (read<std::uint8_t>(target, kTargetHasColor) == 1) {
        const auto resolve = read<HyosSharedRef>(target, kTargetResolveTexture);
        const auto texture = resolve.object ? resolve : read<HyosSharedRef>(target);
        if (compatibleTexture(api, texture, format, size)) {
            api.retain(&output, &texture);
        }
    }
    api.destroyRenderTarget(target);
    return output.object != nullptr;
}

bool allocateAtlas(const HyosAtlasApi& api, const void* context, unsigned format,
                   HyosAtlasSize size, HyosSharedRef& output) {
    const auto* nativeContext = read<const void*>(context);
    auto* allocator = read<void*>(context, kContentContextAllocator);
    const auto* address = method(allocator, kAllocatorCreateOffscreenSlot);
    if (!nativeContext || !address ||
        (address != api.createCachedTarget && address != api.createOffscreenTarget)) {
        return false;
    }
    constexpr std::array<std::uint32_t, 7> colorAttachment{1, 2, 1};
    alignas(8) const std::array<std::byte, 0x20> noStencil{};
    const HyosSharedRef empty;
    const auto create = reinterpret_cast<CreateTarget>(const_cast<void*>(address));
    auto target = create(allocator, nativeContext, size.width, size.height, 1, kAtlasLabel,
                         sizeof(kAtlasLabel) - 1, colorAttachment.data(), noStencil.data(),
                         &empty, &empty, 0, true, 0, format);
    return retainTargetTexture(api, target.bytes.data(), format, size, output);
}

bool makeTarget(const HyosAtlasApi& api, const void* context, const HyosSharedRef& commandBuffer,
                unsigned format, HyosAtlasSize size, const HyosSharedRef& source,
                HyosEncodeDownsample encode, void* userData, HyosSharedRef& output) {
    const SubpassCall call{.encode = encode, .userData = userData, .source = &source, .output = size};
    const SubpassCall::Function function{.target = &call};
    alignas(16) std::array<std::byte, 0x108> result{};
    api.makeSubpass(result.data(), context, kAtlasLabel, sizeof(kAtlasLabel) - 1,
                    size.width, size.height, format, &commandBuffer, &function);
    if (read<std::uint8_t>(result.data(), kStatusHasTarget) != 1) {
        return false;
    }
    auto* target = result.data() + kStatusTarget;
    if (!call.encoded) {
        api.destroyRenderTarget(target);
        return false;
    }
    return retainTargetTexture(api, target, format, size, output);
}

bool recordCopy(const HyosAtlasApi& api, void* pass, const HyosSharedRef& source,
                const HyosSharedRef& destination, HyosAtlasRect rect) {
    OwnedReference sourceRef(api);
    OwnedReference destinationRef(api);
    api.retain(&sourceRef.value, &source);
    api.retain(&destinationRef.value, &destination);
    SourceRect extent{.right = rect.size.width, .bottom = rect.size.height};
    return api.blitCopy(pass, &sourceRef.value, &destinationRef.value, &extent,
                        rect.x, rect.y, kAtlasLabel, sizeof(kAtlasLabel) - 1, 0);
}

} // namespace

HyosAtlasApi resolveHyosAtlasApi(const HyosGlassProfile& profile) {
    HyosAtlasApi api;
    api.release = reinterpret_cast<decltype(api.release)>(profile.at(HyosSite::ReleaseReference));
    api.retain = reinterpret_cast<decltype(api.retain)>(profile.at(HyosSite::TextureCopy));
    api.createBlitPass = reinterpret_cast<decltype(api.createBlitPass)>(profile.at(HyosSite::CreateBlitPass));
    api.vulkanCreateBlitPass = profile.at(HyosSite::VulkanCreateBlitPass);
    api.vulkanCopy = profile.at(HyosSite::VulkanCopy);
    api.vulkanBlitEncode = profile.at(HyosSite::VulkanEncodeBlits);
    api.vulkanMakeShaderReadable =
        reinterpret_cast<decltype(api.vulkanMakeShaderReadable)>(profile.at(HyosSite::VulkanShaderReadable));
    api.validateVulkanTexture =
        reinterpret_cast<decltype(api.validateVulkanTexture)>(profile.at(HyosSite::VulkanTextureValidate));
    api.createOffscreenTarget = profile.at(HyosSite::CreateOffscreenTarget);
    api.createCachedTarget = profile.at(HyosSite::CreateCachedTarget);
    api.makeSubpass = reinterpret_cast<decltype(api.makeSubpass)>(profile.at(HyosSite::MakeSubpassWithFormat));
    api.destroyRenderTarget = reinterpret_cast<decltype(api.destroyRenderTarget)>(profile.at(HyosSite::RenderTargetDestroy));
    api.blitCopy = reinterpret_cast<decltype(api.blitCopy)>(profile.at(HyosSite::BlitPassAddCopy));
    if (!api.release || !api.retain || !api.createBlitPass || !api.vulkanCreateBlitPass ||
        !api.vulkanCopy || !api.vulkanBlitEncode || !api.vulkanMakeShaderReadable ||
        !api.validateVulkanTexture || !api.createOffscreenTarget || !api.createCachedTarget ||
        !api.makeSubpass || !api.destroyRenderTarget || !api.blitCopy) {
        return {};
    }
    return api;
}

HyosAtlasLayout makeHyosAtlasLayout(HyosAtlasSize size, unsigned maximumLod) {
    if (!validSize(size)) {
        return {};
    }
    HyosAtlasLayout layout{};
    layout.texture = size;
    layout.levels[0].size = size;
    layout.levelCount = 1;
    if (maximumLod == 0 || size == HyosAtlasSize{1, 1}) {
        return layout;
    }

    layout.horizontalStrip = size.width >= size.height;
    auto previous = size;
    for (unsigned level = 1; level <= maximumLod && previous != HyosAtlasSize{1, 1}; ++level) {
        const HyosAtlasSize next{std::max(previous.width / 2, 1L), std::max(previous.height / 2, 1L)};
        const long x = layout.horizontalStrip ? size.width - (size.width >> (level - 1)) : size.width;
        const long y = layout.horizontalStrip ? size.height : size.height - (size.height >> (level - 1));
        layout.levels[level] = {x, y, next};
        layout.texture.width = std::max(layout.texture.width, x + next.width);
        layout.texture.height = std::max(layout.texture.height, y + next.height);
        ++layout.levelCount;
        previous = next;
    }
    return validSize(layout.texture) ? layout : HyosAtlasLayout{};
}

HyosGlassAtlas buildHyosGlassAtlas(const HyosAtlasApi& api, const void* context,
                                  const HyosSharedRef& commandBuffer, const HyosSharedRef& source,
                                  unsigned maximumLod, HyosEncodeDownsample encode, void* userData) {
    if (!api || !context || !commandBuffer.object || !commandBuffer.control || !source.object || !source.control ||
        method(commandBuffer.object, kCommandCreateBlitSlot) != api.vulkanCreateBlitPass ||
        method(source.object, kTextureValidSlot) != reinterpret_cast<const void*>(api.validateVulkanTexture) ||
        !api.validateVulkanTexture(source.object) ||
        read<std::uint8_t>(source.object, kTextureSamples) != 1) {
        return {};
    }
    const auto layout = makeHyosAtlasLayout(read<HyosAtlasSize>(source.object, kTextureSize), maximumLod);
    if (layout.levelCount == 0) {
        return {};
    }
    OwnedReference atlas(api);
    if (layout.levelCount == 1) {
        api.retain(&atlas.value, &source);
        return {atlas.take(), layout};
    }
    if (!encode) {
        return {};
    }

    const auto format = read<std::uint8_t>(source.object, kTextureFormat);
    if (format == 0 || !allocateAtlas(api, context, format, layout.texture, atlas.value) ||
        atlas.value.object == source.object) {
        return {};
    }
    OwnedReference blit(api);
    api.createBlitPass(&blit.value, commandBuffer.object);
    if (method(blit.value.object, kBlitCopySlot) != api.vulkanCopy ||
        method(blit.value.object, kBlitEncodeSlot) != api.vulkanBlitEncode ||
        method(blit.value.object, kBlitShaderReadableSlot) !=
            reinterpret_cast<const void*>(api.vulkanMakeShaderReadable)) {
        return {};
    }

    OwnedReference previous(api);
    api.retain(&previous.value, &source);
    for (unsigned level = 1; level < layout.levelCount; ++level) {
        const auto& rect = layout.levels[level];
        OwnedReference output(api);
        if (!makeTarget(api, context, commandBuffer, format, rect.size, previous.value,
                        encode, userData, output.value) ||
            output.value.object == previous.value.object || output.value.object == atlas.value.object) {
            return {};
        }
        if (level > 1 && !recordCopy(api, blit.value.object, previous.value, atlas.value,
                                     layout.levels[level - 1])) {
            return {};
        }
        std::swap(previous.value, output.value);
    }
    const auto& lastLevel = layout.levels[layout.levelCount - 1];
    if (!recordCopy(api, blit.value.object, previous.value, atlas.value, lastLevel)) {
        return {};
    }
    // The Vulkan copy leaves its input in transfer-src. Restore the shared scene
    // capture for subsequent OEM consumers, even if the copy reported a failure.
    const auto copied = recordCopy(api, blit.value.object, source, atlas.value, layout.levels[0]);
    const auto sourceRestored = api.vulkanMakeShaderReadable(blit.value.object, &source);
    // The copy's destination barrier changes its layout without making transfer writes visible.
    if (!copied || !sourceRestored ||
        !api.vulkanMakeShaderReadable(blit.value.object, &atlas.value) ||
        !reinterpret_cast<bool (*)(void*)>(const_cast<void*>(api.vulkanBlitEncode))(blit.value.object)) {
        return {};
    }
    return {atlas.take(), layout};
}

} // namespace hyperapple
