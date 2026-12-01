// SPDX-License-Identifier: Apache-2.0
#version 450
#extension GL_GOOGLE_include_directive : require

#ifndef HYOS_GLASS_LEGACY
#define HYOS_GLASS_LEGACY 0
#endif

layout(location = 0) in vec2 v_texcoord;
layout(location = 1) in vec3 v_screen_pos;
layout(location = 0) out vec4 fragColor;

layout(set = 0, binding = 64, std140) uniform MiGlassParameters {
    vec2 uResolution;
    float lastMipLevel;
    float tintAdjustment;  // std140 padding before uGeoPxSize in the stock block.
    vec3 uGeoPxSize;
    float uShapeEdgePx;
    float uShapeEdgePow;
    float uShapeThicknessPx;
    float uShapeReflectOffsetPx;
    vec3 uDirectionalLightDirection;
    float uDirectionalLightIntensity;
    float uDirectionalLightOppositeIntensity;
    float uDirectionalLightAngleRange;
    float uDirectionalLightLightWidth;
#if HYOS_GLASS_LEGACY
    float uDarker;
    vec2 uDarkerRange;
#endif
    float uRefractIOR;
    float uReflectionStrength;
    float uReflectionLighten;
    float uDirectionalLightEdgePow;
#if HYOS_GLASS_LEGACY
    float uInnerColorMix;
    float uBgColorSaturation;
#endif
    vec4 uGlassColor;
#if HYOS_GLASS_LEGACY
    float uBgColorBrightness;
    float uInnerColorWhite;
    vec4 uLuminanceValues;
#endif
    float uInnerBottom;
#if HYOS_GLASS_LEGACY
    float uLuminanceAmount;
    float uSaturation;
    float uBrightness;
#endif
    float uRefractBlurScale;
    float uColorPow;
    float uAlpha;
    vec2 uInvResolution;
    vec2 uScale;
    uint uUseMaskTex;
    uint uHit;
#if HYOS_GLASS_LEGACY
    float uBurn;
#endif
    float uUnshade;
    vec2 uRotationTrig;
    uint uIconMove;
    vec2 uIconGeoPxPos;
    float iLightRadius;
    vec3 uIconGeoPxSize;
    float uIconLightStrength;
#if HYOS_GLASS_LEGACY
    vec2 uResolution2;
    vec2 uInvResolution2;
#endif
    vec3 uDynamicLightDirection;
    uint uHasRotation;
#if !HYOS_GLASS_LEGACY
    uint uUsePowGate;
#endif
    mat2x4 srcTF;
    mat2x4 destTF;
    mat3x4 gamutTransform;
    int colorSpaceConvertMode;
    // Both extension fields fit in the engine's existing uniform allocation.
    float signedDensity;
    vec2 mip0Size;
#if !HYOS_GLASS_LEGACY
    layout(offset = 384) vec4 uLuminanceValues;
    vec4 uTintColor;
    vec2 uDarkerRange;
    uint uTintEnabled;
    float uBgColorSaturation;
    float uBgColorBrightness;
    float uLuminanceAmount;
    float uSaturation;
    float uBrightness;
    float uInnerColorWhite;
    float uInnerColorMix;
    float uBurn;
    float uDarker;
#endif
} glass;

layout(set = 0, binding = 65) uniform sampler2D mipAtlas;
#if HYOS_GLASS_LEGACY
layout(set = 0, binding = 66) uniform sampler2D uBgColorTex;
layout(set = 0, binding = 67) uniform sampler2D uMaskTex;
layout(set = 0, binding = 68) uniform sampler2D uSdfTex;
#else
layout(set = 0, binding = 66) uniform sampler2D uMaskTex;
layout(set = 0, binding = 67) uniform sampler2D uSdfTex;
#endif

const vec3 kLuminance = vec3(.2126, .7152, .0722);

vec2 screenPoint() {
    float z = v_screen_pos.z;
    float divisor = abs(z) < .000001 ? (z < 0.0 ? -.000001 : .000001) : z;
    return v_screen_pos.xy / divisor;
}

vec2 atlasScale;
float captureScale;

