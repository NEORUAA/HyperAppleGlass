// SPDX-License-Identifier: Apache-2.0
#include "glass_hooks.h"

#include "demo_renderer.h"
#include "inline_hook.h"

#include <android/log.h>
#include <dobby.h>
#include <sys/mman.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstring>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace hyperapple {
namespace {

constexpr char kLogTag[] = "HyperAppleGlass";
constexpr std::size_t kOwner = 0x10;
constexpr std::size_t kOwnerRenderNode = 0x8;
constexpr std::size_t kOwnerState = 0xb8;
constexpr std::size_t kMaterialType = 0x24;
constexpr std::uint32_t kGlassMaterial = 5;
constexpr std::uint32_t kCustomGlassMaterial = 6;
constexpr std::size_t kSnapshot = 0x28;
constexpr std::size_t kSecondSnapshot = 0x30;
constexpr std::size_t kAlternativeDestination = 0x30;
constexpr std::size_t kSource = 0x40;
constexpr std::size_t kMaterialContainer = 0xf8;
constexpr std::size_t kAlternativeDestinationFlag = 0x15f;
constexpr std::size_t kContainerRawSnapshot = 0x3d0;
constexpr std::size_t kContainerMask = 0x3d8;
constexpr std::size_t kContainerExtend = 0x51c;
constexpr std::size_t kContainerMaterial = 0x560;
constexpr std::size_t kExtendX = 8;
constexpr std::size_t kExtendY = 12;
constexpr std::size_t kExtendScale = 16;
constexpr std::size_t kGlassParameters = 1040;
constexpr std::size_t kLuminanceCurve = 0;
constexpr std::size_t kLuminanceAmount = 16;
constexpr std::size_t kSaturation = 20;
constexpr std::size_t kBrightness = 24;
constexpr std::size_t kDarker = 28;
constexpr std::size_t kDarkerRange = 32;
constexpr std::size_t kTint = 44;
constexpr std::size_t kInnerColorWhite = 60;
constexpr std::size_t kInnerColorMix = 64;
constexpr std::size_t kColorPow = 68;
constexpr std::size_t kOverallAlpha = 72;
constexpr std::size_t kShapeEdge = 76;
constexpr std::size_t kBackdropSaturation = 132;
constexpr std::size_t kBackdropBrightness = 136;
constexpr std::size_t kBurn = 140;
constexpr std::size_t kUnshade = 144;
constexpr std::size_t kClipBounds = 172;
constexpr std::size_t kUseOutlineClip = 421;
constexpr std::size_t kNodeOutline = 0xb8;
constexpr std::size_t kOutlineMode = 0x4;
constexpr std::size_t kOutlineRect = 0x8;
constexpr std::size_t kOutlineRadius = 0x18;
constexpr std::size_t kOutlinePath = 0x20;
constexpr std::size_t kOutlineHasPath = 0x30;
constexpr std::string_view kControlCenterContainer = "ControlCenterContainer";
constexpr std::string_view kCombinedShadeContainer = "NotificationShadeWindowView";
constexpr std::string_view kNotificationContainer = "SharedNotificationContainer";
constexpr std::array<std::string_view, 6> kShadeBackdropNodes{
    kCombinedShadeContainer, kControlCenterContainer, kNotificationContainer,
    "ControlCenterWindowViewImpl", "ShadeBackgroundView", "BlurProviderView",
};
constexpr float kBackdropRadiusScale = 0.45f;

std::atomic<bool> active;
void* originalMake;
void* originalDraw;
void* originalMakeCustom;
void* originalDrawClock;
void* originalClear;
void* originalClearCustom;
void* originalDestroy;
void* originalSetBackgroundBlurRadius;
JavaVM* javaVm;
bool diagnostics;
bool shadeMaterialsEnabled;
bool discoverWindowBackdrops;
std::atomic<float> fallbackTintAdjustment;
std::atomic<const SharedClarityPage*> sharedClarityPage;

float currentTintAdjustment() {
    if (const auto clarity = readSharedClarity(sharedClarityPage.load(std::memory_order_acquire))) {
        return glassTintAdjustment(*clarity);
    }
    return fallbackTintAdjustment.load(std::memory_order_relaxed);
}

enum class WindowBackdrop { Unregistered, Registered, Blurred };

struct WindowBackdrops {
    std::mutex mutex;
    std::unordered_map<std::uint64_t, WindowBackdrop> nodes;
    std::atomic<std::uint64_t> revision = 0;
};

WindowBackdrops windowBackdrops;

std::uint64_t windowBackdropId(const void* node) {
    return discoverWindowBackdrops && node && windowBackdrops.revision.load(std::memory_order_acquire)
        ? demoHwui.shade.renderNodeId(node) : 0;
}

WindowBackdrop windowBackdrop(std::uint64_t nodeId) {
    if (!nodeId) {
        return WindowBackdrop::Unregistered;
    }
    struct Memo {
        std::uint64_t revision = 0;
        std::uint64_t nodeId = 0;
        WindowBackdrop role = WindowBackdrop::Unregistered;
    };
    thread_local std::array<Memo, 8> memos;
    const auto revision = windowBackdrops.revision.load(std::memory_order_acquire);
    auto& memo = memos[nodeId % memos.size()];
    if (memo.revision != revision || memo.nodeId != nodeId) {
        const std::lock_guard lock(windowBackdrops.mutex);
        const auto it = windowBackdrops.nodes.find(nodeId);
        memo = {windowBackdrops.revision.load(std::memory_order_relaxed), nodeId,
                it == windowBackdrops.nodes.end() ? WindowBackdrop::Unregistered : it->second};
    }
    return memo.role;
}

void markWindowBackdropBlurred(std::uint64_t nodeId) {
    const std::lock_guard lock(windowBackdrops.mutex);
    const auto it = windowBackdrops.nodes.find(nodeId);
    if (it != windowBackdrops.nodes.end() && it->second == WindowBackdrop::Registered) {
        it->second = WindowBackdrop::Blurred;
        windowBackdrops.revision.fetch_add(1, std::memory_order_release);
    }
}

template<typename T>
T read(const void* base, std::size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const std::byte*>(base) + offset, sizeof(value));
    return value;
}

std::string_view property(const char* name, char (&buffer)[PROP_VALUE_MAX]) {
    return {buffer, static_cast<std::size_t>(__system_property_get(name, buffer))};
}

