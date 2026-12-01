// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "glasmio_kernels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <mutex>
#include <string>
#include <string_view>
#include <type_traits>

namespace hyperapple {

enum class DemoMaterial { GlassButton, RegularMedium };

inline constexpr float kRegularMediumReferenceExtentDp = 148.0f;
inline constexpr float kRegularMediumFaceFrost = 0.8f * (kRegularMediumReferenceExtentDp - 64.0f) / 96.0f;

struct DemoMaterialInputs {
    float width = 0.0f;
    float height = 0.0f;
    std::array<float, 4> cornerRadii{};  // Top-left, top-right, bottom-right, bottom-left.
    float density = 1.0f;
    float captureScale = 1.0f;
    float tintAdjustment = 0.0f;
    DemoMaterial material = DemoMaterial::GlassButton;
    std::array<float, 2> captureOrigin{};  // Position of the surface in the mip-0 capture.
    std::array<float, 2> atlasBaseSize{};
    float atlasLastLevel = 0.0f;
    float atlasMipRow = 0.0f;  // 0 = column to the right, 1 = row below.
    std::array<float, 2> outputOrigin{};  // Full-resolution guard around the surface.
    float displayHeadroom = 1.0f;  // Use 1 for SDR and when HDR ratio is unavailable.
    bool dark = false;
};

// SkRuntimeEffect uniform data in source declaration order. The shader has one child,
// `content`, bound to the packed mip atlas. Level zero must be the original capture.
struct DemoMaterialUniforms {
    std::array<float, 2> size;
    std::array<float, 4> cornerRadii;
    std::array<float, 2> nativeAtlasBaseSize;
    float nativeAtlasLastLevel;
    float nativeAtlasMipRow;
    std::array<float, 2> captureOrigin;
    float pointScale;
    std::array<float, 2> nativeAtlasRadii;
    std::array<float, 3> nativeAtlasBlurParameters;
    std::array<float, 4> nativeAtlasLensParameters;
    std::array<float, 3> nativeAtlasFillWeights;
    float nativeAtlasOuterOpacity;
    float materialOpacity;
    std::array<float, 4> face;
    std::array<float, 4> faceFill;
    float luminanceRollOff;
    float fillCount;
    std::array<std::array<float, 4>, 4> fills;
    std::array<float, 4> fillModes;
    float hasTint;
    std::array<std::array<float, 4>, 3> tintRows;
    std::array<float, 4> overlay;
    std::array<std::array<float, 4>, 4> nativeVibrantRows;
    std::array<float, 4> nativeVibrantBias;
    std::array<float, 2> nativeVibrantClamp;
    std::array<float, 2> nativeOutputOrigin;
    std::array<float, 2> nativeOutputSize;
    float nativeOutputScale;
    float nativeOutputDensity;
    std::array<float, 2> nativeTextureOrigin;
    float nativeClearFraction;
    float nativeEdgeAlpha;
    float nativeKeyThreshold;
    std::array<float, 2> nativeTopHighlight;
    std::array<float, 4> nativeIdleColor;
    std::array<float, 4> nativeOverlayColor;
};

static_assert(std::is_standard_layout_v<DemoMaterialUniforms>);
static_assert(std::is_trivially_copyable_v<DemoMaterialUniforms>);
static_assert(sizeof(DemoMaterialUniforms) == 117 * sizeof(float));
static_assert(offsetof(DemoMaterialUniforms, nativeAtlasLastLevel) == 8 * sizeof(float));
static_assert(offsetof(DemoMaterialUniforms, materialOpacity) == 26 * sizeof(float));
static_assert(offsetof(DemoMaterialUniforms, nativeOutputOrigin) == 96 * sizeof(float));

inline float demoMaterialExtentDp(const DemoMaterialInputs& input) {
    // MaterialsDemo's Glass button uses the default Regular recipe at its 50 dp height.
    return input.material == DemoMaterial::RegularMedium
        ? std::min(input.width, input.height) / input.density : 50.0f;
}

inline float demoMaterialCaptureScale(DemoMaterial material) {
    return material == DemoMaterial::RegularMedium ? 50.0f / kRegularMediumReferenceExtentDp : 0.5f;
}

inline float demoMaterialOuterAmountDp(float extentDp) {
    return std::max(16.0f, extentDp * 0.25f);
}

inline float demoMaterialLod(float radius) {
    const float packed = radius * 1.6f;
    return std::max(std::log2(packed < 2.0f ? 1.0f + packed * 0.5f : packed), 0.0f);
}

inline DemoMaterialUniforms makeDemoMaterialUniforms(const DemoMaterialInputs& input) {
    DemoMaterialUniforms result{};
    result.size = {input.width * input.captureScale, input.height * input.captureScale};
    const float largestRadius = std::min(result.size[0], result.size[1]) * 0.5f;
    for (std::size_t corner = 0; corner < result.cornerRadii.size(); ++corner) {
        result.cornerRadii[corner] = std::clamp(
            input.cornerRadii[corner] * input.captureScale, 0.0f, largestRadius);
    }
    result.nativeAtlasBaseSize = input.atlasBaseSize;
    result.nativeAtlasLastLevel = input.atlasLastLevel;
    result.nativeAtlasMipRow = input.atlasMipRow;
    result.captureOrigin = input.captureOrigin;
    result.pointScale = input.density * input.captureScale;

    const float extentDp = demoMaterialExtentDp(input);
    // Use the demo card's center frost across the face of all Medium controls.
    // The shader still applies its silhouette transition and refraction.
    const float faceFrost = input.material == DemoMaterial::RegularMedium ? kRegularMediumFaceFrost : 0.0f;
    const float innerHeight = std::min(extentDp * 0.25f, 20.0f);
    const float innerAmount = std::min(extentDp * 0.5f, 60.0f);
    const float outerHeight = std::max(16.0f, extentDp * 0.2f);
    const float outerAmount = demoMaterialOuterAmountDp(extentDp);
    const float point = result.pointScale;
    result.nativeAtlasRadii = {5.0f * point, 8.0f * point};
    result.nativeAtlasBlurParameters = {-extentDp * 0.5f, faceFrost, faceFrost};
    result.nativeAtlasLensParameters = {
        innerHeight > 0.0f ? 1.0f / (innerHeight * point) : 0.0f, -innerAmount * point,
        1.0f / (outerHeight * point), outerAmount * point,
    };
    result.nativeAtlasFillWeights = {input.dark ? 0.9f : 0.0f, input.dark ? 0.0f : 0.9f, 0.5f};
    result.nativeAtlasOuterOpacity = 0.6f;

    result.materialOpacity = 1.0f;
    result.face = {input.dark ? 1.3f : 1.2f, input.dark ? 0.125f : 0.4f,
                   input.dark ? 1.125f : 1.03f, 1.0f};
    result.faceFill = {1.0f, 1.0f, 1.0f, input.dark ? 0.0f : 0.2f};
    const float darkRollOff = input.material == DemoMaterial::RegularMedium ? 0.65f : 0.4f;
    result.luminanceRollOff = input.dark ? darkRollOff : 0.0f;
    if (input.tintAdjustment < 0.0f) {
        // Match Glasmio's Regular glass diffusion curve toward Clear.
        const float clear = std::min(-input.tintAdjustment, 1.0f);
        const float lower = 1.0f - clear;
        const float minMaxScale = std::lerp(0.75f, 1.0f, lower);
        result.nativeAtlasFillWeights[0] *= minMaxScale;
        result.nativeAtlasFillWeights[1] *= minMaxScale;
        result.nativeAtlasFillWeights[2] *= lower;
        result.faceFill[3] *= lower;
        if (result.luminanceRollOff > 0.0f) {
            const float clearRollOff = darkRollOff > 0.5f ? 0.55f : 0.4f;
            result.luminanceRollOff = std::lerp(clearRollOff, darkRollOff, lower);
        }
    } else if (input.tintAdjustment > 0.0f) {
        // Match Glasmio's Regular glass diffusion curve toward Tinted.
        const float tinted = std::min(input.tintAdjustment, 1.0f);
        result.nativeAtlasFillWeights[2] = std::lerp(0.5f, 1.0f, tinted);
        result.faceFill = input.dark
            ? std::array{0.125f, 0.125f, 0.125f, 0.5f * tinted}
            : std::array{1.0f, 1.0f, 1.0f, std::lerp(0.2f, 0.5f, tinted)};
    }
    for (std::size_t row = 0; row < result.tintRows.size(); ++row) {
        result.tintRows[row][row] = 1.0f;
    }
    result.nativeVibrantRows = {{
        {1.1201999187f, -0.1894000024f, -0.0189999994f, 0.0f},
        {-0.0562999994f, 0.9870999455f, -0.0190999992f, 0.0f},
        {-0.0562999994f, -0.1893000007f, 1.1574000120f, 0.0f},
        {0.0f, 0.0f, 0.0f, 1.0f},
    }};
    result.nativeVibrantBias = {0.1471000016f, 0.1471000016f, 0.1471000016f, 0.0f};
    result.nativeVibrantClamp = {1.2f, 0.0f};
    result.nativeOutputOrigin = input.outputOrigin;
    result.nativeOutputSize = {input.width, input.height};
    result.nativeOutputScale = input.captureScale;
    result.nativeOutputDensity = input.density;
    result.nativeTextureOrigin = input.captureOrigin;
    result.nativeEdgeAlpha = 1.0f;
    const float headroomProgress = std::isfinite(input.displayHeadroom)
        ? (std::clamp(input.displayHeadroom, 1.0f, 1.2f) - 1.0f) / (1.2f - 1.0f) : 0.0f;
    constexpr float darkAngle = 1.3089969389957472f;
    const float regularAngle = input.dark ? darkAngle
        : 1.8500490071139892f + (1.6755160819145563f - 1.8500490071139892f) * headroomProgress;
    result.nativeKeyThreshold = std::cos(regularAngle);
    result.nativeTopHighlight = {1.0f, 0.0f};
    return result;
}

namespace demo_material_detail {

inline constexpr std::string_view kAnalyticField = R"(
float3 demoMaterialField(float2 p) { return glassField(p * nativeOutputScale, 0.0); }
)";

inline constexpr std::string_view kNormalUniforms = R"(
uniform shader nativeNormal;
uniform float normalDepth;
)";