vec2 atlasDisplacement(vec2 gradient, float displacement) {
    if (glass.uHasRotation != 0u) {
        vec2 rotation = glass.uRotationTrig;
        gradient = vec2(gradient.x * rotation.x - gradient.y * rotation.y,
                        gradient.x * rotation.y + gradient.y * rotation.x);
    }
    return gradient * displacement * atlasScale / captureScale;
}

vec3 shapeField(vec2 folded, vec2 quadrant, vec2 sdfPosition) {
    vec4 sdf = textureLod(uSdfTex, sdfPosition, 0.0);
    vec2 gradient = sdf.xy * quadrant;
    vec2 axisNormal = folded.x <= folded.y ? vec2(-quadrant.x, 0.0) : vec2(0.0, -quadrant.y);
    float distance = sdf.z;
    float edge = glass.uShapeEdgePx;
    float nearestSide = -min(folded.x, folded.y);
    if (distance <= -edge + max(edge * .0005, .001)) {
        // The OEM texture stores distance only through its optical edge. Beyond
        // it the nearest straight side supplies depth for the Glasmio inner ring.
        distance = min(distance, nearestSide);
    }
    if (nearestSide > 0.0) distance = max(distance, nearestSide);
    float squaredMagnitude = dot(gradient, gradient);
    return vec3(distance, squaredMagnitude >= .000001 ? gradient * inversesqrt(squaredMagnitude) : axisNormal);
}

vec3 shapeField(vec2 localPoint, float size) {
    vec2 extent = glass.uGeoPxSize.xy;
    vec2 folded = min(localPoint, extent - localPoint);
    vec2 quadrant = mix(vec2(1.0), vec2(-1.0), step(extent * .5, localPoint));
    return shapeField(folded, quadrant, clamp(folded / size, 0.0, 1.0));
}

vec3 boundaryField(vec2 folded, vec2 quadrant, vec2 sdfPosition, float size, vec2 fallbackNormal) {
    // Impeller binds this texture with nearest filtering. Recover the geometric
    // distance and gradient from the same four texels.
    vec2 textureExtent = vec2(textureSize(uSdfTex, 0));
    vec2 texel = sdfPosition * textureExtent - .5;
    vec2 cell = clamp(floor(texel), vec2(0.0), textureExtent - 2.0);
    vec2 fraction = texel - cell;
    // A gather at the texture border duplicates texels and loses the slope.
    vec4 corners = textureGather(uSdfTex, (cell + 1.0) / textureExtent, 2);
    vec2 columns = mix(corners.wz, corners.xy, fraction.y);
    float distance = mix(columns.x, columns.y, fraction.x);
    float side = -min(folded.x, folded.y);
    // Clamped texels cannot extend the distance through the straight sides.
    if (distance <= side) {
        vec2 normal = folded.x <= folded.y ? vec2(-quadrant.x, 0.0) : vec2(0.0, -quadrant.y);
        return vec3(side, normal);
    }
    vec2 gradient = vec2(columns.y - columns.x,
                        mix(corners.x - corners.w, corners.y - corners.z, fraction.x));
    gradient *= (textureExtent / size) * quadrant;
    if (dot(gradient, gradient) < .000001) gradient = fallbackNormal;
    return vec3(distance, gradient);
}

float pixelCoverage(float distance, vec2 projectedGradient) {
    // The distance of a point in the pixel is the sum of two uniform
    // intervals. Integrating the resulting trapezoid gives its covered area.
    float major = max(max(projectedGradient.x, projectedGradient.y), .0001);
    float minor = min(projectedGradient.x, projectedGradient.y);
    float uncovered = clamp(.5 + distance / major, 0.0, 1.0);
    float tail = .5 * (major + minor) - abs(distance);
    if (minor > 0.0 && tail < minor) {
        float h = max(tail, 0.0);
        float area = .5 * (h / major) * (h / minor);
        return distance < 0.0 ? 1.0 - area : area;
    }
    return 1.0 - uncovered;
}

vec3 applyTransfer(vec3 value, mat2x4 transfer) {
    vec3 magnitude = abs(value);
    vec3 lower = magnitude * transfer[0].w + transfer[1].z;
    vec3 upper = pow(max(magnitude * transfer[0].y + transfer[0].z, 0.0),
                     vec3(transfer[0].x)) + transfer[1].y;
    return sign(value) * mix(lower, upper, step(vec3(transfer[1].x), magnitude));
}