std::string_view debugMaterialOverride(char (&value)[PROP_VALUE_MAX]) {
    return diagnostics ? property("persist.hyperappleglass.material", value) : std::string_view{};
}

struct DisplayConfiguration {
    float density = 1.0f;
    bool dark = false;
};

DisplayConfiguration defaultConfiguration;

struct JavaConfigMethods {
    jclass resourcesClass = nullptr;
    jmethodID getSystem = nullptr;
    jmethodID getConfiguration = nullptr;
    jfieldID densityDpi = nullptr;
    jfieldID uiMode = nullptr;
};

const JavaConfigMethods* configurationMethods(JNIEnv* env) {
    static std::mutex mutex;
    static JavaConfigMethods methods;
    const std::lock_guard lock(mutex);
    if (methods.resourcesClass) {
        return &methods;
    }
    const auto resources = env->FindClass("android/content/res/Resources");
    const auto config = resources ? env->FindClass("android/content/res/Configuration") : nullptr;
    if (!config) {
        return nullptr;
    }
    JavaConfigMethods next;
    next.getSystem = env->GetStaticMethodID(resources, "getSystem", "()Landroid/content/res/Resources;");
    if (!next.getSystem) return nullptr;
    next.getConfiguration = env->GetMethodID(resources, "getConfiguration", "()Landroid/content/res/Configuration;");
    if (!next.getConfiguration) return nullptr;
    next.densityDpi = env->GetFieldID(config, "densityDpi", "I");
    if (!next.densityDpi) return nullptr;
    next.uiMode = env->GetFieldID(config, "uiMode", "I");
    if (!next.uiMode) return nullptr;
    next.resourcesClass = static_cast<jclass>(env->NewGlobalRef(resources));
    if (!next.resourcesClass) return nullptr;
    methods = next;
    return &methods;
}

void loadJavaConfiguration(DisplayConfiguration& config) {
    if (!javaVm) {
        return;
    }
    JNIEnv* env = nullptr;
    const auto status = javaVm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    const bool attach = status == JNI_EDETACHED;
    if ((attach && javaVm->AttachCurrentThreadAsDaemon(&env, nullptr) != JNI_OK) || !env) {
        return;
    }
    if (!env->ExceptionCheck()) {
        if (env->PushLocalFrame(8) == JNI_OK) {
            if (const auto* methods = configurationMethods(env)) {
                const auto resources = env->CallStaticObjectMethod(methods->resourcesClass, methods->getSystem);
                const auto value = resources && !env->ExceptionCheck()
                    ? env->CallObjectMethod(resources, methods->getConfiguration) : nullptr;
                if (value && !env->ExceptionCheck()) {
                    const int dpi = env->GetIntField(value, methods->densityDpi);
                    if (dpi >= 20 && dpi <= 2560) {
                        config.density = dpi / 160.0f;
                    }
                    config.dark = (env->GetIntField(value, methods->uiMode) & 0x30) == 0x20;
                }
            }
            env->PopLocalFrame(nullptr);
        }
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
    }
    if (attach) {
        javaVm->DetachCurrentThread();
    }
}

DisplayConfiguration displayConfiguration() {
    using Clock = std::chrono::steady_clock;
    thread_local DisplayConfiguration configuration = defaultConfiguration;
    thread_local Clock::time_point expires = Clock::time_point::min();
    thread_local std::uint32_t calls = 0;
    if (expires == Clock::time_point::min() || (++calls & 31u) == 0u) {
        const auto now = Clock::now();
        if (now >= expires) {
            loadJavaConfiguration(configuration);
            expires = now + std::chrono::seconds(2);
        }
    }
    return configuration;
}

enum class ReplayMaterial { Unsupported, Null, Self, Owner, Container };

ReplayMaterial replayMaterial(const void* material, const void* self, const void* owner) {
    if (!material) return ReplayMaterial::Null;
    if (material == self) return ReplayMaterial::Self;
    if (material == owner) return ReplayMaterial::Owner;
    return ReplayMaterial::Unsupported;
}

struct Capture {
    const void* material = nullptr;
    const void* owner = nullptr;
    const void* processed = nullptr;
    std::uint32_t processedId = 0;
    void* context = nullptr;
    DemoImageRef backdrop;
    float scale = 0.0f;
    ReplayMaterial replay = ReplayMaterial::Unsupported;
    // Compared only against the live owning slot. Never converted back to a pointer.
    std::uintptr_t materialIdentity = 0;
    std::uintptr_t containerIdentity = 0;

    bool bypassed() const { return replay != ReplayMaterial::Unsupported; }
};

struct Captures {
    std::array<Capture, 64> entries;
    std::size_t next = 0;

    Capture* find(const void* material) {
        for (auto& entry : entries) {
            if (entry.material == material) {
                return &entry;
            }
        }
        return nullptr;
    }

    Capture* writableSlot(const void* material) {
        if (auto* entry = find(material)) return entry;
        for (auto& entry : entries) {
            if (!entry.material) return &entry;
        }
        // Only optional raw-image caches may be evicted. A deferred make is
        // still responsible for a future OEM fallback.
        for (std::size_t i = 0; i < entries.size(); ++i) {
            auto& entry = entries[next];
            next = (next + 1) % entries.size();
            if (!entry.bypassed()) return &entry;
        }
        return nullptr;
    }

    void clear(const void* material) {
        if (auto* entry = find(material)) {
            *entry = {};
        }
    }
};

thread_local Captures captures;

struct ClockBackdrop {
    void* context;
    void* image;
    std::uint8_t alpha;
    DemoMaterial material;
};

thread_local const ClockBackdrop* clockBackdrop;

bool shouldReport(std::atomic<unsigned>& counter) {
    return diagnostics && counter.fetch_add(1, std::memory_order_relaxed) < 24;
}

enum class GlassPath { Background, Clock };

void reportMaterialFallback(GlassPath path, const char* reason) {
    static std::array<std::atomic<unsigned>, 2> reports;
    if (shouldReport(reports[static_cast<std::size_t>(path)])) {
        __android_log_print(ANDROID_LOG_DEBUG, kLogTag, "Materials fallback %s: %s",
                            path == GlassPath::Background ? "background" : "custom", reason);
    }
}