inline constexpr std::string_view kNormalField = R"(
float3 demoMaterialField(float2 p) {
    float2 outside = max(max(-p, p - nativeOutputSize), float2(0.0));
    float4 encoded = float4(nativeNormal.eval(p));
    float2 gradient = encoded.xy * 2.0 - 1.0;
    float magnitude = dot(gradient, gradient);
    if (encoded.a >= 1.0 && encoded.z >= 1.0) {
        float distance = outside.x > 0.0 || outside.y > 0.0
            ? length(outside) * nativeOutputScale : -10000.0;
        return float3(distance, 1.0, 0.0);
    }
    gradient = magnitude >= .0001 ? gradient * inversesqrt(magnitude) : float2(1.0, 0.0);

    float depth = encoded.z;
    if (encoded.a > 0.0 && depth > 0.0) {
        // Invert the producer's quintic remapping of sqrt(distance / edge).
        // Solving for its complement keeps the derivative stable near the flat endpoint.
        float gap = 1.0 - min(depth, .999999);
        float t = pow(gap * .4, .3333333333);
        for (int i = 0; i < 3; ++i) {
            float t2 = t * t;
            float residual = t2 * t * (2.5 + t * (-1.875 + .375 * t)) - gap;
            t -= residual / (t2 * (7.5 + t * (-7.5 + 1.875 * t)));
        }
        depth = (1.0 - t) * (1.0 - t);
    } else if (depth >= 0.0) {
        // An empty or alpha-clamped pixel provides no valid signed exterior distance.
        return float3(10000.0, gradient);
    }
    float distance = -depth * normalDepth;
    if (outside.x > 0.0 || outside.y > 0.0) distance = max(distance, length(outside));
    return float3(distance * nativeOutputScale, gradient);
}
)";

