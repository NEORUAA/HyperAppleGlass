// SPDX-License-Identifier: Apache-2.0
#include "demo_renderer.h"

#include <android/log.h>
#include <android/trace.h>

#include <array>
#include <cstring>
#include <mutex>
#include <span>

namespace hyperapple {

DemoHwuiProfile demoHwui;

namespace {

constexpr int kClamp = 0;
constexpr int kDecal = 3;
constexpr int kSrc = 1;
constexpr int kPremul = 2;
constexpr int kUnknownColorType = 0;
constexpr int kRgb565 = 2;
constexpr int kRgba8888 = 4;
constexpr int kRgb888x = 5;
constexpr int kRgb101010x = 9;
constexpr int kBgr101010x = 10;
constexpr int kBgr101010xXr = 11;
constexpr int kRgbaF16 = 16;
constexpr int kRgbF16F16F16x = 17;
constexpr int kMaxTextureDimension = 8192;

using Surface = SkiaRef<SkiaObject::Surface>;
using Data = SkiaRef<SkiaObject::Data>;

struct SamplingOptions {
    int maxAniso = 0;
    bool useCubic = false;
    float cubicB = 0;
    float cubicC = 0;
    int filter = 1;
    int mipmap = 0;
};

struct Matrix {
    float values[9];
    std::uint32_t type;
};

struct ImageInfo {
    void* colorSpace;
    int colorType;
    int alphaType;
    int width;
    int height;
    void* extension;

    ImageInfo(const ImageInfo&) = delete;
    ~ImageInfo() {
        reinterpret_cast<void (*)(ImageInfo*)>(demoHwui.imageInfoDestroy)(this);
    }
};

struct EffectResult {
    void* effect;
    const void* error;

    ~EffectResult() {
        reinterpret_cast<void (*)(EffectResult*)>(demoHwui.effectResultDestroy)(this);
    }
};

struct Paint {
    alignas(8) std::byte storage[kDemoPaintSize]{};

    Paint() { reinterpret_cast<void (*)(Paint*)>(demoHwui.paintCreate)(this); }
    ~Paint() { reinterpret_cast<void (*)(Paint*)>(demoHwui.paintDestroy)(this); }
    Paint(const Paint&) = delete;

    void setShader(DemoShaderRef shader) {
        reinterpret_cast<void (*)(Paint*, DemoShaderRef)>(demoHwui.paintSetShader)(this, std::move(shader));
    }

    void setBlendMode(int mode) {
        reinterpret_cast<void (*)(Paint*, int)>(demoHwui.paintSetBlendMode)(this, mode);
    }

    void setAlpha(float alpha) {
        reinterpret_cast<void (*)(Paint*, float)>(demoHwui.paintSetAlphaf)(this, alpha);
    }

