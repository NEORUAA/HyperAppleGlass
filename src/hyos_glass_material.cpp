// SPDX-License-Identifier: Apache-2.0
#include "hyos_glass_material.h"
#include "hyos_glass_atlas.h"
#include "hyos_glass_profile.h"
#include "hyos_shader_spirv.h"
#include "inline_hook.h"

#include <android/log.h>
#include <dlfcn.h>
#include <link.h>
#include <pthread.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <span>
#include <string_view>
#include <utility>

namespace hyperapple {
namespace {

constexpr char kLogTag[] = "HyperAppleGlass";
constexpr std::string_view kEngineName = "libhyper_os_flutter.so";
constexpr std::string_view kAppRuntimeName = "libhyper_os_app_public.so";
constexpr unsigned kDiagnosticSamples = 12;

// These fields are read by the verified stock draw and virtual accessors.
constexpr std::size_t kBoundsOffset = 0x28;
constexpr std::size_t kRefractTextureOffset = 0x138;
constexpr std::size_t kLegacyColorTextureOffset = 0x148;
constexpr std::size_t kTextureSizeOffset = 0x20;
constexpr std::size_t kTextureGetSizeSlot = 0x28;
constexpr std::size_t kRenderPassDrawSlot = 0x88;

struct Engine {
    void* render = nullptr;
    const void* renderPassDraw = nullptr;
    const void* renderPassVulkanDraw = nullptr;
    const void* textureGetSize = nullptr;
    void* legacyPipeline = nullptr;
    void* modernPipeline = nullptr;
    const void* registerFunction = nullptr;
    const void* getFunction = nullptr;
    const void* contextShaderLibrary = nullptr;
    const void* surfaceShaderLibrary = nullptr;
    const void* copyDescriptor = nullptr;
    const void* destroyDescriptor = nullptr;
    const void* addShaderStage = nullptr;
    const void* createPipelineHandle = nullptr;
    const void* waitForPipeline = nullptr;
    const void* destroyPipelineHandle = nullptr;
    const void* releaseReference = nullptr;
    const void* vulkanPipelineValid = nullptr;
    void* drawMaterial = nullptr;
    const void* findGlassFilter = nullptr;
    const void* buildGlassTint = nullptr;
    void* acquireGlass = nullptr;
    void* queryGlassCache = nullptr;
    void* tryGetGlassCache = nullptr;
    const void* acquireQueryReturn = nullptr;
    const void* materialQueryReturn = nullptr;
    const void* sharedQueryReturn = nullptr;
    void* setPipeline = nullptr;
    void* emplace = nullptr;
    void* legacyBindRefract = nullptr;
    void* modernBindRefract = nullptr;
    const void* downsample = nullptr;
    const void* downsampleSetPipelineReturn = nullptr;
    void* composeTextures = nullptr;
    const void* composeReturn = nullptr;
    const void* layerAcquireReturn = nullptr;
    const void* materialAcquireReturn = nullptr;
    const void* leaseTexture = nullptr;
    const void* renewLease = nullptr;
    const void* findTextureEntry = nullptr;
    const void* directRenderReturn = nullptr;
    std::uintptr_t imageBase = 0;
    const void* legacyEmplaceReturn = nullptr;
    const void* modernEmplaceReturn = nullptr;
    const void* contextDarkMode = nullptr;
    const void* surfaceDarkMode = nullptr;
    const double* density = nullptr;
    HyosBackdropAbi backdropAbi = HyosBackdropAbi::Compact;
    HyosAtlasApi atlas;
};

struct EngineSearch {
    Engine& result;
    const void* interfaceAddress;
    unsigned candidates = 0;
};

using Render = bool (*)(const void* material, const void* context, const void* entity, void* pass);
using DrawMaterial = bool (*)(void*, const void*, const void*, const void*, std::uintptr_t,
                              std::uintptr_t, std::uintptr_t, std::uintptr_t, float);
using LookupSymbol = void* (*)(void*, const char*);
std::mutex installMutex;
Engine engine;
GlassHookBackend deferredBackend;
void* originalLookupSymbol;
void* originalRender;
void* originalDrawMaterial;
void* originalComposeTextures;
std::atomic<unsigned> calls;
std::atomic<unsigned> failures;
std::atomic<unsigned> sourceCalls;
std::atomic<unsigned> acquireCalls;
void* originalLegacyPipeline;
void* originalModernPipeline;
void* originalAcquireGlass;
void* originalQueryGlassCache;
void* originalTryGetGlassCache;
void* originalSetPipeline;
void* originalEmplace;
void* originalLegacyBindRefract;
void* originalModernBindRefract;
bool diagnostics;
std::atomic<float> fallbackTintAdjustment;
std::atomic<const SharedClarityPage*> sharedClarityPage;

float currentTintAdjustment() {
    if (const auto clarity = readSharedClarity(sharedClarityPage.load(std::memory_order_acquire))) {
        return glassTintAdjustment(*clarity);
    }
    return fallbackTintAdjustment.load(std::memory_order_relaxed);
}
std::atomic<bool> replacementActive;
std::atomic<unsigned> replacedCalls;
std::atomic<unsigned> baseLeaseMisses;
std::atomic<unsigned> atlasLeaseMisses;
std::atomic<unsigned> cacheRepairs;
std::atomic<unsigned> captureMisses;
std::atomic<unsigned> pipelineMisses;

template<typename T>
T read(const void* object, std::size_t offset = 0) {
    T value;
    std::memcpy(&value, static_cast<const std::byte*>(object) + offset, sizeof(value));
    return value;
}

template<typename T>
void write(void* object, std::size_t offset, const T& value) {
    std::memcpy(static_cast<std::byte*>(object) + offset, &value, sizeof(value));
}

std::string_view imageName(const dl_phdr_info& image) {
    const std::string_view path = image.dlpi_name ? image.dlpi_name : "";
    return path.substr(path.find_last_of('/') + 1);
}

bool containsAddress(const dl_phdr_info& image, const void* address) {
    const auto value = reinterpret_cast<std::uintptr_t>(address);
    return std::ranges::any_of(std::span(image.dlpi_phdr, image.dlpi_phnum), [&](const auto& segment) {
        const auto start = image.dlpi_addr + segment.p_vaddr;
        return segment.p_type == PT_LOAD && value >= start && value - start < segment.p_memsz;
    });
}

int findEngine(dl_phdr_info* image, std::size_t, void* opaque) {
    auto& search = *static_cast<EngineSearch*>(opaque);
    if (imageName(*image) != kEngineName ||
        (search.interfaceAddress && !containsAddress(*image, search.interfaceAddress))) {
        return 0;
    }
    if (++search.candidates > 1) {
        return 1;
    }
    const auto profile = resolveHyosGlassProfile(*image);
    if (!profile) {
        return 0;
    }
    Engine result;
    result.render = profile.at(HyosSite::Render, kHookEntryBytes);
    result.renderPassDraw = profile.at(HyosSite::RenderPassDraw);
    result.renderPassVulkanDraw = profile.at(HyosSite::RenderPassVulkanDraw);
    result.textureGetSize = profile.at(HyosSite::TextureGetSize);
    result.legacyPipeline = profile.at(HyosSite::LegacyPipeline, kHookEntryBytes);
    result.modernPipeline = profile.at(HyosSite::ModernPipeline, kHookEntryBytes);
    result.registerFunction = profile.at(HyosSite::RegisterFunction);
    result.getFunction = profile.at(HyosSite::GetFunction);
    result.contextShaderLibrary = profile.at(HyosSite::ContextShaderLibrary);
    result.surfaceShaderLibrary = profile.at(HyosSite::SurfaceShaderLibrary);
    result.copyDescriptor = profile.at(HyosSite::CopyDescriptor);
    result.destroyDescriptor = profile.at(HyosSite::DestroyDescriptor);
    result.addShaderStage = profile.at(HyosSite::AddShaderStage);
    result.createPipelineHandle = profile.at(HyosSite::CreatePipelineHandle);
    result.waitForPipeline = profile.at(HyosSite::WaitForPipeline);
    result.destroyPipelineHandle = profile.at(HyosSite::DestroyPipelineHandle);
    result.releaseReference = profile.at(HyosSite::ReleaseReference);
    result.vulkanPipelineValid = profile.at(HyosSite::VulkanPipelineValid);
    result.drawMaterial = profile.at(HyosSite::DrawHyperMaterial, kHookEntryBytes);
    result.findGlassFilter = profile.at(HyosSite::FindGlassFilter);
    result.buildGlassTint = profile.at(HyosSite::BuildGlassTint);
    result.acquireGlass = profile.at(HyosSite::AcquireGlass, kHookEntryBytes);
    result.queryGlassCache = profile.at(HyosSite::QueryGlassCache, kHookEntryBytes);
    result.tryGetGlassCache = profile.at(HyosSite::TryGetGlassCache, kHookEntryBytes);
    result.acquireQueryReturn = profile.afterCall(HyosSite::AcquireQueryCaller, 0x28);
    result.materialQueryReturn = profile.afterCall(HyosSite::MaterialQueryCaller, 0x28);
    result.sharedQueryReturn = profile.afterCall(HyosSite::SharedQueryCaller, 0x44);
    result.setPipeline = profile.at(HyosSite::SetPipeline, kHookEntryBytes);
    result.emplace = profile.at(HyosSite::Emplace, kHookEntryBytes);
    result.legacyBindRefract = profile.at(HyosSite::LegacyBindRefract, kHookEntryBytes);
    result.modernBindRefract = profile.at(HyosSite::ModernBindRefract, kHookEntryBytes);
    result.downsample = profile.at(HyosSite::Downsample);
    result.downsampleSetPipelineReturn = profile.afterCall(HyosSite::DownsampleSetPipeline, 0x10);
    result.composeTextures = profile.at(HyosSite::ComposeTextures, kHookEntryBytes);
    result.composeReturn = profile.afterCall(HyosSite::ComposeCaller, 0x34);
    result.layerAcquireReturn = profile.afterCall(HyosSite::LayerAcquireCaller, 0x2c);
    result.materialAcquireReturn = profile.afterCall(HyosSite::AcquireCaller, 0x24);
    result.leaseTexture = profile.at(HyosSite::LeaseTexture);
    result.renewLease = profile.at(HyosSite::RenewLease);
    result.findTextureEntry = profile.at(HyosSite::FindTextureEntry);
    result.directRenderReturn = profile.afterCall(HyosSite::DirectRenderCaller, 0x118);
    result.imageBase = image->dlpi_addr;
    result.legacyEmplaceReturn = profile.afterCall(HyosSite::LegacyEmplaceCaller, 0x20);
    result.modernEmplaceReturn = profile.afterCall(HyosSite::ModernEmplaceCaller, 0x20);
    result.contextDarkMode = profile.at(HyosSite::ContextDarkMode);
    result.surfaceDarkMode = profile.at(HyosSite::SurfaceDarkMode);
    result.density = profile.density;
    result.backdropAbi = profile.backdropAbi();
    result.atlas = resolveHyosAtlasApi(profile);
    if (!result.acquireQueryReturn || !result.materialQueryReturn || !result.sharedQueryReturn ||
        !result.downsampleSetPipelineReturn || !result.composeReturn || !result.layerAcquireReturn ||
        !result.materialAcquireReturn || !result.directRenderReturn || !result.legacyEmplaceReturn ||
        !result.modernEmplaceReturn) {
        return 0;
    }
    search.result = result;
    return search.interfaceAddress != nullptr;
}

const void* virtualMethod(const void* object, std::size_t slot) {
    const auto* table = object ? read<const void*>(object) : nullptr;
    return table ? read<const void*>(table, slot) : nullptr;
}

template<typename F>
F nativeFunction(const void* address) {
    return reinterpret_cast<F>(const_cast<void*>(address));
}

// The vendor's shared reference uses its own libc++. An indirect return
// object preserves the AArch64 x8 ABI, and releases through the vendor.
struct NativeRef {
    const void* object = nullptr;
    void* control = nullptr;