inline constexpr std::string_view kMiGlassColor = R"(
uniform float4 miGlassTint;
uniform float4 miGlassTintBackdrop;
uniform float4 miGlassTone;
uniform float4 miGlassLuminanceCurve;
uniform float4 miGlassLuminance;
uniform float2 miGlassTintFilter;

// Private to the shader invocation and shared by the face and edge completion.
float4 miGlassWideBlur = float4(1.0);

float miGlassLuma(float3 color) {
    return dot(color, float3(.2126, .7152, .0722));
}
float3 miGlassAdjust(float3 color, float saturation, float brightness) {
    float luma = dot(color, float3(.2125, .7153, .0721));
    return mix(float3(luma), color, saturation) + brightness;
}
float3 miGlassDarker(float3 color) {
    if (miGlassTintFilter.y == 0.0) return color;
    float luma = miGlassLuma(color);
    float start = miGlassLuminance.z;
    float end = miGlassLuminance.w;
    float weight = end > start ? smoothstep(start, end, luma)
                 : end < start ? 1.0 - smoothstep(end, start, luma) : step(start, luma);
    return mix(color, float3(.07874, .02848, .09278), miGlassTintFilter.y * weight);
}
float4 applyMiGlassColor(float4 face) {
    float alpha = face.a;
    if (alpha <= .000001) return face;
    float3 color = miGlassDarker(face.rgb / alpha);
    if (miGlassLuminance.x != 0.0) {
        float luma = clamp(miGlassLuma(color), 0.0, 1.0);
        float4 c = miGlassLuminanceCurve;
        float adjusted = clamp(((c.x * luma + c.y) * luma + c.z) * luma + c.w, 0.0, 1.0);
        if (miGlassLuminance.y > .5) {
            float ratio = adjusted / max(luma, .01) * smoothstep(0.0, .1, luma);
            color *= mix(1.0, ratio, miGlassLuminance.x);
        } else {
            color = mix(color, float3(adjusted), miGlassLuminance.x);
        }
    }
    color = miGlassAdjust(color, miGlassTone.x, miGlassTone.y);
    if (miGlassTint.a != 0.0 || miGlassTintBackdrop.x != 1.0 || miGlassTintBackdrop.y != 0.0) {
        float3 backdrop = float3(1.0);
        if (miGlassTintBackdrop.x != 1.0) {
            backdrop = miGlassAdjust(miGlassDarker(miGlassWideBlur.rgb / max(miGlassWideBlur.a, .000001)),
                miGlassTintBackdrop.z, miGlassTintBackdrop.w);
            backdrop = mix(backdrop, float3(1.0), miGlassTintBackdrop.x);
        }
        float luminance = clamp(miGlassLuma(backdrop), 0.0, 1.0);
        float burn = pow(luminance, miGlassTintFilter.x) - .5;
        float ratio = .8 * mix(luminance, 1.0, 1.587 * burn * burn * burn + .5);
        float3 tint = mix(float3(1.0), backdrop, ratio);
        float tintMean = dot(tint, float3(1.0 / 3.0));
        tint = mix(float3(tintMean), tint, smoothstep(0.0, .4, length(backdrop - tintMean)));
        tint = mix(tint, miGlassTint.rgb, miGlassTint.a);
        color = mix(color * tint, tint, miGlassTintBackdrop.y * ratio);
    }
    return float4(color * alpha, alpha);
}
float4 finishMiGlassColor(float4 completed, float3 original) {
    float alpha = completed.a;
    if (alpha <= .000001 || (miGlassTone.z == 1.0 && miGlassTone.w == 0.0)) return completed;
    // Glasmio stores signed source-over contributions to the original backdrop.
    float3 color = completed.rgb + (1.0 - alpha) * original;
    if (miGlassTone.z != 1.0) {
        color = pow(max(color, float3(0.0)), float3(miGlassTone.z));
        if (alpha < 1.0) alpha = pow(alpha, miGlassTone.z);
    }
    if (miGlassTone.w > 0.0) {
        color = mix(clamp(color, 0.0, 1.0), miGlassTint.rgb, miGlassTone.w);
    }
    return float4(color - (1.0 - alpha) * original, alpha);
}
)";