vec3 outputColor(vec3 color) {
    vec3 linear = applyTransfer(color, glass.srcTF);
    if (glass.colorSpaceConvertMode == 1) {
        linear = mat3(glass.gamutTransform[0].xyz, glass.gamutTransform[1].xyz,
                      glass.gamutTransform[2].xyz) * linear;
    }
    return applyTransfer(linear, glass.destTF);
}

vec4 encodeRelative(vec4 color, vec4 backdrop) {
    bool convert = glass.colorSpaceConvertMode == 1 || glass.colorSpaceConvertMode == 2;
    if (!convert || color.a <= .000001) return color;
    if (color.a == 1.0 || backdrop.a <= .000001) {
        return vec4(outputColor(color.rgb / color.a) * color.a, color.a);
    }
    vec3 source = backdrop.rgb / backdrop.a;
    vec3 actual = color.rgb + (1.0 - color.a) * source;
    return vec4(outputColor(actual) - (1.0 - color.a) * outputColor(source), color.a);
}

vec3 darkenGlassColor(vec3 color) {
    if (glass.uDarker == 0.0) return color;
    float luma = dot(color, kLuminance);
    float start = glass.uDarkerRange.x;
    float end = glass.uDarkerRange.y;
    float weight = end > start ? smoothstep(start, end, luma)
                 : end < start ? 1.0 - smoothstep(end, start, luma) : step(start, luma);
    float darkness = glass.uDarker * weight;
    return mix(color, vec3(.07874, .02848, .09278), darkness);
}

#if !HYOS_GLASS_LEGACY
vec4 nativeAtlasBilinear(vec2 coordinate, int level);
#endif

vec4 stateTint(vec4 faceColor, vec2 screen) {
#if HYOS_GLASS_LEGACY
    vec4 tint = glass.uGlassColor;
#else
    if (glass.uTintEnabled == 0u) return faceColor;
    vec4 tint = glass.uTintColor;
#endif
    vec3 color = darkenGlassColor(faceColor.rgb);
    if (glass.uLuminanceAmount != 0.0) {
        float alpha = max(faceColor.a, .0001);
        float luma = clamp(dot(color, kLuminance) / alpha, 0.0, 1.0);
        vec4 curve = glass.uLuminanceValues;
        float curved = clamp(((curve.x * luma + curve.y) * luma + curve.z) * luma + curve.w, 0.0, 1.0);
        color = mix(color, vec3(curved * alpha), glass.uLuminanceAmount);
    }
    const vec3 saturationLuma = vec3(.2125, .7153, .0721);
    color = mix(vec3(dot(color, saturationLuma)), color, glass.uSaturation);
    color += glass.uBrightness * faceColor.a;

#if HYOS_GLASS_LEGACY
    uint pressed = glass.uHit;
    float exponent = max(glass.uBurn, .5);
#else
    // The original modern path bakes this color before it applies pressed lighting.
    const uint pressed = 0u;
    float exponent = glass.uBurn;
#endif
    vec3 fill = vec3(1.0);
    if (glass.uInnerColorMix != 0.0 ||
        (tint.a != 1.0 && (glass.uInnerColorWhite != 1.0 || pressed != 0u))) {
        if (glass.uInnerColorWhite != 1.0) {
#if HYOS_GLASS_LEGACY
            vec4 hostFill = textureLod(uBgColorTex, (screen - glass.uResolution2) * glass.uInvResolution2, 0.0);
#else
            // Reuse the broadest Glasmio level for MiGlass's separate backdrop fill.
            vec4 hostFill = nativeAtlasBilinear((screen - glass.uResolution) * atlasScale, int(glass.lastMipLevel));
#endif
            vec3 background = darkenGlassColor(hostFill.rgb);
            fill = mix(vec3(dot(background, saturationLuma)), background, glass.uBgColorSaturation);
            fill += glass.uBgColorBrightness * hostFill.a;
            fill = mix(fill, vec3(1.0), glass.uInnerColorWhite);
        }
        fill.gb += vec2(.19995117, .04998779) * float(pressed);
        float luma = clamp(dot(fill, kLuminance), 0.0, 1.0);
        float burn = pow(luma, exponent) - .5;
        float ratio = .8 * mix(luma, 1.0, 1.587 * burn * burn * burn + .5);
        color = mix(color, vec3(1.0), glass.uInnerColorMix * ratio);
        vec3 wash = mix(vec3(1.0), fill, ratio);
#if !HYOS_GLASS_LEGACY
        vec3 neutral = vec3(dot(wash, vec3(1.0 / 3.0)));
        wash = mix(neutral, wash, smoothstep(0.0, .4, length(fill - neutral)));
#endif
        fill = wash;
    }
    return vec4(color * mix(fill, tint.rgb, tint.a), faceColor.a);
}