    void draw(void* canvas, const DemoRect& rect) const {
        reinterpret_cast<void (*)(void*, const DemoRect*, const Paint*)>(
            demoHwui.canvasDrawRect)(canvas, &rect, this);
    }
};

static_assert(sizeof(ImageInfo) == kDemoImageInfoSize);
static_assert(sizeof(Matrix) == kDemoMatrixSize);
static_assert(offsetof(SamplingOptions, filter) == 16 && sizeof(SamplingOptions) == 24);

constexpr SamplingOptions kLinear{};
constexpr SamplingOptions kNearest{.filter = 0};

template<typename T>
T read(const void* object, std::size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const std::byte*>(object) + offset, sizeof(value));
    return value;
}

Matrix affine(float sx, float sy, float tx, float ty) {
    Matrix matrix;
    const float values[]{sx, 0, tx, 0, sy, ty, 0, 0, 1};
    reinterpret_cast<void (*)(Matrix*, const float*)>(demoHwui.matrixSet9)(&matrix, values);
    return matrix;
}

DemoShaderRef imageShader(const void* image, const Matrix* matrix = nullptr, int tile = kClamp,
                          bool raw = true, const SamplingOptions& sampling = kLinear) {
    const auto address = raw ? demoHwui.imageMakeRawShader : demoHwui.imageMakeShader;
    return reinterpret_cast<DemoShaderRef (*)(const void*, int, int, const SamplingOptions*, const Matrix*)>(
        address)(image, tile, tile, &sampling, matrix);
}

const void* compileEffect(std::string_view source) {
    void* text = nullptr;
    reinterpret_cast<void (*)(void**, const char*, std::size_t)>(demoHwui.stringCreate)(
        &text, source.data(), source.size());
    auto result = reinterpret_cast<EffectResult (*)(const void*)>(demoHwui.effectCreate)(&text);
    reinterpret_cast<void (*)(void**)>(demoHwui.stringDestroy)(&text);
    if (!result.effect && result.error) {
        __android_log_print(ANDROID_LOG_WARN, "HyperAppleGlass", "Material shader: %.640s",
                            static_cast<const char*>(result.error) + 8);
    }
    // Compiled effects are shared by all render threads until the process exits.
    return std::exchange(result.effect, nullptr);
}

enum class Effect : unsigned { Downsample, Complete };

const void* getEffect(Effect effect, bool managed, bool useNormal = false, bool usePress = false,
                      bool useHostColor = false) {
    struct Compiled {
        std::once_flag once;
        const void* program = nullptr;
    };
    static std::array<Compiled, 18> cache;
    auto& slot = cache[effect == Effect::Downsample ? unsigned(managed)
        : 2u + unsigned(managed) + 2u * unsigned(useNormal) + 4u * unsigned(usePress) +
            8u * unsigned(useHostColor)];
    std::call_once(slot.once, [&] {
        if (effect == Effect::Downsample) {
            slot.program = compileEffect(managed ? glasmio::kNativeMipTextureManagedDownsampleShader
                                                 : glasmio::kNativeMipTextureSdrDownsampleShader);
        } else {
            const auto source = demoMaterialShaderSource(managed, useNormal, usePress, useHostColor);
            slot.program = compileEffect(source);
        }
    });
    return slot.program;
}

DemoShaderRef runtimeShader(const void* effect, std::span<const std::byte> uniforms,
                            std::span<const void* const> childObjects, const Matrix* matrix = nullptr) {
    if (!effect) {
        return {};
    }
    auto data = reinterpret_cast<Data (*)(const void*, std::size_t)>(demoHwui.dataMakeWithCopy)(
        uniforms.data(), uniforms.size());
    if (!data) {
        return {};
    }
    struct Children {
        const void* const* data;
        std::size_t size;
    };
    const Children children{childObjects.data(), childObjects.size()};
    return reinterpret_cast<DemoShaderRef (*)(const void*, Data, Children, const Matrix*)>(
        demoHwui.effectMakeShader)(effect, std::move(data), children, matrix);
}

struct PixelSize {
    int width;
    int height;

    bool operator==(const PixelSize&) const = default;