inline constexpr std::string_view kMiGlassBackdrop = R"(
    // The original uses a wide blur sampled in display coordinates before refraction.
    if (miGlassTintBackdrop.x != 1.0) {
        miGlassWideBlur = nativeAtlasSample(samplePoint, nativeGlassLod(nativeAtlasRadii.y));
    }
)";

inline constexpr std::string_view kCompletionBindings = R"(
float4 nativeCompletionFaceForAppearance(float4 sampled, bool targetAlternate, bool sourceAlternate) {
    float4 result = sampled;
    if (materialOpacity > 0.0) result = mix(result, endpoint_navigationMaterialFaceRaw(result), materialOpacity);
)";

inline constexpr std::string_view kCompletionBindingsEnd = R"(
    return result;
}
float4 nativeCompletionTint(float4 destination, float3 original, float mask, float coverage, bool source, bool alternate) {
    return destination;
}
)";

inline constexpr std::string_view kCompletionShape = R"(
    float2 p = coordinate - nativeOutputOrigin;
    float3 rawShapeField = float3(0.0);
    float3 field = float3(0.0);
    float coverage = 0.0;
    float ring = 0.0;
    // Reuse one inlining site for the shape field and offset ring field.
    for (int i = 0; i < 2; ++i) {
        float2 query = i == 0 ? p : p - float2(0.0, 8.0 * nativeOutputDensity);
        float3 sampled = demoMaterialField(query);
        if (i == 0) {
            rawShapeField = sampled;
            field = float3(sampled.x / nativeOutputScale, sampled.yz);
            coverage = nativeGlassShapeCoverage(field, 1.0);
            if (coverage <= 0.0) return half4(0.0);
            if (field.x < -36.0 * nativeOutputDensity || nativeEdgeAlpha <= 0.0) break;
        } else {
            ring = nativeGlassRingCoverage(sampled.x / nativeOutputScale, 1.0,
                nativeOutputDensity, nativeClearFraction) * nativeEdgeAlpha;
        }
    }

    // Reflect the exterior key/fill strip across the silhouette. Apply the original
    // shading inside the surface, then multiply all material effects by its coverage.
    float key = field.x >= -.5333333333333333 * nativeOutputDensity - 1.0 && nativeEdgeAlpha > 0.0
        ? nativeGlassStrokeKeyFill(float3(-field.x, field.yz), nativeOutputDensity, 1.0, nativeKeyThreshold) * nativeEdgeAlpha
        : 0.0;
    float2 samplePoint = nativeTextureOrigin + p * nativeOutputScale;
    float4 filtered = nativeAtlasFiltered(samplePoint, rawShapeField);
    float tintMask = 0.0;
)";