vec4 finishGlass(vec4 completed, vec3 backdrop) {
#if HYOS_GLASS_LEGACY
    bool applyPower = glass.uColorPow != 1.0;
#else
    bool applyPower = glass.uUsePowGate != 0u && glass.uColorPow != 1.0;
#endif
    if (!applyPower && glass.uUnshade == 0.0) return completed;

    // The completion stores a signed correction over the backdrop at its edges.
    vec3 remainder = (1.0 - completed.a) * backdrop;
    vec3 color = completed.rgb + remainder;
    if (applyPower) color = pow(max(color, 0.0), vec3(glass.uColorPow));
    color = clamp(color, 0.0, 1.0) - remainder;
    completed.rgb = mix(color, glass.uGlassColor.rgb * completed.a, glass.uUnshade);
    return completed;
}

float directionalLight(vec3 normal, vec3 light, float angle) {
    float direct = dot(normal, light);
    float opposite = 2.0 * normal.z * light.z - direct;
    vec2 alignment = clamp(vec2(direct, opposite), -1.0, 1.0);
    vec2 spread = max(1.0 - acos(alignment) / max(angle, .000001), 0.0);
    return dot(max(alignment, 0.0) * spread,
               vec2(glass.uDirectionalLightIntensity, glass.uDirectionalLightOppositeIntensity));
}

vec4 applyIconLight(vec4 faceColor, vec3 field, vec2 screen) {
    if (glass.uIconMove == 0u || glass.uIconLightStrength <= 0.0) return faceColor;
    vec2 size = glass.uIconGeoPxSize.xy;
    if (any(lessThanEqual(size, vec2(0.0)))) return faceColor;
    vec2 pos = (screen - glass.uIconGeoPxPos) / size;
    float amount = 0.0;
    if (glass.uIconMove == 1u && all(greaterThanEqual(pos, vec2(0.0))) && all(lessThanEqual(pos, vec2(1.0)))) {
        amount = smoothstep(0.0, 1.0, textureLod(uMaskTex, pos, 0.0).r) * glass.uIconLightStrength;
    }
    vec3 dynamicDirection = glass.uDynamicLightDirection;
    if (field.x > -glass.uShapeEdgePx && dot(dynamicDirection, dynamicDirection) > 0.0) {
        vec3 normal = normalize(vec3(field.y, -field.z, 1.0));
        float light = directionalLight(normal, normalize(dynamicDirection),
                                       3.14159265 * glass.uDirectionalLightAngleRange);
        float spot = 1.0 - smoothstep(0.0, 1.0, length(2.0 * pos - 1.0));
        amount += light * spot * glass.uIconLightStrength * (glass.uIconMove == 2u ? 3.0 : 1.0);
    }
    if (amount <= .000001) return faceColor;
    vec3 color = faceColor.rgb / max(faceColor.a, .000001);
    float luminance = dot(color, kLuminance);
    float balance = smoothstep(0.0, .5, luminance);
    float gain = smoothstep(0.0, 1.0, amount) * mix(.75, .4, balance);
    color += gain * (color + mix(1.0 - luminance, luminance, balance));
    return vec4(color * faceColor.a, faceColor.a);
}

float pointScale = 1.0;
float nativeAtlasLastLevel = 0.0;
float nativeAtlasMipRow = 0.0;
vec2 invAtlasTextureSize = vec2(1.0);
vec2 nativeAtlasRadii = vec2(0.0);
const vec3 nativeAtlasBlurParameters = vec3(-25.0, 0.0, 0.0);
vec4 nativeAtlasLensParameters = vec4(0.0);
vec3 nativeAtlasFillWeights = vec3(0.0);
vec4 face = vec4(0.0);
vec4 faceFill = vec4(0.0);
float luminanceRollOff = 0.0;
vec2 positionOnScreen = vec2(0.0);