    NativeRef() = default;
    NativeRef(const void* object, void* control) : object(object), control(control) {}
    NativeRef(const NativeRef&) = delete;
    NativeRef& operator=(const NativeRef&) = delete;
    NativeRef(NativeRef&& other) noexcept
        : object(std::exchange(other.object, nullptr)), control(std::exchange(other.control, nullptr)) {}

    ~NativeRef() { reset(); }

    void reset() {
        if (control) {
            nativeFunction<void (*)(void*)>(engine.releaseReference)(std::exchange(control, nullptr));
        }
        object = nullptr;
    }
};

static_assert(sizeof(NativeRef) == 16);

struct Mapping;
struct MappingMethods {
    void (*destroy)(Mapping*) = nullptr;
    void (*deleteObject)(Mapping*) = nullptr;
    std::size_t (*getSize)(const Mapping*);
    const void* (*getBytes)(const Mapping*);
};

struct Mapping {
    const MappingMethods* methods;
    const void* data;
    std::size_t size;
};

constexpr MappingMethods kMappingMethods{
    nullptr, nullptr,
    [](const Mapping* mapping) { return mapping->size; },
    [](const Mapping* mapping) { return mapping->data; },
};

NativeRef getShader(const void* library, std::string_view name, const void* code, std::size_t size) {
    constexpr unsigned kFragmentStage = 2;
    using GetFunction = NativeRef (*)(const void*, const char*, std::size_t, unsigned);
    using RegisterFunction = bool (*)(const void*, const void*, unsigned, const NativeRef*);
    const auto getFunction = nativeFunction<GetFunction>(engine.getFunction);
    {
        auto shader = getFunction(library, name.data(), name.size(), kFragmentStage);
        if (shader.object) {
            return shader;
        }
    }
    std::array<char, 24> nativeName{};
    if (name.empty() || name.size() > nativeName.size() - 2) {
        return {};
    }
    nativeName[0] = static_cast<char>(name.size() * 2);
    std::memcpy(nativeName.data() + 1, name.data(), name.size());
    const Mapping mapping{&kMappingMethods, code, size};
    const NativeRef borrowed{&mapping, nullptr};
    if (!nativeFunction<RegisterFunction>(engine.registerFunction)(
            library, nativeName.data(), kFragmentStage, &borrowed)) {
        return {};
    }
    return getFunction(library, name.data(), name.size(), kFragmentStage);
}

struct PipelineCandidate {
    alignas(8) std::array<std::byte, 0xe8> handle{};
    NativeRef result;
    bool requested = false;
    bool complete = false;

    ~PipelineCandidate() { reset(); }

    void reset() {
        if (requested) {
            nativeFunction<void (*)(void*)>(engine.destroyPipelineHandle)(handle.data());
        }
        requested = false;
        complete = false;
        result.reset();
    }