inline constexpr std::string_view kCompletionCall = R"(
    float4 completed = nativeCompletionAppearance(filtered, original,
        1.0, key, ring, tintMask, highlightMask, false, false);
)";

inline constexpr std::string_view kPressUniforms = R"(
uniform shader nativePress;
uniform float pressStrength;
)";

inline constexpr std::string_view kPressCompletion = R"(
    if (pressStrength > 0.0) {
        float press = float(nativePress.eval(p).a);
        if (press > 0.0) {
            float gain = nativeKeyThreshold > 0.0 ? 4.0 : 1.6666666667;
            completed = float4(nativeApplyPressGlow(half4(completed), 0.0,
                press * press * pressStrength, gain));
        }
    }
)";

inline std::string composeCompletion(std::string_view sampling, bool useNormal, bool usePress, bool useHostColor) {
    using namespace glasmio;
    const std::string_view normalUniforms = useNormal ? kNormalUniforms : std::string_view{};
    const std::string_view pressUniforms = usePress ? kPressUniforms : std::string_view{};
    const std::string_view pressFunctions = usePress ? kNativePressGlowApplyFunctions : std::string_view{};
    const std::string_view pressCompletion = usePress ? kPressCompletion : std::string_view{};
    std::string shader;
    for (const auto part : std::initializer_list<std::string_view>{
             kGlassSdfShader,
             sampling,
             kNativeAtlasMaterialFunctions,
             kNavigationMaterialEndpointNoFillNoTint,
             kNativeGlassEdgeFunctions,
             kNativeCasdfHighlightMaskFunctions,
             kNativeVibrantColorMatrixFunctions,
             kNativeGlassCompletionShaderPrefixBody,
             normalUniforms,
             pressUniforms,
             useHostColor ? kMiGlassColor : std::string_view{},
             useNormal ? kNormalField : kAnalyticField,
             pressFunctions,
             kCompletionBindings,
             useHostColor ? "    result = applyMiGlassColor(result);\n" : "",
             kCompletionBindingsEnd,
             kNativeGlassCompletionShaderBodyPrefixWithoutShadow,
             kCompletionShape,
             useHostColor ? kMiGlassBackdrop : std::string_view{},
             kNativeGlassCompletionAfterTintMaskWithoutShadow,
             "nativeAtlasBilinear(samplePoint, 0)",
             kNativeGlassCompletionOriginalSuffixWithoutShadow,
             kCompletionCall,
             pressCompletion,
             useHostColor ? "    completed = finishMiGlassColor(completed, original);\n" : "",
             "    completed *= coverage;\n",
             kNativeGlassCompletionShaderSuffix,
         }) {
        shader.append(part);
    }
    return shader;
}

// Optional parameters follow the material uniforms in normal, press and MiGlass color order.
inline const std::string& materialShader(bool colorManaged, bool useNormal, bool usePress,
                                        bool useHostColor) {
    using namespace glasmio;
    const auto build = [](bool managed, bool normal, bool press, bool tint) {
        const std::string_view sampling = managed ? kNativeRegularHardwareManagedSampling
                                                  : kNativeRegularHardwareSdrSampling;
        return composeCompletion(sampling, normal, press, tint);
    };
    // Lazily compose the requested topology; common analytic surfaces carry no extra children.
    struct Variant {
        std::once_flag init;
        std::string source;
    };
    static std::array<Variant, 16> variants;
    const int index = int(colorManaged) | (int(useNormal) << 1) | (int(usePress) << 2) | (int(useHostColor) << 3);
    auto& variant = variants[index];
    std::call_once(variant.init, [&] {
        variant.source = build(colorManaged, useNormal, usePress, useHostColor);
    });
    return variant.source;
}

}  // namespace demo_material_detail

inline const std::string& demoMaterialShaderSource(bool colorManaged = false, bool useNormal = false, bool usePress = false,
                                                   bool useHostColor = false) {
    return demo_material_detail::materialShader(colorManaged, useNormal, usePress, useHostColor);
}

}  // namespace hyperapple