bool materialHasOptics(const void* parameters, GlassPath path) {
    const float edge = read<float>(parameters, kShapeEdge);
    if (!std::isfinite(edge) || edge <= 0.001f) {
        reportMaterialFallback(path, "inactive optical edge");
        return false;
    }
    const float unshade = read<float>(parameters, kUnshade);
    if (!std::isfinite(unshade) || 1.0f - unshade <= 0.000001f) {
        reportMaterialFallback(path, "solid material");
        return false;
    }
    return true;
}

DemoImageRef retainImage(void* image) {
    DemoImageRef result;
    if (image) {
        // The verified SkImage ABI stores SkRefCntBase::fRefCnt after its vptr.
        auto* refs = reinterpret_cast<std::uint32_t*>(static_cast<std::byte*>(image) + sizeof(void*));
        __atomic_fetch_add(refs, 1, __ATOMIC_RELAXED);
        result.object = image;
    }
    return result;
}

bool matchesImage(const void* image, const void* expected, std::uint32_t uniqueId) {
    return image && image == expected && read<std::uint32_t>(image, kDemoImageUniqueIdOffset) == uniqueId;
}

const void* materialContainerOwner(const void* state) {
    const auto* ref = read<void*>(state, kMaterialContainer);
    return ref ? read<void*>(ref, kOwner) : nullptr;
}

void* liveContainerState(const void* owner) {
    const auto* state = owner ? read<void*>(owner, kOwnerState) : nullptr;
    const auto* containerOwner = state ? materialContainerOwner(state) : nullptr;
    return containerOwner ? read<void*>(containerOwner, kOwnerState) : nullptr;
}

DemoMaterial selectMaterial(const void* containerOwner) {
    if ((!shadeMaterialsEnabled && !discoverWindowBackdrops) || !containerOwner) {
        return DemoMaterial::GlassButton;
    }
    const auto* node = read<void*>(containerOwner, kOwnerRenderNode);
    const bool shade = shadeMaterialsEnabled &&
        std::ranges::find(kShadeBackdropNodes, demoHwui.shade.renderNodeName(node)) != kShadeBackdropNodes.end();
    const bool window = !shade && windowBackdrop(windowBackdropId(node)) == WindowBackdrop::Blurred;
    // All optical layers sampling the same page backdrop share one material.
    return shade || window ? DemoMaterial::RegularMedium : DemoMaterial::GlassButton;
}

bool setBackgroundBlurRadius(void* node, int radius) {
    using Original = bool (*)(void*, int);
    if (radius > 0) {
        const auto name = shadeMaterialsEnabled ? demoHwui.shade.renderNodeName(node) : std::string_view{};
        const bool shade = shadeMaterialsEnabled &&
            (name == kControlCenterContainer || name == kNotificationContainer || name == kCombinedShadeContainer);
        const auto windowId = shade ? 0 : windowBackdropId(node);
        const auto window = windowBackdrop(windowId);
        if (window == WindowBackdrop::Registered) {
            // Transitions can send zero between frames. Keep the material tied to the
            // backdrop's identity for the lifetime of the window.
            markWindowBackdropBlurred(windowId);
        }
        if (shade || window != WindowBackdrop::Unregistered) {
            char value[PROP_VALUE_MAX]{};
            if (debugMaterialOverride(value) != "oem") {
                const int adjusted = std::max(1, static_cast<int>(std::lround(radius * kBackdropRadiusScale)));
                static std::atomic<unsigned> reports;
                if (diagnostics && (radius >= 120 || reports.fetch_add(1, std::memory_order_relaxed) < 24)) {
                    const auto label = shade ? name : demoHwui.shade.renderNodeName(node);
                    __android_log_print(ANDROID_LOG_DEBUG, kLogTag, "%s background %.*s radius %d -> %d",
                                        shade ? "Shade" : "Window",
                                        static_cast<int>(label.size()), label.empty() ? "" : label.data(), radius, adjusted);
                }
                radius = adjusted;
            }
        }
    }
    return reinterpret_cast<Original>(originalSetBackgroundBlurRadius)(node, radius);
}

void* recordingContext(const void* canvas) {
    const auto* table = read<void*>(canvas, 0);
    return read<void* (*)(const void*)>(table, demoHwui.recordingContextOffset)(canvas);
}

const Capture* matchingCapture(const void* self, const void* owner, const void* processed) {
    const auto* capture = captures.find(self);
    return capture && capture->owner == owner &&
        matchesImage(processed, capture->processed, capture->processedId) ? capture : nullptr;
}

bool canBypassBackgroundMake(const void* owner);

using MakeBackground = void (*)(void*, void*, void**, float, void*);

void finishDeferredMake(void* self, void* context) {
    auto* capture = captures.find(self);
    if (!capture || !capture->bypassed()) return;
    if (!context) return;
    auto deferred = std::exchange(*capture, {});
    auto* owner = read<void*>(self, kOwner);
    if (owner != deferred.owner || context != deferred.context) return;
    void* material = nullptr;
    if (deferred.replay == ReplayMaterial::Container) {
        const auto* container = liveContainerState(owner);
        if (!container || reinterpret_cast<std::uintptr_t>(container) != deferred.containerIdentity) return;
        // makeElementMaterial borrows its MiMaterial* from this owning sp and
        // takes its input image from the same container state on the render thread.
        material = read<void*>(container, kContainerMaterial);
        void* raw = read<void*>(container, kContainerRawSnapshot);
        if (!material || !raw) return;
        if (reinterpret_cast<std::uintptr_t>(material) != deferred.materialIdentity || raw != deferred.backdrop.object) {
            // This is a new generation. Rebuild the live pair, never the old
            // image with the replacement material. The native caller uses 0 scale.
            deferred.backdrop = retainImage(raw);
        }
    } else {
        if (deferred.replay == ReplayMaterial::Self) material = self;
        if (deferred.replay == ReplayMaterial::Owner) material = owner;
    }
    reinterpret_cast<MakeBackground>(originalMake)(self, context, &deferred.backdrop.object,
                                                   deferred.scale, material);
}