    bool request(const void* stock, const void* context, std::string_view name,
                 std::span<const std::uint32_t> code) {
        // The renderer interface can place this accessor in either slot.
        // Only call the accessor verified by the engine profile.
        constexpr std::array<std::size_t, 2> kShaderLibrarySlots{0xd0, 0xc8};
        const void* getLibrary = nullptr;
        for (const auto slot : kShaderLibrarySlots) {
            const auto* method = virtualMethod(context, slot);
            if (method && (method == engine.contextShaderLibrary || method == engine.surfaceShaderLibrary)) {
                getLibrary = method;
                break;
            }
        }
        if (!getLibrary) {
            return false;
        }
        auto library = nativeFunction<NativeRef (*)(const void*)>(getLibrary)(context);
        if (!library.object) {
            return false;
        }
        auto shader = getShader(library.object, name, code.data(), code.size_bytes());
        if (!shader.object) {
            return false;
        }
        alignas(8) std::array<std::byte, 0xc0> descriptor{};
        constexpr std::size_t kDescriptorOffset = 0x18;
        constexpr std::size_t kOptionalEngaged = 0xb8;
        nativeFunction<void (*)(void*, const void*)>(engine.copyDescriptor)(
            descriptor.data(), static_cast<const std::byte*>(stock) + kDescriptorOffset);
        descriptor[kOptionalEngaged] = std::byte{1};
        nativeFunction<void (*)(void*, NativeRef*)>(engine.addShaderStage)(descriptor.data(), &shader);
        nativeFunction<void (*)(void*, const void*, const void*, bool)>(engine.createPipelineHandle)(
            handle.data(), context, descriptor.data(), true);
        nativeFunction<void (*)(void*)>(engine.destroyDescriptor)(descriptor.data());
        requested = true;
        return true;
    }

    const void* poll() {
        if (complete || !requested) {
            return result.object;
        }
        constexpr std::size_t kFuture = 0xc8;
        constexpr std::size_t kFutureMutex = 0x18;
        constexpr std::size_t kFutureState = 0x70;
        constexpr unsigned kReady = 1u << 2;
        auto* future = read<std::byte*>(handle.data(), kFuture);
        if (future) {
            auto* mutex = reinterpret_cast<pthread_mutex_t*>(future + kFutureMutex);
            if (pthread_mutex_trylock(mutex) != 0) {
                return nullptr;
            }
            const bool ready = (read<unsigned>(future, kFutureState) & kReady) != 0;
            pthread_mutex_unlock(mutex);
            if (!ready) {
                return nullptr;
            }
        }
        nativeFunction<void (*)(NativeRef*, void*, void*)>(engine.waitForPipeline)(
            &result, handle.data(), nullptr);
        complete = true;
        if (diagnostics) {
            __android_log_print(ANDROID_LOG_INFO, kLogTag, "HyOS MiGlass pipeline ready=%d",
                                result.object != nullptr);
        }
        return result.object;
    }
};

struct PipelineEntry {
    const void* stock = nullptr;
    const void* renderer = nullptr;
    PipelineCandidate candidate;
    std::uint64_t lastUsed = 0;
    std::chrono::steady_clock::time_point retryAt;
};

struct PipelineCache {
    std::array<PipelineEntry, 8> entries;
    std::uint64_t sequence = 0;
};

bool samePipelineLibrary(const void* first, const void* second) {
    constexpr std::size_t kLibraryControl = 0x10;
    const auto* control = read<const void*>(first, kLibraryControl);
    return control && control == read<const void*>(second, kLibraryControl);
}

const void* replacementPipeline(PipelineCache& cache, const void* stock, const void* renderer,
                                std::string_view name, std::span<const std::uint32_t> code) {
    if (!stock || !renderer || virtualMethod(stock, 0x10) != engine.vulkanPipelineValid) {
        return nullptr;
    }
    auto& entries = cache.entries;
    PipelineEntry* slot = nullptr;
    for (auto& entry : entries) {
        if (entry.stock == stock && entry.renderer == renderer) {
            entry.lastUsed = ++cache.sequence;
            const auto* pipeline = entry.candidate.poll();
            if (pipeline) {
                if (samePipelineLibrary(stock, pipeline)) {
                    return pipeline;
                }
            } else if ((entry.candidate.requested && !entry.candidate.complete) ||
                       std::chrono::steady_clock::now() < entry.retryAt) {
                return nullptr;
            }
            slot = &entry;
            break;
        }
        if (!entry.stock) {
            slot = &entry;
            break;
        }
    }
    if (!slot) {
        for (auto& entry : entries) {
            entry.candidate.poll();
            if ((!entry.candidate.requested || entry.candidate.complete) &&
                (!slot || entry.lastUsed < slot->lastUsed)) {
                slot = &entry;
            }
        }
    }
    if (!slot) {
        return nullptr;
    }
    slot->candidate.reset();
    slot->stock = stock;
    slot->renderer = renderer;
    slot->lastUsed = ++cache.sequence;
    slot->retryAt = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    if (!slot->candidate.request(stock, renderer, name, code)) {
        return nullptr;
    }
    const auto* pipeline = slot->candidate.poll();
    return pipeline && samePipelineLibrary(stock, pipeline) ? pipeline : nullptr;
}

using CaptureBounds = std::array<float, 4>;

struct CacheRepair;

struct Capture {
    HyosGlassAtlas atlas;
    CaptureBounds bounds{};
    HyosSharedRef base;
    const void* context = nullptr;
    void* cache = nullptr;
    std::uint64_t lease = 0;
    std::uint64_t baseLease = 0;
    std::uint64_t renewedFrame = 0;
    std::uint64_t lastUsed = 0;
    float density = 0;
    bool generated = false;
    CacheRepair* repairAttempt = nullptr;
    std::uint64_t repairSequence = 0;

    ~Capture() { clear(); }