const float nativeAtlasOuterOpacity = .6;
const float materialOpacity = 1.0;
const vec4 nativeVibrantRow0 = vec4(1.1201999187, -.1894000024, -.0189999994, 0.0);
const vec4 nativeVibrantRow1 = vec4(-.0562999994, .9870999455, -.0190999994, 0.0);
const vec4 nativeVibrantRow2 = vec4(-.0562999994, -.1893000007, 1.1574000120, 0.0);
const vec4 nativeVibrantRow3 = vec4(0.0, 0.0, 0.0, 1.0);
const vec4 nativeVibrantBias = vec4(.1471000016, .1471000016, .1471000016, 0.0);
const vec2 nativeVibrantClamp = vec2(1.2, 0.0);
const vec4 nativeIdleColor = vec4(0.0);
const vec4 nativeOverlayColor = vec4(0.0);
#define nativeAtlasBaseSize glass.mip0Size

vec4 readAtlas(vec2 coordinate) {
    return textureLod(mipAtlas, coordinate * invAtlasTextureSize, 0.0);
}

vec4 nativeCompletionFaceForAppearance(vec4 sampled, bool targetAlternate, bool sourceAlternate);
vec4 nativeCompletionTint(vec4 destination, vec3 original, float mask, float coverage, bool source, bool alternate) {
    return destination;
}

#include "hyos_glasmio.glsl"

vec4 nativeCompletionFaceForAppearance(vec4 sampled, bool targetAlternate, bool sourceAlternate) {
    return stateTint(endpoint_navigationMaterialFaceRaw(sampled), positionOnScreen);
}