// The incoming sk_sp belongs to the OEM caller. Keep its own immutable image
// reference across OEM composition and forward the same indirect argument.
void onMake(void* self, void* context, void** backdrop, float scale, void* material) {
    using Original = void (*)(void*, void*, void**, float, void*);
    if (!active.load(std::memory_order_acquire)) {
        reinterpret_cast<Original>(originalMake)(self, context, backdrop, scale, material);
        return;
    }
    const auto type = read<std::uint32_t>(self, kMaterialType);
    const bool glass = type == kGlassMaterial || type == kCustomGlassMaterial;
    auto image = glass && backdrop && context ? retainImage(*backdrop) : DemoImageRef{};
    if (type == kGlassMaterial && context && demoHwui.recordingContextOffset != 0) {
        const auto* owner = read<void*>(self, kOwner);
        auto replay = replayMaterial(material, self, owner);
        const auto* pending = image ? nullptr : captures.find(self);
        const void* container = nullptr;
        if (replay == ReplayMaterial::Unsupported && scale == 0.0f) {
            container = liveContainerState(owner);
            if (container && material == read<void*>(container, kContainerMaterial)) {
                const auto* raw = read<void*>(container, kContainerRawSnapshot);
                // A null input can reuse only the exact raw and material pair
                // from the preceding make on this same live container.
                if (image ? image.object == raw :
                    pending && pending->replay == ReplayMaterial::Container &&
                    pending->containerIdentity == reinterpret_cast<std::uintptr_t>(container) &&
                    pending->materialIdentity == reinterpret_cast<std::uintptr_t>(material) &&
                    pending->backdrop.object == raw) {
                    replay = ReplayMaterial::Container;
                }
            }
        }
        const bool eligible = replay != ReplayMaterial::Unsupported && canBypassBackgroundMake(owner);
        auto* slot = eligible && image ? captures.writableSlot(self) : nullptr;
        if (diagnostics && image) {
            const auto* node = owner ? read<void*>(owner, kOwnerRenderNode) : nullptr;
            const auto name = demoHwui.shade.renderNodeName(node);
            const bool notification = name == "NotificationBackgroundView";
            static std::array<std::array<std::atomic<unsigned>, 5>, 2> reports{};
            if (shouldReport(reports[notification][static_cast<unsigned>(replay)])) {
                constexpr std::array names{"other", "null", "self", "owner", "container-slot"};
                __android_log_print(ANDROID_LOG_INFO, kLogTag, "MiGlass make owner=%.*s material=%s bypass=%d",
                                    static_cast<int>(name.size()), name.empty() ? "" : name.data(),
                                    names[static_cast<unsigned>(replay)], slot != nullptr);
            }
        }
        if (eligible) {
            if (slot) {
                // Preserve any already-published OEM fallback if the container
                // goes away before a fresh draw. A successful replacement does not use it.
                Capture entry;
                entry.material = self;
                entry.owner = owner;
                entry.context = context;
                entry.backdrop = std::move(image);
                entry.scale = scale;
                entry.replay = replay;
                entry.materialIdentity = reinterpret_cast<std::uintptr_t>(material);
                entry.containerIdentity = reinterpret_cast<std::uintptr_t>(container);
                *slot = std::move(entry);
                return;
            }
            if (pending && pending->replay == replay && pending->owner == owner &&
                pending->context == context && pending->scale == scale && pending->backdrop) {
                return;
            }
        }
        // A null fresh snapshot asks the OEM to reuse its last blur. Prepare
        // that pending generation before forwarding a changed make request.
        if (!image) finishDeferredMake(self, context);
    }
    reinterpret_cast<Original>(originalMake)(self, context, backdrop, scale, material);
    if (!glass) {
        return;
    }
    const auto* owner = read<void*>(self, kOwner);
    const auto* processed = read<void*>(self, kSnapshot);
    if (!owner || !processed || !read<void*>(self, kSecondSnapshot)) {
        captures.clear(self);
        return;
    }
    if (!image) {
        // The stock compositor may reuse its cached blur with a null fresh
        // snapshot. The old raw image is usable only for the same generation.
        const auto* existing = captures.find(self);
        if (!existing || existing->owner != owner || existing->context != context ||
            !matchesImage(processed, existing->processed, existing->processedId)) {
            captures.clear(self);
        }
        return;
    }
    static std::atomic<unsigned> reports;
    if (shouldReport(reports)) {
        __android_log_print(ANDROID_LOG_INFO, kLogTag, "MiGlass capture type=%u %dx%d scale=%.3f",
                            type, demoImageWidth(image.object), demoImageHeight(image.object), scale);
    }
    Capture entry;
    entry.material = self;
    entry.owner = owner;
    entry.processed = processed;
    entry.processedId = read<std::uint32_t>(processed, kDemoImageUniqueIdOffset);
    entry.context = context;
    entry.backdrop = std::move(image);
    if (auto* slot = captures.writableSlot(self)) *slot = std::move(entry);
}

void onClear(void* self) {
    captures.clear(self);
    reinterpret_cast<void (*)(void*)>(originalClear)(self);
}

void onClearCustom(void* self) {
    captures.clear(self);
    reinterpret_cast<void (*)(void*)>(originalClearCustom)(self);
}

void onDestroy(void* self) {
    captures.clear(self);
    reinterpret_cast<void (*)(void*)>(originalDestroy)(self);
}

void onMakeCustom(void* self, void* context, void** normals, void* material, std::uint8_t alpha) {
    using Original = void (*)(void*, void*, void**, void*, std::uint8_t);
    const auto original = reinterpret_cast<Original>(originalMakeCustom);
    const auto* previous = std::exchange(clockBackdrop, nullptr);
    if (!active.load(std::memory_order_acquire) || !context || !normals || !*normals ||
        read<std::uint32_t>(self, kMaterialType) != kCustomGlassMaterial) {
        original(self, context, normals, material, alpha);
        clockBackdrop = previous;
        return;
    }
    const auto* owner = read<void*>(self, kOwner);
    const auto* state = owner ? read<void*>(owner, kOwnerState) : nullptr;
    const auto* containerOwner = state ? materialContainerOwner(state) : nullptr;
    const auto* container = containerOwner ? read<void*>(containerOwner, kOwnerState) : nullptr;
    const auto* capture = matchingCapture(self, owner, read<void*>(self, kSnapshot));
    auto backing = retainImage(capture && capture->context == context ? capture->backdrop.object :
        (container ? read<void*>(container, kContainerRawSnapshot) : nullptr));
    const ClockBackdrop backdrop{context, backing.object, alpha, selectMaterial(containerOwner)};
    // Native publishes the offscreen image through its existing SkImage slots,
    // including the direct ImageRect path that skips onDrawCustom.
    clockBackdrop = &backdrop;
    original(self, context, normals, material, alpha);
    clockBackdrop = previous;
}