    std::array<float, 2> floats() const {
        return {static_cast<float>(width), static_cast<float>(height)};
    }
    DemoRect bounds() const { return {0, 0, static_cast<float>(width), static_cast<float>(height)}; }
    bool valid() const {
        return width > 0 && height > 0 && width <= kMaxTextureDimension && height <= kMaxTextureDimension;
    }
};

Surface makeSurface(void* context, const ImageInfo& outputInfo, PixelSize size) {
    if (!size.valid()) {
        return {};
    }
    auto target = reinterpret_cast<ImageInfo (*)(const void*, int, int)>(
        demoHwui.imageInfoMakeWH)(&outputInfo, size.width, size.height);
    // The original canvas may be opaque. Intermediate transparent guard pixels
    // still need storage even when compositing onto an opaque window.
    switch (target.colorType) {
    case kRgb565:
    case kRgb888x:
        target.colorType = kRgba8888;
        break;
    case kRgb101010x:
    case kBgr101010x:
    case kBgr101010xXr:
    case kRgbF16F16F16x:
        target.colorType = kRgbaF16;
        break;
    default:
        break;
    }
    target.alphaType = kPremul;
    return reinterpret_cast<Surface (*)(void*, bool, const ImageInfo*, int, int, const void*, bool, bool)>(
        demoHwui.surfaceRenderTarget)(context, true, &target, 0, 0, nullptr, false, false);
}

void* getCanvas(const Surface& surface) {
    return reinterpret_cast<void* (*)(void*)>(demoHwui.surfaceGetCanvas)(surface.object);
}

DemoImageRef snapshot(const Surface& surface) {
    return reinterpret_cast<DemoImageRef (*)(void*)>(demoHwui.surfaceSnapshot)(surface.object);
}

void copyImage(void* canvas, const DemoImageRef& image, const DemoRect& source, const DemoRect& destination,
               const Paint& paint, const SamplingOptions& sampling = kNearest, int constraint = 0) {
    reinterpret_cast<void (*)(void*, void*, const DemoRect*, const DemoRect*, const SamplingOptions*,
                              const Paint*, int)>(demoHwui.canvasDrawImageRectSubset)(
        canvas, image.object, &source, &destination, &sampling, &paint, constraint);
}

struct MipUniforms {
    std::array<float, 2> baseSize;
    std::array<float, 2> levelSize;
    float clampZero;
    std::array<float, 4> weights;
    std::array<float, 3> kernelMode;
    std::array<float, 2> outputSize;
    std::array<float, 2> centerScale;
    std::array<float, 2> offsets;
};

static_assert(sizeof(MipUniforms) == 18 * sizeof(float));

// These values fully determine the texels recorded for a given source image and target format.
struct AtlasGeometry {
    PixelSize baseSize;
    int requestedLod;
    int firstSampledMip;
    std::array<float, 4> sourceTransform;