    void clear() {
        if (atlas.texture.control) {
            engine.atlas.release(atlas.texture.control);
        }
        atlas = {};
        base = {};
        lease = 0;
        baseLease = 0;
        renewedFrame = 0;
        lastUsed = 0;
    }
};

constexpr std::size_t kLegacyUniformSize = 432;
constexpr std::size_t kModernUniformSize = 384;
constexpr std::size_t kModernTintUniformSize = 80;

struct ModernTintUniform {
    std::array<float, 10> curveColorAndRange;
    std::uint32_t enabled;
    std::array<float, 9> adjustments;
};

static_assert(sizeof(ModernTintUniform) == kModernTintUniformSize);
static_assert(offsetof(ModernTintUniform, enabled) == 40);
static_assert(offsetof(ModernTintUniform, adjustments) == 44);

struct GlassDraw {
    const Capture* capture = nullptr;
    void* pass = nullptr;
    float signedDensity = 0;
    bool refractUsesTint = false;
    bool legacy = false;
    bool replaced = false;
    ModernTintUniform modernTint{};
};

thread_local const void* currentMaterialFilter;

bool onDrawMaterial(void* canvas, const void* filter, const void* bounds, const void* clip,
                    std::uintptr_t id, std::uintptr_t idEngaged, std::uintptr_t cacheId,
                    std::uintptr_t cacheIdEngaged, float radius) {
    const auto* previous = std::exchange(currentMaterialFilter, filter);
    const bool rendered = nativeFunction<DrawMaterial>(originalDrawMaterial)(
        canvas, filter, bounds, clip, id, idEngaged, cacheId, cacheIdEngaged, radius);
    currentMaterialFilter = previous;
    return rendered;
}

bool readModernTint(GlassDraw& draw) {
    if (!draw.refractUsesTint) {
        return true;
    }
    using FindGlassFilter = const void* (*)(const void*, int);
    const auto* filter = nativeFunction<FindGlassFilter>(engine.findGlassFilter)(currentMaterialFilter, 0);
    if (!filter) {
        return false;
    }
    // Use the same builder as the stock tinted-texture path for the current draw.
    using BuildGlassTint = void (*)(float*, const void*);
    alignas(16) std::array<float, 19> settings;
    nativeFunction<BuildGlassTint>(engine.buildGlassTint)(settings.data(), filter);
    if (!std::ranges::all_of(settings, [](float value) { return std::isfinite(value); })) {
        return false;
    }
    auto& tint = draw.modernTint;
    std::copy_n(settings.begin(), tint.curveColorAndRange.size(), tint.curveColorAndRange.begin());
    std::copy_n(settings.begin() + tint.curveColorAndRange.size(), tint.adjustments.size(), tint.adjustments.begin());
    tint.enabled = 1;
    return true;
}

struct DownsampleDraw {
    void* pass;
    const void* renderer;
    bool replaced = false;
};

constexpr int kCaptureLeaseFrames = 4;
constexpr int kAtlasLeaseFrames = 3600;
constexpr std::size_t kContextRenderTargetCache = 0x68;
constexpr std::size_t kCacheFrameTime = 0xb0;

bool sameReference(const HyosSharedRef& first, const HyosSharedRef& second) {
    return first.object && first.object == second.object && first.control == second.control;
}

std::uint64_t textureLease(const void* cache, const void* texture) {
    if (!texture || virtualMethod(cache, 0x10) != engine.atlas.createCachedTarget) {
        return 0;
    }
    using FindEntry = const void* (*)(const void*, std::size_t, const void*);
    const auto* entry = nativeFunction<FindEntry>(engine.findTextureEntry)(
        read<const void*>(cache, 0x30), read<std::size_t>(cache, 0x38), texture);
    const auto* node = entry ? read<const void*>(entry, 0x18) : nullptr;
    return node ? read<std::uint64_t>(node, 0x128) : 0;
}

bool renewAtlas(Capture& capture, int frames) {
    if (!capture.lease || textureLease(capture.cache, capture.atlas.texture.object) != capture.lease) {
        return false;
    }
    HyosSharedRef renewed;
    using RenewLease = void (*)(HyosSharedRef*, void*, std::uint64_t, int);
    nativeFunction<RenewLease>(engine.renewLease)(&renewed, capture.cache, capture.lease, frames);
    const bool same = sameReference(capture.atlas.texture, renewed);
    engine.atlas.release(renewed.control);
    return same;
}

void retireAtlas(Capture& capture, const void* liveCache) {
    if (capture.cache == liveCache && liveCache) {
        // Give outstanding GPU commands the same short grace period as a fresh capture.
        renewAtlas(capture, kCaptureLeaseFrames);
    }
    capture.clear();
}

thread_local std::array<Capture, 4> captures;
thread_local std::uint64_t captureSequence;
thread_local Capture* currentAcquire;
thread_local GlassDraw* currentGlass;
thread_local DownsampleDraw* currentDownsample;

enum class QueryStage {
    Shared,
    Draw,
    Acquire,
};

struct CacheRepair {
    const void* context = nullptr;
    HyosSharedRef base;
    CaptureBounds bounds{};
    std::uint64_t baseLease = 0;
    std::uint64_t requestedAt = 0;
    std::uint64_t attemptedFrame = 0;
    QueryStage stage = QueryStage::Acquire;
    bool singleLevel = false;
    unsigned attempts = 0;
    std::chrono::steady_clock::time_point retryAt;