struct OutlineShape {
    std::array<float, 4> radii{};
    DemoRect bounds{};
    const void* clipPath = nullptr;
};

bool readOutline(const void* node, OutlineShape& result) {
    const auto* outline = static_cast<const std::byte*>(node) + kNodeOutline;
    const auto mode = read<int>(outline, kOutlineMode);
    if (mode == 3) {
        result.radii.fill(read<float>(outline, kOutlineRadius));
        result.bounds = read<DemoRect>(outline, kOutlineRect);
    } else if (mode == 2 && (read<std::uint8_t>(outline, kOutlineHasPath) & 1)) {
        struct PathBounds {
            DemoRect bounds;
            std::array<std::array<float, 2>, 4> radii;
            int type;
            std::uint32_t flags;
            bool hasValue;
        };
        static_assert(offsetof(PathBounds, hasValue) == kDemoRRectOptionalEngagedOffset &&
                      sizeof(PathBounds) == kDemoRRectOptionalSize);
        const auto* path = read<void*>(outline, kOutlinePath);
        if (path) {
            const auto rounded = reinterpret_cast<PathBounds (*)(const void*)>(demoHwui.pathDataAsRRect)(path);
            if (rounded.hasValue) {
                result.bounds = rounded.bounds;
                for (std::size_t corner = 0; corner < result.radii.size(); ++corner) {
                    const auto [rx, ry] = rounded.radii[corner];
                    // The analytic material takes one circular radius per corner.
                    // The OEM draw retains both axes of an elliptical outline.
                    if (rx != ry) {
                        return false;
                    }
                    result.radii[corner] = rx;
                }
            } else {
                result.clipPath = static_cast<const std::byte*>(outline) + kOutlinePath;
            }
        }
    }
    return true;
}

bool validRect(const DemoRect& rect) {
    return std::isfinite(rect.left) && std::isfinite(rect.top) && std::isfinite(rect.right) &&
           std::isfinite(rect.bottom) && rect.width() > 0.0f && rect.height() > 0.0f;
}

DemoRect mapRect(const DemoRect& rect, const DemoRect& source, const DemoRect& destination) {
    const float sx = destination.width() / source.width();
    const float sy = destination.height() / source.height();
    return {destination.left + (rect.left - source.left) * sx, destination.top + (rect.top - source.top) * sy,
            destination.left + (rect.right - source.left) * sx, destination.top + (rect.bottom - source.top) * sy};
}

float unitFraction(float value, float fallback = 0.0f) {
    return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : fallback;
}

float finiteValue(float value, float fallback) {
    return std::isfinite(value) ? value : fallback;
}

MiGlassColor readMiGlassColor(const void* parameters, GlassPath path) {
    MiGlassColor color;
    color.tint = read<std::array<float, 4>>(parameters, kTint);
    for (auto& value : color.tint) {
        value = finiteValue(value, 0.0f);
    }
    // Tint weights can exceed one, for example on active Control Center tiles.
    color.tintBackdrop = {finiteValue(read<float>(parameters, kInnerColorWhite), 1.0f),
                          finiteValue(read<float>(parameters, kInnerColorMix), 0.0f),
                          finiteValue(read<float>(parameters, kBackdropSaturation), 1.0f),
                          finiteValue(read<float>(parameters, kBackdropBrightness), 0.0f)};
    const float exponent = std::max(0.0f, finiteValue(read<float>(parameters, kColorPow), 1.0f));
    color.tone = {finiteValue(read<float>(parameters, kSaturation), 1.0f),
                  finiteValue(read<float>(parameters, kBrightness), 0.0f),
                  path == GlassPath::Background && std::abs(exponent - 1.0f) <= .001f ? 1.0f : exponent,
                  unitFraction(read<float>(parameters, kUnshade))};
    const auto points = read<std::array<float, 4>>(parameters, kLuminanceCurve);
    const auto range = read<std::array<float, 2>>(parameters, kDarkerRange);
    const auto amount = finiteValue(read<float>(parameters, kLuminanceAmount), 0.0f);
    if (amount != 0.0f && std::ranges::all_of(points, [](float p) { return std::isfinite(p); })) {
        const auto [p0, p1, p2, p3] = points;
        color.luminanceCurve = {p3 + 3 * p1 - p0 - 3 * p2, 3 * (p0 - 2 * p1 + p2), 3 * (p1 - p0), p0};
        color.luminance[0] = amount;
        color.luminance[1] = path == GlassPath::Clock ? 1.0f : 0.0f;
    }
    color.luminance[2] = finiteValue(range[0], 0.0f);
    color.luminance[3] = finiteValue(range[1], 1.0f);
    color.tintFilter = {std::max(.5f, finiteValue(read<float>(parameters, kBurn), 1.0f)),
                        finiteValue(read<float>(parameters, kDarker), 0.0f)};
    return color;
}

DemoRect backgroundRect(const DemoRect& source, const DemoRect& destination, const void* extend, float scale) {
    const float left = (source.left + source.right) * 0.5f +
        (read<int>(extend, kExtendX) - destination.width() * 0.5f) * scale;
    const float top = (source.top + source.bottom) * 0.5f +
        (read<int>(extend, kExtendY) - destination.height() * 0.5f) * scale;
    return {left, top, left + destination.width() * scale, top + destination.height() * scale};
}

DemoRect shiftedRect(const DemoRect& rect, float dx, float dy) {
    return {rect.left + dx, rect.top + dy, rect.right + dx, rect.bottom + dy};
}

float materialAlpha(const void* parameters, std::uint8_t alpha) {
    const float opacity = unitFraction(read<float>(parameters, kOverallAlpha), 1.0f);
    return opacity * (alpha / 255.0f);
}