    bool operator==(const AtlasGeometry&) const = default;
};

AtlasGeometry atlasGeometry(const DemoRect& source, DemoMaterialInputs& inputs) {
    const float scale = inputs.captureScale;
    const float pointScale = scale * inputs.density;
    const int requestedLod = static_cast<int>(std::ceil(demoMaterialLod(8.0f * pointScale)));
    // Medium's optical blur ranges from the face frost through 0.5 at the
    // rim to 1.0 outside. The fill ray uses the larger 8-point radius.
    // Keep both trilinear neighbours near a CPU/GPU rounding boundary.
    const float minimumBlur = inputs.material == DemoMaterial::RegularMedium
        ? std::min(kRegularMediumFaceFrost, 0.5f) : 0.0f;
    const int firstSampledMip = std::max(1, static_cast<int>(std::floor(
        demoMaterialLod(5.0f * pointScale * minimumBlur) - 0.01f)));
    const float support = 4.5f * (std::exp2(static_cast<float>(requestedLod)) - 1.0f);
    const float padding = support + demoMaterialOuterAmountDp(demoMaterialExtentDp(inputs)) * pointScale;
    const PixelSize baseSize{
        static_cast<int>(std::ceil(inputs.width * scale + padding * 2.0f)),
        static_cast<int>(std::ceil(inputs.height * scale + padding * 2.0f)),
    };
    const float sx = inputs.width * scale / source.width();
    const float sy = inputs.height * scale / source.height();
    inputs.captureOrigin = {padding, padding};
    inputs.atlasBaseSize = baseSize.floats();
    return {baseSize, requestedLod, firstSampledMip,
            {sx, sy, padding - source.left * sx, padding - source.top * sy}};
}

DemoImageRef makeAtlas(const DemoBackdrop& backdrop, const ImageInfo& outputInfo, DemoMaterialInputs& inputs,
                       bool managed, const AtlasGeometry& geometry) {
    const auto& [baseSize, requestedLod, firstSampledMip, sourceTransform] = geometry;
    const bool hasMips = requestedLod > 0 && (baseSize.width > 1 || baseSize.height > 1);
    const bool row = baseSize.width >= baseSize.height;
    const PixelSize atlasSize{
        baseSize.width + (hasMips && !row ? std::max(baseSize.width >> firstSampledMip, 1) : 0),
        baseSize.height + (hasMips && row ? std::max(baseSize.height >> firstSampledMip, 1) : 0),
    };
    const void* downsample = hasMips ? getEffect(Effect::Downsample, managed) : nullptr;
    if (hasMips && !downsample) {
        return {};
    }
    auto atlas = makeSurface(backdrop.context, outputInfo, atlasSize);
    if (!atlas) {
        return {};
    }
    const auto& [sx, sy, tx, ty] = sourceTransform;
    const auto matrix = affine(sx, sy, tx, ty);
    auto source = imageShader(backdrop.image, &matrix, kDecal, false);
    if (!source) {
        return {};
    }
    Paint producer;
    producer.setBlendMode(kSrc);
    producer.setShader(std::move(source));
    void* atlasCanvas = getCanvas(atlas);
    producer.draw(atlasCanvas, baseSize.bounds());
    auto level = snapshot(atlas);
    if (!level || !hasMips) {
        return level;
    }

    inputs.atlasMipRow = row ? 1.0f : 0.0f;
    Paint copier;
    copier.setBlendMode(kSrc);

    auto previous = baseSize;
    for (int index = 1; index <= requestedLod && (previous.width > 1 || previous.height > 1); ++index) {
        const PixelSize output{std::max(previous.width / 2, 1), std::max(previous.height / 2, 1)};
        const auto left = static_cast<float>(row ? baseSize.width - (baseSize.width >> (index - 1)) : baseSize.width);
        const auto top = static_cast<float>(row ? baseSize.height : baseSize.height - (baseSize.height >> (index - 1)));
        const auto [width, height] = output.floats();
        const DemoRect packedRect{left, top, left + width, top + height};
        const bool lastLevel = index == requestedLod || (output.width == 1 && output.height == 1);
        // The first reduction samples mip zero from the atlas itself. Record it
        // on a separate target before drawing any part of the mip strip.
        const bool writeToAtlas = lastLevel && index != 1;
        const auto localToAtlas = writeToAtlas ? affine(1.0f, 1.0f, left, top) : Matrix{};
        const auto inputSize = previous.floats();
        const MipUniforms uniforms{
            inputSize, inputSize, 0.0f, std::to_array(glasmio::kCompute13TapWeights),
            std::to_array(glasmio::kCompute13TapMode), output.floats(), {1.0f, 1.0f},
            std::to_array(glasmio::kCompute13TapOffsets),
        };
        auto child = imageShader(level.object);
        const void* childObjects[]{child.object};
        auto shader = child ? runtimeShader(downsample, std::as_bytes(std::span(&uniforms, 1)), childObjects,
                                           writeToAtlas ? &localToAtlas : nullptr)
                            : DemoShaderRef{};
        if (!shader) {
            return {};
        }
        producer.setShader(std::move(shader));
        inputs.atlasLastLevel = static_cast<float>(index);
        if (writeToAtlas) {
            // No later level reads this result. Write it at the same texel
            // coordinates directly, saving an intermediate surface and copy.
            producer.draw(atlasCanvas, packedRect);
            break;
        }
        auto stage = makeSurface(backdrop.context, outputInfo, output);
        if (!stage) {
            return {};
        }
        producer.draw(getCanvas(stage), output.bounds());
        if (index == 1) {
            // Drop both shader references before modifying the atlas so the
            // mip-zero snapshot does not force SkSurface to copy its backing.
            child = {};
            producer.setShader({});
        }
        level = snapshot(stage);
        if (!level) {
            return {};
        }
        if (index >= firstSampledMip || lastLevel) {
            copyImage(atlasCanvas, level, output.bounds(), packedRect, copier);
        }
        previous = output;
    }
    return snapshot(atlas);
}

const DemoShaderRef& backdropAtlasShader(const DemoBackdrop& backdrop, const ImageInfo& outputInfo,
                                         DemoMaterialInputs& inputs, bool managed, DemoShaderRef& temporary) {
    struct Key {
        const void* context;
        const void* image;
        const void* colorSpace;
        std::uint32_t imageId;
        int colorType;
        bool managed;

        bool operator==(const Key&) const = default;
    };
    struct Tile {
        DemoRect source;
        float width;
        float height;
        float density;
        float captureScale;
        DemoMaterial material;

        bool operator==(const Tile&) const = default;
    };
    struct Entry {
        Key key{};
        Tile tile{};
        AtlasGeometry geometry{};
        std::array<float, 2> origin{};
        float lastLevel = 0.0f;
        float mipRow = 0.0f;
        DemoShaderRef shader;
        std::int64_t pixels = 0;
        std::uint64_t lastUse = 0;
    };
    struct SharedEntry {
        Key key{};
        PixelSize baseSize{};
        int requestedLod = 0;
        int firstSampledMip = 1;
        float sx = 0.0f;
        float sy = 0.0f;
        float guard = 0.0f;
        float lastLevel = 0.0f;
        float mipRow = 0.0f;
        DemoShaderRef shader;
        std::uint64_t lastUse = 0;
    };
    struct Cache {
        // A full shade contains more than two independent panes. Bound texture
        // retention by area as well as the number of cached pane geometries.
        std::array<Entry, 24> entries;
        std::array<SharedEntry, 2> shared;
        std::int64_t pixels = 0;
        std::uint64_t clock = 0;
        Key lastImageKey{};
        Tile lastTile{};
        int tilesOnLastImage = 0;
        bool multiTileActive = false;
    };
    constexpr std::int64_t kAtlasPixelBudget = 1536 * 1024;
    constexpr std::int64_t kMaxSharedAtlasPixels = 1536 * 1024;
    thread_local Cache cache;
    const Key key{
        backdrop.context, backdrop.image, outputInfo.colorSpace,
        read<std::uint32_t>(backdrop.image, kDemoImageUniqueIdOffset), outputInfo.colorType, managed,
    };
    const Tile tile{backdrop.source, inputs.width, inputs.height, inputs.density, inputs.captureScale,
                    inputs.material};
    if (key != cache.lastImageKey) {
        cache.multiTileActive = cache.tilesOnLastImage >= 2;
        cache.lastImageKey = key;
        cache.lastTile = tile;
        cache.tilesOnLastImage = 1;
    } else if (tile != cache.lastTile) {
        ++cache.tilesOnLastImage;
        cache.lastTile = tile;
    }

    const auto reuse = [&](Entry& entry) -> const DemoShaderRef& {
        inputs.captureOrigin = entry.origin;
        inputs.atlasBaseSize = entry.geometry.baseSize.floats();
        inputs.atlasLastLevel = entry.lastLevel;
        inputs.atlasMipRow = entry.mipRow;
        entry.lastUse = ++cache.clock;
        return entry.shader;
    };
    bool sameSource = false;
    for (auto& entry : cache.entries) {
        if (entry.shader && entry.key == key) {
            if (entry.tile == tile) {
                return reuse(entry);
            }
            sameSource = true;
        }
    }

    const float scale = inputs.captureScale;
    const float pointScale = scale * inputs.density;
    const int requestedLod = static_cast<int>(std::ceil(demoMaterialLod(8.0f * pointScale)));
    const float minimumBlur = inputs.material == DemoMaterial::RegularMedium
        ? std::min(kRegularMediumFaceFrost, 0.5f) : 0.0f;
    const int firstSampledMip = std::max(1, static_cast<int>(std::floor(
        demoMaterialLod(5.0f * pointScale * minimumBlur) - 0.01f)));
    const float support = 4.5f * (std::exp2(static_cast<float>(requestedLod)) - 1.0f);
    const float padding = support + demoMaterialOuterAmountDp(demoMaterialExtentDp(inputs)) * pointScale;
    const float sx = inputs.width * scale / backdrop.source.width();
    const float sy = inputs.height * scale / backdrop.source.height();
    const auto sameScale = [](float a, float b) {
        return std::abs(a - b) <= 1e-4f * std::max(1.0f, std::abs(a));
    };
    const auto fitsShared = [&](float sharedGuard, float sharedSx, float sharedSy, PixelSize sharedBase,
                                std::array<float, 2>& originOut) {
        const float ox = sharedGuard + backdrop.source.left * sharedSx;
        const float oy = sharedGuard + backdrop.source.top * sharedSy;
        if (ox < padding - 0.5f || oy < padding - 0.5f ||
            ox + inputs.width * scale + padding > static_cast<float>(sharedBase.width) + 0.5f ||
            oy + inputs.height * scale + padding > static_cast<float>(sharedBase.height) + 0.5f) {
            return false;
        }
        originOut = {ox, oy};
        return true;
    };

    // Fast hit against a shared full-backdrop atlas built at the exact (sx, sy) grid and format.
    for (auto& shared : cache.shared) {
        std::array<float, 2> origin{};
        if (shared.shader && shared.key == key && shared.requestedLod == requestedLod &&
            shared.firstSampledMip == firstSampledMip && sameScale(sx, shared.sx) &&
            sameScale(sy, shared.sy) &&
            fitsShared(shared.guard, shared.sx, shared.sy, shared.baseSize, origin)) {
            inputs.captureOrigin = origin;
            inputs.atlasBaseSize = shared.baseSize.floats();
            inputs.atlasLastLevel = shared.lastLevel;
            inputs.atlasMipRow = shared.mipRow;
            shared.lastUse = ++cache.clock;
            return shared.shader;
        }
    }

    // When multiple distinct tiles sample the same backdrop image at matching (sx, sy),
    // build ONE full-backdrop atlas at exact (sx, sy) and exact color format/sampling order.
    if (sameSource || cache.multiTileActive) {
        const int imgW = demoImageWidth(backdrop.image);
        const int imgH = demoImageHeight(backdrop.image);
        if (imgW > 0 && imgH > 0) {
            const float sharedGuard = std::ceil(std::max(padding, support + 56.0f * pointScale));
            const PixelSize sharedBase{
                static_cast<int>(std::ceil(static_cast<float>(imgW) * sx + sharedGuard * 2.0f)),
                static_cast<int>(std::ceil(static_cast<float>(imgH) * sy + sharedGuard * 2.0f)),
            };
            const bool hasMips = requestedLod > 0 && (sharedBase.width > 1 || sharedBase.height > 1);
            const bool row = sharedBase.width >= sharedBase.height;
            const PixelSize sharedAtlasSize{
                sharedBase.width + (hasMips && !row ? std::max(sharedBase.width >> firstSampledMip, 1) : 0),
                sharedBase.height + (hasMips && row ? std::max(sharedBase.height >> firstSampledMip, 1) : 0),
            };
            const std::int64_t sharedPixels =
                std::int64_t(sharedAtlasSize.width) * std::int64_t(sharedAtlasSize.height);
            std::array<float, 2> origin{};
            if (sharedBase.valid() && sharedAtlasSize.valid() &&
                sharedPixels > 0 && sharedPixels <= kMaxSharedAtlasPixels &&
                fitsShared(sharedGuard, sx, sy, sharedBase, origin)) {
                const AtlasGeometry sharedGeom{
                    sharedBase, requestedLod, firstSampledMip, {sx, sy, sharedGuard, sharedGuard}};
                inputs.atlasBaseSize = sharedBase.floats();
                if (const auto atlas = makeAtlas(backdrop, outputInfo, inputs, managed, sharedGeom)) {
                    if (auto shader = imageShader(atlas.object)) {
                        auto& slot = *std::min_element(cache.shared.begin(), cache.shared.end(),
                            [](const SharedEntry& a, const SharedEntry& b) { return a.lastUse < b.lastUse; });
                        slot = {key, sharedBase, requestedLod, firstSampledMip, sx, sy, sharedGuard,
                                inputs.atlasLastLevel, inputs.atlasMipRow, std::move(shader), ++cache.clock};
                        inputs.captureOrigin = origin;
                        return slot.shader;
                    }
                }
            }
        }
    }

    const auto geometry = atlasGeometry(backdrop.source, inputs);
    if (sameSource) {
        for (auto& entry : cache.entries) {
            if (entry.shader && entry.key == key && entry.geometry == geometry) {
                entry.tile = tile;
                entry.origin = inputs.captureOrigin;
                return reuse(entry);
            }
        }
    }
    const auto atlas = makeAtlas(backdrop, outputInfo, inputs, managed, geometry);
    if (!atlas) {
        return temporary;
    }
    temporary = imageShader(atlas.object);
    const auto pixels = std::int64_t(demoImageWidth(atlas.object)) * demoImageHeight(atlas.object);
    if (!temporary || pixels <= 0 || pixels > 1024 * 1024) {
        return temporary;
    }
    const auto oldest = [](const Entry& first, const Entry& second) {
        return first.lastUse < second.lastUse;
    };
    // The shader owns the immutable atlas image. Release old generations as
    // soon as the budget is reached, including when a larger pane replaces them.
    while (cache.pixels + pixels > kAtlasPixelBudget) {
        auto used = std::min_element(cache.entries.begin(), cache.entries.end(),
            [&](const Entry& first, const Entry& second) {
                if (bool(first.shader) != bool(second.shader)) return bool(first.shader);
                return oldest(first, second);
            });
        cache.pixels -= used->pixels;
        *used = {};
    }
    auto& entry = *std::min_element(cache.entries.begin(), cache.entries.end(), oldest);
    cache.pixels += pixels - entry.pixels;
    entry = {key, tile, geometry, inputs.captureOrigin, inputs.atlasLastLevel, inputs.atlasMipRow,
             std::move(temporary), pixels, ++cache.clock};
    return entry.shader;
}

bool validRect(const DemoRect& rect) {
    return std::isfinite(rect.left) && std::isfinite(rect.top) &&
           std::isfinite(rect.width()) && rect.width() > 0.0f &&
           std::isfinite(rect.height()) && rect.height() > 0.0f;
}

DemoShaderRef shapeShader(const void* image, const DemoRect& source, const DemoRect& destination,
                          int tile, const SamplingOptions& sampling) {
    if (!validRect(source)) {
        return {};
    }
    const float sx = destination.width() / source.width();
    const float sy = destination.height() / source.height();
    const auto matrix = affine(sx, sy, -source.left * sx, -source.top * sy);
    return imageShader(image, &matrix, tile, true, sampling);
}

} // namespace