void main() {
    float opacity = clamp(glass.uAlpha, 0.0, 1.0);
    float density = abs(glass.signedDensity);
    atlasScale = glass.uInvResolution * glass.mip0Size;
    captureScale = min(atlasScale.x, atlasScale.y);
    if (opacity <= 0.0 || density <= 0.0 || captureScale <= 0.0 || any(lessThan(glass.mip0Size, vec2(1.0)))) {
        fragColor = vec4(0.0);
        return;
    }
    bool dark = glass.signedDensity < 0.0;
    vec2 extent = glass.uGeoPxSize.xy;
    vec2 surfacePoint = v_texcoord * extent;
    vec2 surfaceDx = dFdx(surfacePoint);
    vec2 surfaceDy = dFdy(surfacePoint);
    vec2 folded = min(surfacePoint, extent - surfacePoint);
    vec2 quadrant = mix(vec2(1.0), vec2(-1.0), step(extent * .5, surfacePoint));
    float sdfSize = max(glass.uGeoPxSize.z, glass.uShapeEdgePx) + 10.0;
    vec2 sdfPosition = clamp(folded / sdfSize, 0.0, 1.0);
    vec3 surfaceField = shapeField(folded, quadrant, sdfPosition);
    float strokeHeight = .5333333333333333 * density;
    vec2 localPixel = vec2(length(surfaceDx), length(surfaceDy));
    const float clipAllowance = 1.75;
    float outlineBand = clipAllowance * length(localPixel) + .5 * (localPixel.x + localPixel.y) + 1.5;
    float coverage = 1.0;
    float key = 0.0;
    vec3 lightField = surfaceField;
    if (surfaceField.x > -density - outlineBand) {
        if (surfaceField.x >= outlineBand) {
            fragColor = vec4(0.0);
            return;
        }
        vec3 outline = boundaryField(folded, quadrant, sdfPosition, sdfSize, surfaceField.yz);
        vec2 footprint = abs(vec2(dot(outline.yz, surfaceDx), dot(outline.yz, surfaceDy)));
        // HyOS can truncate the draw inside the SDF's zero contour. Keep
        // the full antialiasing ramp on the surviving side of the hard clip.
        float distance = outline.x + clipAllowance * length(footprint) + .5 * (footprint.x + footprint.y);
        coverage = pixelCoverage(distance, footprint);
        if (coverage <= 0.0) {
            fragColor = vec4(0.0);
            return;
        }
        float strip = 1.0 - pixelCoverage(distance + strokeHeight, footprint) / coverage;
        vec2 normal = normalize(outline.yz);
        // Cosines of the Glasmio dark and light key angles in float32.
        float keyThreshold = dark ? .2588190734386444 : -.2756373584270477;
        float keyLight = strip * nativeHighlightAngular(normal.x, keyThreshold);
        float fillLight = strip * nativeHighlightAngular(-normal.x, keyThreshold);
        key = nativeHighlightBias(keyLight, .5) + nativeHighlightBias(fillLight, .5);
        // Extend the smoothed normal into the direct highlight, then return to
        // the material's original field for the deeper optical shading.
        float edgeMix = 1.0 - smoothstep(.5 * density, density + outlineBand, -distance);
        lightField = mix(surfaceField, vec3(distance, normal), edgeMix);
    }
    float depth = surfaceField.x;
    float ring = 0.0;
    if (depth >= -36.0 * density) {
        float ringDistance = shapeField(surfacePoint - vec2(0.0, 8.0 * density), sdfSize).x;
        ring = nativeGlassRingCoverage(ringDistance, 1.0, density, 0.0);
    }
    float highlightMask = -lightField.x < 8.0 * density + 1.0
        ? nativeCasdfHighlightCoverage(lightField.x, lightField.yz, density, 0.0, .75)
        : 0.0;

    pointScale = density * captureScale;
    nativeAtlasRadii = vec2(5.0, 8.0) * pointScale;
    nativeAtlasLensParameters = vec4(1.0 / (12.5 * pointScale), -25.0 * pointScale,
                                    1.0 / (16.0 * pointScale), 16.0 * pointScale);
    nativeAtlasFillWeights = vec3(dark ? .9 : 0.0, dark ? 0.0 : .9, .5);
    face = dark ? vec4(1.3, .125, 1.125, 1.0) : vec4(1.2, .4, 1.03, 1.0);
    faceFill = vec4(1.0, 1.0, 1.0, dark ? 0.0 : .2);
    luminanceRollOff = dark ? .4 : 0.0;
    if (glass.tintAdjustment < 0.0) {
        float clear = min(-glass.tintAdjustment, 1.0);
        nativeAtlasFillWeights.xy *= 1.0 - .25 * clear;
        nativeAtlasFillWeights.z *= 1.0 - clear;
        faceFill.a *= 1.0 - clear;
    } else if (glass.tintAdjustment > 0.0) {
        float tinted = min(glass.tintAdjustment, 1.0);
        nativeAtlasFillWeights.z = mix(.5, 1.0, tinted);
        faceFill = dark ? vec4(.125, .125, .125, .5 * tinted)
                        : vec4(1.0, 1.0, 1.0, mix(.2, .5, tinted));
    }
    vec2 atlasTextureSize = vec2(textureSize(mipAtlas, 0));
    invAtlasTextureSize = 1.0 / atlasTextureSize;
    nativeAtlasMipRow = atlasTextureSize.x == glass.mip0Size.x ? 1.0 : 0.0;
    nativeAtlasLastLevel = glass.lastMipLevel;
    positionOnScreen = screenPoint();
    vec2 samplePoint = (positionOnScreen - glass.uResolution) * atlasScale;
    vec4 filtered = nativeAtlasFiltered(samplePoint, vec3(depth * captureScale, surfaceField.yz));
    vec4 original = vec4(0.0);
    if (coverage != 1.0 || filtered.a != 1.0 || highlightMask > 0.0 || key > .000001) {
        original = nativeAtlasBilinear(samplePoint, 0);
    }
    vec3 backdrop = original.rgb / max(original.a, .000001);
    vec4 completed = nativeCompletionAppearance(filtered, backdrop, 1.0, key, ring, 0.0,
                                                highlightMask, false, false);
    if (glass.uInnerBottom != 0.0) {
        float bottom = smoothstep(0.0, 1.0, v_texcoord.y);
        completed.rgb += glass.uInnerBottom * bottom * bottom * completed.a;
    }
    completed = applyIconLight(completed, surfaceField, positionOnScreen);
    if (glass.uHit != 0u) {
        completed = nativeApplyPressGlow(completed, 0.0, .75, dark ? 4.0 : 1.6666666667);
    }
    completed = finishGlass(completed, backdrop);
    fragColor = encodeRelative(completed * coverage, original) * opacity;
}