bool canBypassBackgroundMake(const void* owner) {
    if (!owner) {
        return false;
    }
    char propertyValue[PROP_VALUE_MAX]{};
    if (debugMaterialOverride(propertyValue) == "oem") {
        return false;
    }
    const auto* state = read<void*>(owner, kOwnerState);
    const auto* node = read<void*>(owner, kOwnerRenderNode);
    if (!state || !node) {
        return false;
    }
    const auto* parameters = static_cast<const std::byte*>(state) + kGlassParameters;
    if (!materialHasOptics(parameters, GlassPath::Background)) {
        return false;
    }
    const auto* containerOwner = materialContainerOwner(state);
    const auto* container = containerOwner ? read<void*>(containerOwner, kOwnerState) : nullptr;
    if (!container) {
        return false;
    }
    const bool alternative = read<std::uint8_t>(state, kAlternativeDestinationFlag) != 0;
    const auto internal = read<DemoRect>(state, alternative ? kAlternativeDestination : 0);
    const auto source = read<DemoRect>(state, kSource);
    const auto* extend = static_cast<const std::byte*>(container) + kContainerExtend;
    const float extScale = read<float>(extend, kExtendScale);
    if (!validRect(internal) || !validRect(source) || !std::isfinite(extScale) || extScale <= 0.0f) {
        return false;
    }
    OutlineShape outline;
    if (!readOutline(node, outline) ||
        !std::ranges::all_of(outline.radii, [](float r) { return std::isfinite(r) && r >= 0.0f; })) {
        return false;
    }
    auto drawn = (read<std::uint8_t>(state, kUseOutlineClip) & 0x20) != 0
        ? outline.bounds : read<DemoRect>(parameters, kClipBounds);
    if (!validRect(drawn) || drawn.width() * drawn.height() <= 1.0f) {
        drawn = internal;
    }
    if (!validRect(drawn) || drawn.width() > 8192.0f || drawn.height() > 8192.0f) {
        return false;
    }
    const auto background = backgroundRect(source, internal, extend, extScale);
    if (!validRect(mapRect(drawn, internal, background))) {
        return false;
    }
    const auto config = displayConfiguration();
    return std::isfinite(config.density) && config.density >= 0.125f && config.density <= 16.0f;
}

bool drawGlass(void* self, void* canvas, std::uint8_t alpha) {
    if (!canvas || read<std::uint32_t>(self, kMaterialType) != kGlassMaterial) {
        return false;
    }
    char propertyValue[PROP_VALUE_MAX]{};
    const auto preset = debugMaterialOverride(propertyValue);
    if (preset == "oem") {
        return false;
    }
    const auto* owner = read<void*>(self, kOwner);
    const auto* processed = read<void*>(self, kSnapshot);
    const auto* existing = captures.find(self);
    const bool bypassed = existing && existing->bypassed() && existing->owner == owner && existing->backdrop;
    if (!owner || (!bypassed && (!processed || !read<void*>(self, kSecondSnapshot)))) {
        static std::atomic<unsigned> reports;
        if (shouldReport(reports)) {
            __android_log_write(ANDROID_LOG_INFO, kLogTag, "MiGlass draw missing native images");
        }
        return false;
    }
    const auto* state = read<void*>(owner, kOwnerState);
    const auto* node = read<void*>(owner, kOwnerRenderNode);
    if (!state || !node) {
        return false;
    }
    const auto* parameters = static_cast<const std::byte*>(state) + kGlassParameters;
    if (!materialHasOptics(parameters, GlassPath::Background)) {
        return false;
    }
    const auto* containerOwner = materialContainerOwner(state);
    const auto* container = containerOwner ? read<void*>(containerOwner, kOwnerState) : nullptr;
    if (!container) {
        static std::atomic<unsigned> reports;
        if (shouldReport(reports)) {
            __android_log_write(ANDROID_LOG_INFO, kLogTag, "MiGlass draw has no container");
        }
        return false;
    }
    if (bypassed && existing->replay == ReplayMaterial::Container &&
        (reinterpret_cast<std::uintptr_t>(container) != existing->containerIdentity ||
         reinterpret_cast<std::uintptr_t>(read<void*>(container, kContainerMaterial)) != existing->materialIdentity ||
         read<void*>(container, kContainerRawSnapshot) != existing->backdrop.object)) {
        return false;
    }
    const auto* capture = bypassed ? existing : matchingCapture(self, owner, processed);
    const bool captured = capture != nullptr;
    auto fallback = captured || !demoHwui.recordingContextOffset ? DemoImageRef{}
        : retainImage(read<void*>(container, kContainerRawSnapshot));
    void* image = captured ? capture->backdrop.object : fallback.object;
    void* context = captured ? capture->context : (image ? recordingContext(canvas) : nullptr);
    if (!image || !context) {
        static std::atomic<unsigned> reports;
        if (shouldReport(reports)) {
            __android_log_write(ANDROID_LOG_INFO, kLogTag, "MiGlass draw missing raw capture");
        }
        return false;
    }
    const bool alternative = read<std::uint8_t>(state, kAlternativeDestinationFlag) != 0;
    const auto internal = read<DemoRect>(state, alternative ? kAlternativeDestination : 0);
    const auto source = read<DemoRect>(state, kSource);
    const auto* extend = static_cast<const std::byte*>(container) + kContainerExtend;
    const float scale = read<float>(extend, kExtendScale);
    if (!validRect(internal) || !validRect(source) || !std::isfinite(scale) || scale <= 0.0f) {
        return false;
    }
    OutlineShape outline;
    if (!readOutline(node, outline)) {
        return false;
    }
    auto drawn = (read<std::uint8_t>(state, kUseOutlineClip) & 0x20) != 0
        ? outline.bounds : read<DemoRect>(parameters, kClipBounds);
    if (!validRect(drawn) || drawn.width() * drawn.height() <= 1.0f) {
        drawn = internal;
    }
    if (!std::ranges::all_of(outline.radii, [](float radius) {
        return std::isfinite(radius) && radius >= 0.0f;
    })) {
        return false;
    }
    const auto background = backgroundRect(source, internal, extend, scale);
    const auto projected = mapRect(drawn, internal, background);
    const DemoBackdrop backdrop{context, image, projected};
    const auto paintAlpha = materialAlpha(parameters, alpha);
    if (paintAlpha == 0.0f) {
        return renderDemoGlass(canvas, backdrop, drawn, {}, paintAlpha, {});
    }

    DemoGlassShape shape;
    shape.pressMask = read<void*>(container, kContainerMask);
    if (shape.pressMask) {
        // The OEM press image uses the backdrop offset divided by its scale,
        // while the press raster itself stays in view pixel coordinates.
        shape.pressMaskSource = shiftedRect(drawn, background.left / scale - internal.left,
                                           background.top / scale - internal.top);
    }
    const auto config = displayConfiguration();
    DemoMaterialInputs inputs;
    inputs.material = selectMaterial(containerOwner);
    inputs.tintAdjustment = currentTintAdjustment();
    shape.color = readMiGlassColor(parameters, GlassPath::Background);
    inputs.density = config.density;
    inputs.dark = config.dark;
    inputs.cornerRadii = outline.radii;
    int saveCount = 0;
    if (outline.clipPath) {
        constexpr int kIntersect = 1;
        saveCount = reinterpret_cast<int (*)(void*)>(demoHwui.canvasSave)(canvas);
        reinterpret_cast<void (*)(void*, const void*, int, bool)>(demoHwui.canvasClipPath)(
            canvas, outline.clipPath, kIntersect, true);
    }
    const bool rendered = renderDemoGlass(canvas, backdrop, drawn, inputs, paintAlpha, shape);
    if (!rendered && inputs.material == DemoMaterial::RegularMedium) {
        reportMaterialFallback(GlassPath::Background, "Regular Medium draw failed");
    }
    if (outline.clipPath) {
        reinterpret_cast<void (*)(void*, int)>(demoHwui.canvasRestoreToCount)(canvas, saveCount);
    }
    static std::atomic<unsigned> reports;
    if (preset == "trace" || shouldReport(reports)) {
        const auto& profile = demoHwui.shade;
        const auto ownerName = profile.renderNodeName(node);
        const auto containerName = profile.renderNodeName(read<void*>(containerOwner, kOwnerRenderNode));
        __android_log_print(ANDROID_LOG_INFO, kLogTag,
                            "Materials %s background %s owner=%.*s container=%.*s material=%s "
                            "%.1fx%.1f r=%.1f density=%.2f "
                            "src=[%.1f %.1f %.1f %.1f] img=%dx%d scale=%.3f mask=%d fallback=%d",
                            rendered ? "rendered" : "skipped", inputs.dark ? "dark" : "light",
                            static_cast<int>(ownerName.size()), ownerName.empty() ? "" : ownerName.data(),
                            static_cast<int>(containerName.size()), containerName.empty() ? "" : containerName.data(),
                            inputs.material == DemoMaterial::RegularMedium ? "regular-medium" : "glass-button",
                            drawn.width(), drawn.height(),
                            inputs.cornerRadii[0], inputs.density, projected.left, projected.top, projected.right,
                            projected.bottom, demoImageWidth(image), demoImageHeight(image),
                            scale, shape.pressMask != nullptr, !captured);
    }
    return rendered;
}