void releaseSkiaObject(SkiaObject kind, void** object) {
    void* release = nullptr;
    switch (kind) {
    case SkiaObject::Image: release = demoHwui.releaseImage; break;
    case SkiaObject::Shader: release = demoHwui.releaseShader; break;
    case SkiaObject::Data: release = demoHwui.releaseData; break;
    case SkiaObject::Surface: release = demoHwui.releaseSurface; break;
    }
    reinterpret_cast<void (*)(void**)>(release)(object);
}

int demoImageWidth(const void* image) {
    return read<int>(image, kDemoImageWidthOffset);
}

int demoImageHeight(const void* image) {
    return read<int>(image, kDemoImageHeightOffset);
}

bool renderDemoGlass(void* canvas, const DemoBackdrop& backdrop, const DemoRect& destination,
                     DemoMaterialInputs inputs, float alpha, const DemoGlassShape& shape) {
    inputs.width = destination.width();
    inputs.height = destination.height();
    if (!canvas || !backdrop.context || !backdrop.image || !validRect(destination) ||
        inputs.width > kMaxTextureDimension || inputs.height > kMaxTextureDimension ||
        !validRect(backdrop.source) || !std::isfinite(inputs.density) ||
        inputs.density < 0.125f || inputs.density > 16.0f ||
        (shape.normal && (!std::isfinite(shape.depthPixels) || shape.depthPixels <= 0.0f))) {
        return false;
    }
    if (alpha == 0) {
        return true;
    }
    const bool trace = ATrace_isEnabled();
    if (trace) {
        ATrace_beginSection("HyperAppleGlass render");
    }
    struct TraceEnd {
        bool active;
        ~TraceEnd() { if (active) ATrace_endSection(); }
    } traceEnd{trace};

    auto outputInfo = reinterpret_cast<ImageInfo (*)(const void*)>(demoHwui.canvasImageInfo)(canvas);
    if (outputInfo.colorType == kUnknownColorType) {
        return false;
    }
    const bool managed = inputs.displayHeadroom > 1.0f ||
        (outputInfo.colorSpace && !reinterpret_cast<bool (*)(const void*)>(demoHwui.colorSpaceIsSrgb)(
            outputInfo.colorSpace));
    const bool useHostColor = shape.color.isActive();
    const void* complete = getEffect(Effect::Complete, managed, shape.normal != nullptr,
                                     shape.pressMask != nullptr, useHostColor);
    if (!complete) {
        return false;
    }
    inputs.captureScale = demoMaterialCaptureScale(inputs.material);
    inputs.outputOrigin = {destination.left, destination.top};
    DemoShaderRef temporaryAtlas;
    const auto& child = backdropAtlasShader(backdrop, outputInfo, inputs, managed, temporaryAtlas);
    if (!child) {
        return false;
    }
    std::array<const void*, 3> children{child.object};
    std::size_t childCount = 1;
    struct MaterialUniforms {
        DemoMaterialUniforms material;
        std::array<float, 2 + sizeof(MiGlassColor) / sizeof(float)> shapeParameters;
    } uniforms{makeDemoMaterialUniforms(inputs), {}};
    static_assert(offsetof(MaterialUniforms, shapeParameters) == sizeof(DemoMaterialUniforms));
    std::size_t parameterCount = 0;
    DemoShaderRef normal;
    if (shape.normal) {
        normal = shapeShader(shape.normal, shape.normalSource, destination, kClamp, kNearest);
        if (!normal) {
            return false;
        }
        children[childCount++] = normal.object;
        uniforms.shapeParameters[parameterCount++] = shape.depthPixels;
    }
    DemoShaderRef press;
    if (shape.pressMask) {
        press = shapeShader(shape.pressMask, shape.pressMaskSource, destination, kDecal, kLinear);
        if (!press) {
            return false;
        }
        children[childCount++] = press.object;
        uniforms.shapeParameters[parameterCount++] = shape.pressStrength;
    }
    if (useHostColor) {
        std::memcpy(uniforms.shapeParameters.data() + parameterCount, &shape.color, sizeof(shape.color));
        parameterCount += sizeof(shape.color) / sizeof(float);
    }
    const auto uniformData = std::as_bytes(std::span(&uniforms, 1)).first(
        sizeof(uniforms.material) + parameterCount * sizeof(float));
    // Pass destination origin via nativeOutputOrigin uniform so localMatrix stays null
    // and Skia does not split GrProgramDesc on GrMatrixEffect between (0,0) and offset tiles.
    auto shader = runtimeShader(complete, uniformData, std::span(children).first(childCount), nullptr);
    if (!shader) {
        return false;
    }
    Paint paint;
    paint.setAlpha(alpha);
    paint.setShader(std::move(shader));
    paint.draw(canvas, destination);
    return true;
}

} // namespace hyperapple