    bool matchesBackdrop(const void* candidateContext, const HyosSharedRef& candidateBase,
                         const CaptureBounds& candidateBounds) const {
        return context == candidateContext && sameReference(base, candidateBase) &&
            bounds == candidateBounds;
    }
};

thread_local std::array<CacheRepair, 4> repairs;
thread_local unsigned pendingRepairs;
thread_local std::uint64_t repairSequence;
thread_local std::chrono::steady_clock::time_point nextRefresh;
thread_local unsigned consecutiveRefreshes;

CacheRepair* findRepair(const void* context, const HyosSharedRef& base,
                        const CaptureBounds& bounds, std::uint64_t lease) {
    const auto entry = std::ranges::find_if(repairs, [&](const CacheRepair& repair) {
        return repair.baseLease == lease && repair.matchesBackdrop(context, base, bounds);
    });
    return entry == repairs.end() ? nullptr : &*entry;
}

void clearRepair(CacheRepair& repair) {
    if (repair.context) {
        if (!repair.singleLevel) {
            --pendingRepairs;
            consecutiveRefreshes = 0;
        }
        repair = {};
    }
}

void markMissingCapture(const void* context, const HyosSharedRef& base,
                        const CaptureBounds& bounds, std::uint64_t lease, bool singleLevel = false) {
    if (auto* existing = findRepair(context, base, bounds, lease)) {
        if (singleLevel && !existing->singleLevel) {
            existing->singleLevel = true;
            --pendingRepairs;
        }
        return;
    }
    auto& entry = *std::ranges::min_element(repairs, {}, &CacheRepair::requestedAt);
    pendingRepairs -= entry.context && !entry.singleLevel;
    entry = {};
    entry.context = context;
    entry.base = base;
    entry.bounds = bounds;
    entry.baseLease = lease;
    entry.requestedAt = ++repairSequence;
    entry.singleLevel = singleLevel;
    pendingRepairs += !singleLevel;
}

CacheRepair* requestFreshBackdrop(const void* context, const HyosSharedRef& base,
                                  const CaptureBounds& bounds, QueryStage stage) {
    const void* cache = nullptr;
    std::uint64_t baseLease = 0;
    CacheRepair* repair = nullptr;
    for (auto& candidate : repairs) {
        if (candidate.singleLevel || !candidate.matchesBackdrop(context, base, bounds)) {
            continue;
        }
        // The cache can recycle the same texture and leave several repair records.
        if (!baseLease) {
            cache = read<const void*>(context, kContextRenderTargetCache);
            baseLease = textureLease(cache, base.object);
            if (!baseLease) {
                return nullptr;
            }
        }
        if (candidate.baseLease == baseLease) {
            repair = &candidate;
            break;
        }
    }
    if (!repair) {
        return nullptr;
    }
    const bool captured = std::ranges::any_of(captures, [&](const Capture& capture) {
        return capture.lease && capture.context == context && capture.cache == cache &&
            capture.bounds == bounds && capture.baseLease == baseLease &&
            sameReference(capture.base, base) &&
            textureLease(cache, capture.atlas.texture.object) == capture.lease;
    });
    if (captured) {
        clearRepair(*repair);
        return nullptr;
    }
    const auto now = std::chrono::steady_clock::now();
    const auto frame = read<std::uint64_t>(cache, kCacheFrameTime);
    const bool followup = frame && repair->attemptedFrame == frame && stage > repair->stage;
    if ((now < nextRefresh || now < repair->retryAt) && !followup) {
        return nullptr;
    }
    repair->attemptedFrame = frame;
    repair->stage = stage;
    if (!followup) {
        const auto delay = std::chrono::milliseconds(250 << repair->attempts);
        repair->attempts = std::min(repair->attempts + 1, 3u);
        repair->retryAt = now + delay;
        nextRefresh = now + std::chrono::milliseconds(250 << consecutiveRefreshes);
        consecutiveRefreshes = std::min(consecutiveRefreshes + 1, 3u);
        if (diagnostics) {
            const auto attempts = cacheRepairs.fetch_add(1, std::memory_order_relaxed) + 1;
            if (attempts <= kDiagnosticSamples) {
                __android_log_print(ANDROID_LOG_INFO, kLogTag,
                                    "HyOS MiGlass requesting fresh backdrop (%u)", attempts);
            }
        }
    }
    return repair;
}

template<typename... Extra>
void onQueryGlassCache(void* result, const void* filter, const void* context, const void* bounds,
                       std::uintptr_t id, std::uintptr_t idEngaged, const void* key,
                       const void* matrix, bool materialQuery, Extra... extra) {
    nativeFunction<decltype(&onQueryGlassCache<Extra...>)>(originalQueryGlassCache)(
        result, filter, context, bounds, id, idEngaged, key, matrix, materialQuery, extra...);
    if (!pendingRepairs) {
        return;
    }
    const auto* caller = __builtin_return_address(0);
    const bool fromDraw = materialQuery && caller == engine.materialQueryReturn;
    const bool fromAcquire = !materialQuery && currentAcquire && caller == engine.acquireQueryReturn;
    if ((!fromDraw && !fromAcquire) || read<std::uint8_t>(result) != 1) {
        return;
    }
    auto* repair = requestFreshBackdrop(context, read<HyosSharedRef>(result, 0x28),
        read<CaptureBounds>(result, 0x38), fromDraw ? QueryStage::Draw : QueryStage::Acquire);
    if (!repair) {
        return;
    }
    if (fromAcquire) {
        currentAcquire->repairAttempt = repair;
        currentAcquire->repairSequence = repair->requestedAt;
    }

    // Release the cached textures, preserving the geometry used by a fresh OEM capture.
    for (const std::size_t offset : {0x08u, 0x28u, 0x98u}) {
        engine.atlas.release(read<HyosSharedRef>(result, offset).control);
        write(result, offset, HyosSharedRef{});
    }
    write(result, 0, std::uint16_t{0});
    write(result, 4, std::uint32_t{1});
}

template<typename... Extra>
bool onTryGetGlassCache(void* cache, const void* key, const CaptureBounds* bounds, void* result,
                        bool* partial, Extra... extra) {
    const bool hit = nativeFunction<decltype(&onTryGetGlassCache<Extra...>)>(originalTryGetGlassCache)(
        cache, key, bounds, result, partial, extra...);
    if (!pendingRepairs || __builtin_return_address(0) != engine.sharedQueryReturn || partial) {
        return hit;
    }
    const auto* context = static_cast<const std::byte*>(cache) - 0x368;
    const auto base = read<HyosSharedRef>(result);
    if (read<const void*>(result, 0x10) &&
        requestFreshBackdrop(context, base, read<CaptureBounds>(result, 0x30), QueryStage::Shared)) {
        // The caller checks the base pointer and owns the remaining result fields on a miss.
        write(result, 0, HyosSharedRef{});
        engine.atlas.release(base.control);
        return false;
    }
    return hit;
}

using SetPipeline = void (*)(void*, const void*);

void onSetPipeline(void* pass, const void* stock) {
    if (currentDownsample && pass == currentDownsample->pass &&
        __builtin_return_address(0) == engine.downsampleSetPipelineReturn) {
        thread_local PipelineCache cache;
        if (const auto* pipeline = replacementPipeline(cache, stock, currentDownsample->renderer,
                "hag_downsample", kHyosDownsampleFragment)) {
            stock = pipeline;
            currentDownsample->replaced = true;
        }
    }
    nativeFunction<SetPipeline>(originalSetPipeline)(pass, stock);
}

bool encodeDownsample(void*, const void* context, void* pass, const HyosSharedRef& source,
                      HyosAtlasSize) {
    if (virtualMethod(pass, 0x28) != engine.setPipeline) {
        return false;
    }
    constexpr unsigned tileMode = 0;
    constexpr float edge = 0;
    constexpr float ratio = 1;
    constexpr std::uint32_t useBlur = 0;
    alignas(8) const std::array<std::byte, 0x100> noColorConversion{};
    alignas(8) const std::array<std::byte, 0x18> noExplicitSize{};
    alignas(8) const std::array<std::byte, 0x18> sampler{};
    const std::array<float, 16> parameters{0, 0, 0, 0, 0, 0, 0, 0,
                                          0, 0, 1, 0, 0, 1, 1, 1};
    const std::array<const void*, 11> closure{nullptr, &tileMode, noColorConversion.data(), &edge,
        &ratio, noExplicitSize.data(), &source, &useBlur, context, parameters.data(), sampler.data()};
    DownsampleDraw draw{pass, read<const void*>(context)};
    auto* previous = std::exchange(currentDownsample, &draw);
    const auto result = nativeFunction<bool (*)(const void*, const void*, void*)>(engine.downsample)(
        closure.data(), context, pass);
    currentDownsample = previous;
    return result && draw.replaced;
}

using GetPipeline = const void* (*)(const void*, std::uint64_t, std::uint32_t);

template<bool Legacy>
const void* onGlassPipeline(const void* context, std::uint64_t options, std::uint32_t extra) {
    const auto original = nativeFunction<GetPipeline>(Legacy ? originalLegacyPipeline : originalModernPipeline);
    const auto* stock = original(context, options, extra);
    if (!currentGlass || !currentGlass->capture || !stock) {
        return stock;
    }
    thread_local PipelineCache cache;
    const auto* renderer = read<const void*>(context);
    const auto* replacement = replacementPipeline(cache, stock, renderer,
        Legacy ? "hag_glass_legacy" : "hag_glass_modern",
        Legacy ? std::span<const std::uint32_t>(kHyosLegacyGlassFragment)
               : std::span<const std::uint32_t>(kHyosModernGlassFragment));
    if (replacement) {
        if constexpr (!Legacy) {
            if (!readModernTint(*currentGlass)) {
                return stock;
            }
        }
        currentGlass->replaced = true;
        currentGlass->legacy = Legacy;
        return replacement;
    }
    return stock;
}

using BindRefract = void (*)(void*, HyosSharedRef*, const void*);

template<bool Legacy>
void onBindRefract(void* pass, HyosSharedRef* texture, const void* sampler) {
    if (currentGlass && currentGlass->pass == pass && currentGlass->replaced &&
        currentGlass->legacy == Legacy) {
        engine.atlas.release(texture->control);
        *texture = {};
        engine.atlas.retain(texture, &currentGlass->capture->atlas.texture);
    }
    nativeFunction<BindRefract>(Legacy ? originalLegacyBindRefract : originalModernBindRefract)(pass, texture, sampler);
}

using Emplace = void (*)(void*, void*, const void*, std::size_t, std::size_t);

void onEmplace(void* output, void* host, const void* uniform, std::size_t size, std::size_t alignment) {
    const auto original = nativeFunction<Emplace>(originalEmplace);
    if (currentGlass && currentGlass->replaced) {
        const auto* caller = __builtin_return_address(0);
        const bool legacy = currentGlass->legacy;
        if (caller == (legacy ? engine.legacyEmplaceReturn : engine.modernEmplaceReturn) &&
            size == (legacy ? kLegacyUniformSize : kModernUniformSize)) {
            const auto& capture = *currentGlass->capture;
            const auto mip = capture.atlas.layout.levels[0].size;
            const std::array extension{currentGlass->signedDensity, static_cast<float>(mip.width),
                                       static_cast<float>(mip.height)};
            alignas(16) std::array<std::byte, kModernUniformSize + kModernTintUniformSize> bytes;
            std::memcpy(bytes.data(), uniform, size);
            std::memcpy(bytes.data() + (legacy ? 420 : 356), extension.data(), sizeof(extension));
            const std::array sampling{
                static_cast<float>(capture.atlas.layout.levelCount - 1),
                currentTintAdjustment(),
            };
            std::memcpy(bytes.data() + 8, sampling.data(), sizeof(sampling));
            if (!legacy) {
                std::memcpy(bytes.data() + size, &currentGlass->modernTint, sizeof(currentGlass->modernTint));
                size += sizeof(currentGlass->modernTint);
            }
            original(output, host, bytes.data(), size, alignment);
            return;
        }
    }
    original(output, host, uniform, size, alignment);
}

using TextureSize = HyosAtlasSize;

TextureSize dimensions(const void* texture) {
    return virtualMethod(texture, kTextureGetSizeSlot) == engine.textureGetSize
        ? read<TextureSize>(texture, kTextureSizeOffset) : TextureSize{};
}

using AcquireGlass = bool (*)(void*, const void*, const void*, std::uintptr_t, std::uintptr_t,
                              void*, bool, float);

bool onAcquireGlass(void* canvas, const void* filter, const void* bounds, std::uintptr_t id,
                    std::uintptr_t idEngaged, void* result, bool useCache, float radius) {
    const auto* caller = __builtin_return_address(0);
    const bool tracked = replacementActive.load(std::memory_order_acquire) &&
        (caller == engine.layerAcquireReturn || caller == engine.materialAcquireReturn);
    Capture capture;
    auto* previous = std::exchange(currentAcquire, tracked ? &capture : nullptr);
    const bool acquired = nativeFunction<AcquireGlass>(originalAcquireGlass)(
        canvas, filter, bounds, id, idEngaged, result, useCache, radius);
    currentAcquire = previous;
    bool stored = false;
    if (capture.generated && acquired) {
        const auto base = read<HyosSharedRef>(result, 0x28);
        const auto baseLease = textureLease(capture.cache, base.object);
        const bool correlated = baseLease && base.object && base.control &&
            capture.bounds == read<CaptureBounds>(result, 0x38);
        const bool ready = capture.lease && correlated && renewAtlas(capture, kAtlasLeaseFrames);
        const bool singleLevel = correlated && capture.atlas.layout.levelCount == 1;
        Capture* reuse = nullptr;
        for (auto& entry : captures) {
            if (entry.context == capture.context && sameReference(entry.base, base)) {
                if (entry.baseLease != baseLease || ((ready || singleLevel) && entry.bounds == capture.bounds)) {
                    retireAtlas(entry, capture.cache);
                    reuse = &entry;
                }
            }
        }
        if (ready) {
            auto& entry = reuse ? *reuse : *std::ranges::min_element(captures, {}, &Capture::lastUsed);
            retireAtlas(entry, capture.cache);
            entry.atlas = std::exchange(capture.atlas, {});
            entry.bounds = capture.bounds;
            entry.base = base;
            entry.lease = capture.lease;
            entry.baseLease = baseLease;
            entry.context = capture.context;
            entry.cache = capture.cache;
            entry.renewedFrame = read<std::uint64_t>(capture.cache, kCacheFrameTime);
            entry.density = capture.density;
            entry.lastUsed = ++captureSequence;
            stored = true;
        }
        if (singleLevel) {
            // A single-level capture already uses the stock texture. Reacquiring
            // this same base generation cannot produce a separate mip atlas.
            markMissingCapture(capture.context, base, capture.bounds, baseLease, true);
        } else if (correlated && repairSequence) {
            auto* record = findRepair(capture.context, base, capture.bounds, baseLease);
            if (record && (ready || record->singleLevel)) {
                clearRepair(*record);
            }
        }
        if (ready || singleLevel) {
            auto* attempt = capture.repairAttempt;
            if (attempt && attempt->requestedAt == capture.repairSequence &&
                attempt->context == capture.context && attempt->bounds == capture.bounds &&
                !attempt->singleLevel) {
                clearRepair(*attempt);
            }
        }
    }
    if (diagnostics && acquireCalls.fetch_add(1, std::memory_order_relaxed) < 32) {
        __android_log_print(ANDROID_LOG_INFO, kLogTag,
            "HyOS MiGlass acquire caller=%lx generated=%d valid=%d correlated=%d lease=%llu",
            reinterpret_cast<std::uintptr_t>(caller) - engine.imageBase, capture.generated, acquired,
            stored, static_cast<unsigned long long>(capture.lease));
    }
    return acquired;
}

template<typename... Extra>
void onComposeTextures(HyosSharedRef* result, const HyosSharedRef* primary, const HyosSharedRef* secondary,
                       const CaptureBounds* rect, const void* primaryOffset, const void* secondaryOffset,
                       const void* color, const void* context, const HyosSharedRef* commandBuffer,
                       int format, float scale, float amount, Extra... extra) {
    nativeFunction<decltype(&onComposeTextures<Extra...>)>(originalComposeTextures)(
        result, primary, secondary, rect, primaryOffset, secondaryOffset, color, context,
        commandBuffer, format, scale, amount, extra...);
    const auto* caller = __builtin_return_address(0);
    const auto ordinal = diagnostics ? sourceCalls.fetch_add(1, std::memory_order_relaxed) + 1 : 0;
    if (ordinal && ordinal <= kDiagnosticSamples) {
        const auto size = dimensions(result->object);
        __android_log_print(ANDROID_LOG_INFO, kLogTag,
            "HyOS MiGlass compose caller=%lx acquire=%d size=%ldx%ld scale=%.3f",
            reinterpret_cast<std::uintptr_t>(caller) - engine.imageBase,
            currentAcquire != nullptr, size.width, size.height, scale);
    }
    auto* capture = currentAcquire;
    if (!capture || caller != engine.composeReturn) {
        return;
    }
    capture->generated = true;
    capture->context = context;
    capture->cache = read<void*>(context, kContextRenderTargetCache);
    if (virtualMethod(capture->cache, 0x10) != engine.atlas.createCachedTarget ||
        !rect || !commandBuffer || !std::isfinite(scale) || scale <= 0 ||
        !result->object || !result->control || result->object == primary->object ||
        result->object == secondary->object) {
        return;
    }
    const auto size = dimensions(result->object);
    const float width = (*rect)[2] - (*rect)[0];
    const float height = (*rect)[3] - (*rect)[1];
    const float density = static_cast<float>(*engine.density);
    // The optional OEM flag aligns each target extent to four texels.
    const float pixelAlignment = (false || ... || extra) ? 4.0f : 1.0f;
    if (!std::isfinite(density) || density <= 0 || density > 8 ||
        !std::isfinite(width) || width <= 0 || !std::isfinite(height) || height <= 0 ||
        std::ceil(width * scale / pixelAlignment) * pixelAlignment != size.width ||
        std::ceil(height * scale / pixelAlignment) * pixelAlignment != size.height) {
        return;
    }
    const float lodInput = 1.6f * 8.0f * density * std::min(size.width / width, size.height / height);
    if (!std::isfinite(lodInput) || lodInput <= 0) {
        return;
    }
    const auto maximumLod = static_cast<unsigned>(std::ceil(std::log2(
        lodInput < 2.0f ? 1.0f + lodInput * 0.5f : lodInput)));
    capture->clear();
    capture->atlas = buildHyosGlassAtlas(engine.atlas, context, *commandBuffer, *result,
        maximumLod, encodeDownsample, nullptr);
    capture->density = density;
    capture->bounds = *rect;
    if (capture->atlas.layout.levelCount > 1 && capture->atlas.texture.object != result->object) {
        if (engine.backdropAbi == HyosBackdropAbi::SharedTexture) {
            using LeaseTexture = std::uint64_t (*)(void*, const HyosSharedRef*, int, bool);
            capture->lease = nativeFunction<LeaseTexture>(engine.leaseTexture)(
                capture->cache, &capture->atlas.texture, kCaptureLeaseFrames, true);
        } else if (engine.backdropAbi == HyosBackdropAbi::Extended) {
            using LeaseTexture = std::uint64_t (*)(void*, const void*, int, bool);
            capture->lease = nativeFunction<LeaseTexture>(engine.leaseTexture)(
                capture->cache, capture->atlas.texture.object, kCaptureLeaseFrames, true);
        } else {
            using LeaseTexture = std::uint64_t (*)(void*, const void*, int);
            capture->lease = nativeFunction<LeaseTexture>(engine.leaseTexture)(
                capture->cache, capture->atlas.texture.object, kCaptureLeaseFrames);
        }
    }
    if (ordinal && ordinal <= kDiagnosticSamples) {
        __android_log_print(ANDROID_LOG_INFO, kLogTag,
            "HyOS MiGlass capture atlas=%u density=%.2f", capture->atlas.layout.levelCount, density);
    }
}

const char* describeRenderPass(const void* pass) {
    const auto* draw = virtualMethod(pass, kRenderPassDrawSlot);
    if (draw == engine.renderPassVulkanDraw) {
        return "vulkan";
    }
    if (draw == engine.renderPassDraw) {
        return "generic";
    }
    return "unknown";
}

bool onRender(const void* material, const void* context, const void* entity, void* pass) {
    const auto ordinal = diagnostics ? calls.fetch_add(1, std::memory_order_relaxed) + 1 : 0;
    std::array<float, 4> bounds{};
    TextureSize refract{};
    TextureSize legacyColor{};
    const char* backend = nullptr;
    if (ordinal && ordinal <= kDiagnosticSamples) {
        bounds = read<decltype(bounds)>(material, kBoundsOffset);
        refract = dimensions(read<const void*>(material, kRefractTextureOffset));
        legacyColor = dimensions(read<const void*>(material, kLegacyColorTextureOffset));
        backend = describeRenderPass(pass);
    }

    GlassDraw draw{.pass = pass};
    const bool vulkan = replacementActive.load(std::memory_order_acquire) &&
        virtualMethod(pass, kRenderPassDrawSlot) == engine.renderPassVulkanDraw;
    if (vulkan && currentMaterialFilter &&
        __builtin_return_address(0) == engine.directRenderReturn) {
        const auto base = read<HyosSharedRef>(material, kLegacyColorTextureOffset);
        const auto rect = read<CaptureBounds>(material, 0x158);
        auto* cache = read<void*>(context, kContextRenderTargetCache);
        const auto baseLease = textureLease(cache, base.object);
        for (auto& capture : captures) {
            if (!capture.lease || capture.context != context || capture.cache != cache ||
                !sameReference(capture.base, base) || capture.bounds != rect) {
                continue;
            }
            if (baseLease != capture.baseLease) {
                if (diagnostics) {
                    baseLeaseMisses.fetch_add(1, std::memory_order_relaxed);
                }
                retireAtlas(capture, cache);
                continue;
            }
            const auto frame = read<std::uint64_t>(cache, kCacheFrameTime);
            if (capture.renewedFrame != frame) {
                if (!renewAtlas(capture, kAtlasLeaseFrames)) {
                    if (diagnostics) {
                        atlasLeaseMisses.fetch_add(1, std::memory_order_relaxed);
                    }
                    capture.clear();
                    continue;
                }
                capture.renewedFrame = frame;
            }
            const auto* renderer = read<const void*>(context);
            const auto* darkMode = virtualMethod(renderer, 0x60);
            if (darkMode == engine.contextDarkMode || darkMode == engine.surfaceDarkMode) {
                draw.capture = &capture;
                // The modern direct draw binds its prepared tint or aliases the base on a miss.
                const auto refractSource = read<HyosSharedRef>(material, kRefractTextureOffset);
                draw.refractUsesTint = refractSource.object && !sameReference(refractSource, base);
                draw.signedDensity = nativeFunction<bool (*)(const void*)>(darkMode)(renderer)
                    ? -capture.density : capture.density;
                capture.lastUsed = ++captureSequence;
            }
            break;
        }
        if (draw.capture) {
            if (pendingRepairs) {
                if (auto* repair = findRepair(context, base, rect, baseLease)) {
                    clearRepair(*repair);
                }
            }
        } else if (baseLease && base.control && rect[0] < rect[2] && rect[1] < rect[3]) {
            markMissingCapture(context, base, rect, baseLease);
            if (diagnostics) {
                captureMisses.fetch_add(1, std::memory_order_relaxed);
            }
        }
        if (ordinal && ordinal <= 32) {
            const auto boundCount = std::ranges::count_if(captures, [](const Capture& item) { return item.lease; });
            const auto matchedBase = std::ranges::count_if(captures, [&base](const Capture& item) {
                return sameReference(item.base, base);
            });
            __android_log_print(ANDROID_LOG_INFO, kLogTag,
                "HyOS MiGlass mapping=%d rect=[%.0f %.0f %.0f %.0f] captures=%td baseMatches=%td",
                draw.capture != nullptr, rect[0], rect[1], rect[2], rect[3], boundCount, matchedBase);
        }
    }
    auto* previous = std::exchange(currentGlass, vulkan ? &draw : nullptr);
    const bool rendered = nativeFunction<Render>(originalRender)(material, context, entity, pass);
    currentGlass = previous;
    if (diagnostics && !rendered) {
        failures.fetch_add(1, std::memory_order_relaxed);
    }
    if (diagnostics && draw.replaced) {
        const auto selected = replacedCalls.fetch_add(1, std::memory_order_relaxed) + 1;
        if (selected <= kDiagnosticSamples) {
            __android_log_print(ANDROID_LOG_INFO, kLogTag,
                "HyOS Glasmio Glass draw %u legacy=%d rendered=%d", selected, draw.legacy, rendered);
        }
    }
    if (diagnostics && draw.capture && !draw.replaced) {
        pipelineMisses.fetch_add(1, std::memory_order_relaxed);
    }
    if (ordinal && ordinal <= kDiagnosticSamples) {
        __android_log_print(ANDROID_LOG_INFO, kLogTag,
                            "HyOS MiGlass draw %u backend=%s bounds=[%.1f %.1f %.1f %.1f] "
                            "refract=%ldx%ld legacyColor=%ldx%ld result=%d caller=%lx",
                            ordinal, backend, bounds[0], bounds[1], bounds[2], bounds[3],
                            refract.width, refract.height, legacyColor.width, legacyColor.height, rendered,
                            reinterpret_cast<std::uintptr_t>(__builtin_return_address(0)) - engine.imageBase);
    } else if (ordinal && ordinal % 256 == 0) {
        __android_log_print(ANDROID_LOG_INFO, kLogTag,
                            "HyOS MiGlass draws=%u replacements=%u failed=%u baseLeaseMiss=%u atlasLeaseMiss=%u "
                            "captureMiss=%u pipelineMiss=%u refresh=%u",
                            ordinal, replacedCalls.load(std::memory_order_relaxed),
                            failures.load(std::memory_order_relaxed), baseLeaseMisses.load(std::memory_order_relaxed),
                            atlasLeaseMisses.load(std::memory_order_relaxed),
                            captureMisses.load(std::memory_order_relaxed),
                            pipelineMisses.load(std::memory_order_relaxed), cacheRepairs.load(std::memory_order_relaxed));
    }
    return rendered;
}

bool installResolvedEngine(GlassHookBackend backend, const void* interfaceAddress) {
    static bool retained = false;
    std::lock_guard lock(installMutex);
    if (retained) {
        return false;
    }
    if (replacementActive.load(std::memory_order_acquire)) {
        return true;
    }
    if (!backend.hook || !backend.unhook) {
        return false;
    }
    diagnostics = glassDiagnosticsEnabled();
    EngineSearch search{engine, interfaceAddress};
    dl_iterate_phdr(findEngine, &search);
    if (!engine.render || search.candidates != 1) {
        if (diagnostics) {
            __android_log_print(ANDROID_LOG_DEBUG, kLogTag,
                                "HyOS MiGlass engine candidates=%u, no validated selection",
                                search.candidates);
        }
        engine = {};
        return false;
    }

    if (!engine.registerFunction || !engine.getFunction || !engine.contextShaderLibrary ||
        !engine.surfaceShaderLibrary || !engine.copyDescriptor || !engine.destroyDescriptor ||
        !engine.addShaderStage || !engine.createPipelineHandle || !engine.waitForPipeline ||
        !engine.destroyPipelineHandle || !engine.releaseReference || !engine.vulkanPipelineValid ||
        !engine.findGlassFilter || !engine.buildGlassTint ||
        !engine.downsample || !engine.contextDarkMode || !engine.surfaceDarkMode || !engine.density ||
        !engine.leaseTexture || !engine.renewLease || !engine.findTextureEntry ||
        !engine.atlas) {
        if (diagnostics) {
            __android_log_write(ANDROID_LOG_DEBUG, kLogTag, "HyOS MiGlass renderer API is incomplete");
        }
        engine = {};
        return false;
    }

    const bool extended = engine.backdropAbi != HyosBackdropAbi::Compact;
    std::array hooks{
        InlineHook{engine.drawMaterial, reinterpret_cast<void*>(onDrawMaterial), &originalDrawMaterial},
        InlineHook{engine.render, reinterpret_cast<void*>(onRender), &originalRender},
        InlineHook{engine.legacyPipeline, reinterpret_cast<void*>(onGlassPipeline<true>), &originalLegacyPipeline},
        InlineHook{engine.modernPipeline, reinterpret_cast<void*>(onGlassPipeline<false>), &originalModernPipeline},
        InlineHook{engine.legacyBindRefract, reinterpret_cast<void*>(onBindRefract<true>), &originalLegacyBindRefract},
        InlineHook{engine.modernBindRefract, reinterpret_cast<void*>(onBindRefract<false>), &originalModernBindRefract},
        InlineHook{engine.emplace, reinterpret_cast<void*>(onEmplace), &originalEmplace},
        InlineHook{engine.setPipeline, reinterpret_cast<void*>(onSetPipeline), &originalSetPipeline},
        InlineHook{engine.composeTextures, extended
            ? reinterpret_cast<void*>(onComposeTextures<bool>)
            : reinterpret_cast<void*>(onComposeTextures<>), &originalComposeTextures},
        InlineHook{engine.queryGlassCache, extended
            ? reinterpret_cast<void*>(onQueryGlassCache<float>)
            : reinterpret_cast<void*>(onQueryGlassCache<>), &originalQueryGlassCache},
        InlineHook{engine.tryGetGlassCache, engine.backdropAbi == HyosBackdropAbi::SharedTexture
            ? reinterpret_cast<void*>(onTryGetGlassCache<bool>)
            : reinterpret_cast<void*>(onTryGetGlassCache<>), &originalTryGetGlassCache},
        InlineHook{engine.acquireGlass, reinterpret_cast<void*>(onAcquireGlass), &originalAcquireGlass},
    };
    if (std::ranges::any_of(hooks, [](const InlineHook& hook) { return !hook.target; })) {
        engine = {};
        return false;
    }
    for (std::size_t index = 0; index < hooks.size(); ++index) {
        const int status = hooks[index].install(backend);
        if (status != 0) {
            __android_log_print(ANDROID_LOG_WARN, kLogTag,
                                "HyOS MiGlass callback %zu failed (%d)", index, status);
            for (std::size_t count = index + 1; count > 0;) {
                retained |= !hooks[--count].restore(backend);
            }
            if (!retained) {
                engine = {};
            }
            return false;
        }
    }
    replacementActive.store(true, std::memory_order_release);
    if (diagnostics) {
        __android_log_print(ANDROID_LOG_INFO, kLogTag, "Installed HyOS Glasmio Glass material (%s engine)",
                            interfaceAddress ? "app-linked" : "preloaded");
    }
    return true;
}

void* onAppSymbolLookup(void* handle, const char* symbol) {
    const auto lookup = reinterpret_cast<LookupSymbol>(originalLookupSymbol);
    if (handle == RTLD_DEFAULT || handle == RTLD_NEXT || !symbol ||
        std::strcmp(symbol, "app_entry_point") != 0 ||
        replacementActive.load(std::memory_order_acquire)) {
        // Bionic uses the original return address to select a namespace.
        [[clang::musttail]] return lookup(handle, symbol);
    }

    void* entry = lookup(handle, symbol);
    if (entry) {
        // The explicit handle sees the app's dependency, even if a preloaded
        // engine with the same SONAME is also present in another namespace.
        const void* interfaceAddress = lookup(handle, "HYPER_FLUTTER_INTERFACE");
        if (!interfaceAddress) {
            dlerror();
        }
        installResolvedEngine(deferredBackend, interfaceAddress);
    }
    return entry;
}

int findAppRuntime(dl_phdr_info* image, std::size_t, void* result) {
    if (imageName(*image) != kAppRuntimeName) {
        return 0;
    }
    *static_cast<void**>(result) = reinterpret_cast<void*>(image->dlpi_addr);
    return 1;
}

} // namespace

void installHyosGlassMaterial(float clarity, GlassHookBackend backend, HyosPltHook pltHook,
                              const SharedClarityPage* sharedClarity) {
    fallbackTintAdjustment.store(glassTintAdjustment(clarity), std::memory_order_relaxed);
    sharedClarityPage.store(sharedClarity, std::memory_order_release);
    if (pltHook) {
        void* runtime = nullptr;
        dl_iterate_phdr(findAppRuntime, &runtime);
        if (runtime) {
            deferredBackend = backend;
            if (pltHook(runtime, "dlsym", reinterpret_cast<void*>(onAppSymbolLookup),
                        &originalLookupSymbol) == 0) {
                return;
            }
        }
    }
    // Some runtimes do not expose the native app entry lookup from this library.
    installResolvedEngine(backend, nullptr);
}

} // namespace hyperapple