bool onDraw(void* self, void* canvas, std::uint8_t alpha) {
    if (active.load(std::memory_order_acquire) && drawGlass(self, canvas, alpha)) {
        return true;
    }
    if (const auto* entry = captures.find(self); entry && entry->bypassed()) {
        finishDeferredMake(self, canvas && demoHwui.recordingContextOffset ? recordingContext(canvas) : nullptr);
    }
    return reinterpret_cast<bool (*)(void*, void*, std::uint8_t)>(originalDraw)(self, canvas, alpha);
}

bool renderClockGlass(void* canvas, const DemoRect& source, const DemoRect& destination,
                      const void* extend, const void* normal, const void* pressMask, const void* parameters) {
    char propertyValue[PROP_VALUE_MAX]{};
    const auto preset = debugMaterialOverride(propertyValue);
    if (!clockBackdrop || !clockBackdrop->image || !canvas || !normal ||
        !validRect(source) || !validRect(destination) || preset == "oem") {
        return false;
    }
    if (!materialHasOptics(parameters, GlassPath::Clock)) {
        return false;
    }
    const float scale = read<float>(extend, kExtendScale);
    const float depth = read<float>(parameters, kShapeEdge);
    if (!std::isfinite(scale) || scale <= 0.0f) {
        return false;
    }
    auto drawn = read<DemoRect>(parameters, kClipBounds);
    if (!validRect(drawn) || drawn.width() * drawn.height() <= 1.0f) {
        drawn = destination;
    }
    const auto background = backgroundRect(source, destination, extend, scale);
    const DemoBackdrop backdrop{clockBackdrop->context, clockBackdrop->image, mapRect(drawn, destination, background)};
    const auto paintAlpha = materialAlpha(parameters, clockBackdrop->alpha);
    DemoGlassShape shape;
    shape.normal = normal;
    shape.depthPixels = depth;
    if (paintAlpha == 0.0f) {
        return renderDemoGlass(canvas, backdrop, drawn, {}, paintAlpha, shape);
    }

    shape.normalSource = shiftedRect(drawn, -destination.left, -destination.top);
    shape.pressMask = pressMask;
    if (pressMask) {
        shape.pressMaskSource = shiftedRect(drawn, background.left / scale, background.top / scale);
    }
    const auto config = displayConfiguration();
    DemoMaterialInputs inputs;
    inputs.material = clockBackdrop->material;
    inputs.tintAdjustment = currentTintAdjustment();
    shape.color = readMiGlassColor(parameters, GlassPath::Clock);
    inputs.density = config.density;
    inputs.dark = config.dark;
    const bool rendered = renderDemoGlass(canvas, backdrop, drawn, inputs, paintAlpha, shape);
    if (!rendered && inputs.material == DemoMaterial::RegularMedium) {
        reportMaterialFallback(GlassPath::Clock, "Regular Medium draw failed");
    }
    static std::atomic<unsigned> reports;
    if (preset == "trace" || shouldReport(reports)) {
        __android_log_print(ANDROID_LOG_INFO, kLogTag,
                            "Materials %s custom material=%s %.1fx%.1f mask=%d alpha=%.3f "
                            "sat=%.3f pow=%.3f tint=[%.3f %.3f %.3f %.3f] tintMix=%.3f",
                            rendered ? "rendered" : "skipped",
                            inputs.material == DemoMaterial::RegularMedium ? "regular-medium" : "glass-button",
                            drawn.width(), drawn.height(), pressMask != nullptr, paintAlpha,
                            shape.color.tone[0], shape.color.tone[2], shape.color.tint[0],
                            shape.color.tint[1], shape.color.tint[2], shape.color.tint[3], shape.color.tintBackdrop[1]);
    }
    return rendered;
}

void drawImageClock(void* filter, void* canvas, const DemoRect* source, const DemoRect* destination,
                    const void* extend, void* const* processed, void* const* blurred,
                    void* const* pressMask, void* const* normal, void* paint, const void* parameters) {
    if (active.load(std::memory_order_acquire) && clockBackdrop && *processed && *blurred &&
        renderClockGlass(canvas, *source, *destination, extend, *normal, *pressMask, parameters)) {
        return;
    }
    using Original = decltype(&drawImageClock);
    reinterpret_cast<Original>(originalDrawClock)(filter, canvas, source, destination, extend,
                                                  processed, blurred, pressMask, normal, paint, parameters);
}

int installDobbyHook(void* target, void* replacement, void** original) {
    const auto pageSize = static_cast<std::uintptr_t>(getpagesize());
    const auto address = reinterpret_cast<std::uintptr_t>(target);
    const auto offset = address % pageSize;
    const auto length = pageSize - offset < kHookEntryBytes ? pageSize * 2 : pageSize;
    auto* page = reinterpret_cast<void*>(address - offset);
    if (mprotect(page, length, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        return -errno;
    }
    const int status = DobbyHook(target, replacement, original);
    if (mprotect(page, length, PROT_READ | PROT_EXEC) != 0) {
        __android_log_print(ANDROID_LOG_WARN, kLogTag, "Could not restore HWUI page protection (%d)", errno);
    }
    return status;
}

} // namespace

bool glassDiagnosticsEnabled() {
    char value[PROP_VALUE_MAX]{};
    return property("persist.hyperappleglass.debug", value) == "1";
}

bool windowBackdropDiscoverySupported() {
    return discoverWindowBackdrops;
}

void registerWindowBackdrop(std::uint64_t nodeId) {
    if (!discoverWindowBackdrops || !nodeId) {
        return;
    }
    const std::lock_guard lock(windowBackdrops.mutex);
    if (windowBackdrops.nodes.try_emplace(nodeId, WindowBackdrop::Registered).second) {
        windowBackdrops.revision.fetch_add(1, std::memory_order_release);
    }
}

void unregisterWindowBackdrop(std::uint64_t nodeId) {
    const std::lock_guard lock(windowBackdrops.mutex);
    if (windowBackdrops.nodes.erase(nodeId)) {
        windowBackdrops.revision.fetch_add(1, std::memory_order_release);
    }
}

InstallResult installGlassMaterial(float clarity, GlassHookBackend backend, JavaVM* vm,
                                  bool systemUi, bool discoverWindows,
                                  const SharedClarityPage* sharedClarity) {
    static std::mutex installMutex;
    static bool retained = false;
    const std::lock_guard lock(installMutex);
    if (retained) {
        return InstallResult::Retained;
    }
    if (active.load(std::memory_order_acquire)) {
        return InstallResult::Installed;
    }
    const auto resolved = resolveDemoHwuiProfile();
    if (!resolved) {
        if (glassDiagnosticsEnabled()) {
            __android_log_write(ANDROID_LOG_DEBUG, kLogTag, "No verified MiGlass renderer profile");
        }
        return InstallResult::Skipped;
    }
    if (!backend.hook || !backend.unhook) {
        backend = {installDobbyHook, DobbyDestroy};
    }
    demoHwui = resolved;
    diagnostics = glassDiagnosticsEnabled();
    javaVm = vm;
    fallbackTintAdjustment.store(glassTintAdjustment(clarity), std::memory_order_relaxed);
    sharedClarityPage.store(sharedClarity, std::memory_order_release);
    char density[PROP_VALUE_MAX]{};
    if (property("persist.sys.sf.lcd_density", density).empty()) {
        property("ro.sf.lcd_density", density);
    }
    char* end = nullptr;
    const auto dpi = std::strtol(density, &end, 10);
    if (end != density && *end == '\0' && dpi >= 20 && dpi <= 2560) {
        defaultConfiguration.density = dpi / 160.0f;
    }

    std::array hooks{
        InlineHook{resolved.onMakeBackground, reinterpret_cast<void*>(onMake), &originalMake},
        InlineHook{resolved.clearEffect, reinterpret_cast<void*>(onClear), &originalClear},
        InlineHook{resolved.onDrawBackground, reinterpret_cast<void*>(onDraw), &originalDraw},
        InlineHook{resolved.onMakeCustom, reinterpret_cast<void*>(onMakeCustom), &originalMakeCustom},
        InlineHook{resolved.clearCustomEffect, reinterpret_cast<void*>(onClearCustom), &originalClearCustom},
        InlineHook{resolved.drawImageClock, reinterpret_cast<void*>(drawImageClock), &originalDrawClock},
        InlineHook{resolved.destroyGlass, reinterpret_cast<void*>(onDestroy), &originalDestroy},
    };
    const auto rollback = [&](std::size_t count) {
        while (count > 0) {
            retained |= !hooks[--count].restore(backend);
        }
        return retained ? InstallResult::Retained : InstallResult::Skipped;
    };
    for (std::size_t index = 0; index < hooks.size(); ++index) {
        const int status = hooks[index].install(backend);
        if (status != 0) {
            __android_log_print(ANDROID_LOG_WARN, kLogTag, "MiGlass callback %zu failed (%d)", index, status);
            return rollback(index + 1);
        }
    }
    shadeMaterialsEnabled = systemUi && resolved.shade.renderNodeNameOffset != 0;
    const bool windowBackdropsSupported = discoverWindows && resolved.shade.renderNodeNameOffset != 0 &&
        resolved.shade.renderNodeId;
    if ((shadeMaterialsEnabled || windowBackdropsSupported) && resolved.shade.setBackgroundBlurRadius) {
        InlineHook radius{resolved.shade.setBackgroundBlurRadius, reinterpret_cast<void*>(setBackgroundBlurRadius),
                          &originalSetBackgroundBlurRadius};
        const int status = radius.install(backend);
        if (status != 0) {
            __android_log_print(ANDROID_LOG_WARN, kLogTag, "Backdrop blur callback failed (%d)", status);
            if (!radius.restore(backend)) {
                shadeMaterialsEnabled = false;
                retained = true;
                return rollback(hooks.size());
            }
        } else {
            discoverWindowBackdrops = windowBackdropsSupported;
        }
    }
    active.store(true, std::memory_order_release);
    return InstallResult::Installed;
}

} // namespace hyperapple
