"use strict";

(() => {
  // Exact 1:1 WebGL2 port of HyperAppleGlass DemoMaterial + Glasmio optical kernels
  // for the WebUI clarity preview, with automatic fallback to SVG/CSS filters.
  const COMPUTE_13_TAP_WEIGHTS = [0.10546875, 0.0902099609375, 0.07708740234375, 0.05633544921875];
  const COMPUTE_13_TAP_OFFSETS = [1.0, 2.0];
  const CAPTURE_SCALE = 0.5;
  const EXTENT_DP = 50.0;
  const INNER_HEIGHT_DP = 12.5;
  const INNER_AMOUNT_DP = 25.0;
  const OUTER_HEIGHT_DP = 16.0;
  const OUTER_AMOUNT_DP = 16.0;
  const DARK_ANGLE = 1.3089969389957472;
  const REGULAR_ANGLE_SDR = 1.8500490071139892;

  const VERT_SOURCE = `#version 300 es
precision highp float;
in vec2 aPosition;
void main() {
  gl_Position = vec4(aPosition, 0.0, 1.0);
}
`;

  const BACKDROP_FRAG_SOURCE = `#version 300 es
precision highp float;
uniform sampler2D uBackdropTex;
uniform vec2 uViewportSize;
uniform vec2 uBackdropSize;
uniform vec2 uScrollOffset;
uniform float uFlipY;
uniform float uCoordScale;
out vec4 fragColor;

void main() {
  vec2 pos = vec2(gl_FragCoord.x, uFlipY > 0.5 ? uViewportSize.y - gl_FragCoord.y : gl_FragCoord.y);
  vec2 sampleCoord = clamp(pos * uCoordScale + uScrollOffset, vec2(0.5), uBackdropSize - vec2(0.5));
  fragColor = texture(uBackdropTex, sampleCoord / uBackdropSize);
}
`;

  const DOWNSAMPLE_FRAG_SOURCE = `#version 300 es
precision highp float;
uniform sampler2D uContent;
uniform vec2 uBaseSize;
uniform vec2 uLevelSize;
uniform vec2 uOutputSize;
uniform vec4 uKernelWeights;
uniform vec2 uKernelOffsets;
out vec4 fragColor;

vec4 nativeMipBilinear(vec2 coordinate) {
  vec2 pixel = clamp(coordinate - 0.5, vec2(0.0), uLevelSize - 1.0);
  return texture(uContent, (pixel + 0.5) / uLevelSize);
}

vec4 nativeMipKernel(vec2 center, vec2 inner, vec2 outer) {
  vec4 axisInner =
    nativeMipBilinear(center + vec2(0.0, -inner.y)) +
    nativeMipBilinear(center + vec2(-inner.x, 0.0)) +
    nativeMipBilinear(center + vec2(0.0, inner.y)) +
    nativeMipBilinear(center + vec2(inner.x, 0.0));
  vec4 value = axisInner * uKernelWeights.y + nativeMipBilinear(center) * uKernelWeights.x;

  vec4 diagonal =
    nativeMipBilinear(center - inner) +
    nativeMipBilinear(center + vec2(-inner.x, inner.y)) +
    nativeMipBilinear(center + vec2(inner.x, -inner.y)) +
    nativeMipBilinear(center + inner);
  value += diagonal * uKernelWeights.z;

  vec4 axisOuter =
    nativeMipBilinear(center + vec2(-outer.x, 0.0)) +
    nativeMipBilinear(center + vec2(0.0, -outer.y)) +
    nativeMipBilinear(center + vec2(0.0, outer.y)) +
    nativeMipBilinear(center + vec2(outer.x, 0.0));
  value += axisOuter * uKernelWeights.w;

  value.rgb = vec3(
    abs(value.r) < 0.00010001659393310547 ? 0.0 : value.r,
    abs(value.g) < 0.00010001659393310547 ? 0.0 : value.g,
    abs(value.b) < 0.00010001659393310547 ? 0.0 : value.b
  );
  return value;
}

void main() {
  vec2 index = floor(gl_FragCoord.xy);
  vec2 center = (index + 0.5) * uBaseSize / uOutputSize;
  vec2 texelStep = uBaseSize / uOutputSize;
  fragColor = nativeMipKernel(center, uKernelOffsets.x * texelStep, uKernelOffsets.y * texelStep);
}
`;

  const GLASS_FRAG_SOURCE = `#version 300 es
precision highp float;

uniform sampler2D uAtlasTex;
uniform sampler2D uBackdropTex;
uniform vec2 uViewportSize;
uniform vec2 uBackdropSize;
uniform vec2 uScrollOffset;
uniform float uCoordScale;
uniform vec2 uAtlasSize;

uniform vec2 uSize;
uniform vec4 uCornerRadii;
uniform vec2 uNativeAtlasBaseSize;
uniform float uNativeAtlasLastLevel;
uniform float uNativeAtlasMipRow;
uniform float uPointScale;
uniform vec2 uNativeAtlasRadii;
uniform vec3 uNativeAtlasBlurParameters;
uniform vec4 uNativeAtlasLensParameters;
uniform vec3 uNativeAtlasFillWeights;
uniform float uNativeAtlasOuterOpacity;
uniform float uMaterialOpacity;
uniform vec4 uFace;
uniform vec4 uFaceFill;
uniform float uLuminanceRollOff;
uniform vec4 uNativeVibrantRow0;
uniform vec4 uNativeVibrantRow1;
uniform vec4 uNativeVibrantRow2;
uniform vec4 uNativeVibrantRow3;
uniform vec4 uNativeVibrantBias;
uniform vec2 uNativeVibrantClamp;
uniform vec2 uNativeOutputOrigin;
uniform vec2 uNativeOutputScaleSize;
uniform float uNativeOutputScale;
uniform float uNativeOutputDensity;
uniform vec2 uNativeTextureOrigin;
uniform float uNativeClearFraction;
uniform float uNativeEdgeAlpha;
uniform float uNativeKeyThreshold;
uniform vec2 uNativeTopHighlight;

out vec4 fragColor;

vec2 nativeGlassSafeNormal(vec2 v) {
  return v / max(length(v), 0.000001);
}

vec3 nativeGlassRoundedField(vec2 point, vec2 halfExtent, vec2 radii, float normalMix) {
  if (min(abs(radii.x), abs(radii.y)) <= 0.000001) {
    vec2 edge = abs(point) - halfExtent;
    vec2 signs = vec2(point.x < 0.0 ? -1.0 : 1.0, point.y < 0.0 ? -1.0 : 1.0);
    vec2 normal = signs * (edge.x > edge.y ? vec2(1.0, 0.0) : vec2(0.0, 1.0));
    vec2 oval = nativeGlassSafeNormal(vec2(point.x, point.y * halfExtent.x / max(halfExtent.y, 0.000001)));
    return vec3(max(edge.x, edge.y), nativeGlassSafeNormal(mix(normal, oval, normalMix)));
  }
  vec2 r = max(abs(radii), vec2(0.001));
  float radius = min(r.x, r.y);
  vec2 inverseAxis = radius / r;
  vec2 local = point * inverseAxis;
  vec2 extent = halfExtent * inverseAxis;

  float expandedRadius = radius * 1.5286649465560913;
  vec2 curvature = clamp(2.8915570351735034 -
    1.4457785175867517 * (extent * 2.0) / expandedRadius, 0.0, 1.0);
  float baseRadius = mix(expandedRadius, radius, max(curvature.x, curvature.y));
  vec2 edge = abs(local) - extent;
  vec2 circle = edge + baseRadius;
  float interior = min(max(circle.x, circle.y), 0.0);
  vec2 z = max((edge + expandedRadius) / expandedRadius, 0.0);
  float largest = max(z.x, z.y);
  float t = largest > 0.0 ? clamp(min(z.x, z.y) / largest, 0.0, 1.0) : 0.0;
  float d = length(z);
  float polynomial = ((((-0.926054 * t + 3.15601) * t - 3.64122) * t +
    1.26803) * t + 0.268531) * t * t;
  float raw = d + 1.0 - 1.0 / (1.0 - polynomial * clamp(d, 0.0, 1.0));
  float alternate = 0.3458344340324402 +
    0.6541655659675598 * length(max(1.5286649465560913 * z - 0.528665, 0.0));
  float weight = clamp((z.y > z.x ? 1.0 : -1.0) * (t - 1.0) + 0.5, 0.0, 1.0);
  float corrected = mix(mix(raw, alternate, curvature.x), mix(raw, alternate, curvature.y), weight);
  float distance = interior + expandedRadius * (corrected - 1.0);

  vec2 positiveNormal = nativeGlassSafeNormal(max(circle, 0.0));
  if (positiveNormal.x + positiveNormal.y <= 0.0) {
    positiveNormal = circle.x > circle.y ? vec2(1.0, 0.0) : vec2(0.0, 1.0);
  }
  vec2 normal = positiveNormal * vec2(local.x < 0.0 ? -1.0 : 1.0, local.y < 0.0 ? -1.0 : 1.0);
  vec2 oval = nativeGlassSafeNormal(vec2(local.x, local.y * extent.x / max(extent.y, 0.000001)));
  normal = nativeGlassSafeNormal(mix(normal, oval, normalMix));
  return vec3(distance, normal * inverseAxis);
}

float radiusAt(vec2 p) {
  return p.y < uSize.y * 0.5
    ? (p.x < uSize.x * 0.5 ? uCornerRadii.x : uCornerRadii.y)
    : (p.x < uSize.x * 0.5 ? uCornerRadii.w : uCornerRadii.z);
}

vec3 glassField(vec2 p) {
  return nativeGlassRoundedField(p - uSize * 0.5, uSize * 0.5, vec2(radiusAt(p)), 0.0);
}

vec4 nativeAtlasRect(int level) {
  if (level == 0) return vec4(0.0, 0.0, uNativeAtlasBaseSize);
  if (level < 0 || float(level) > uNativeAtlasLastLevel) return vec4(0.0);
  float scale = exp2(-float(level));
  vec2 mipSize = max(floor((uNativeAtlasBaseSize + 0.5) * scale), vec2(1.0));
  vec2 remainder = floor((uNativeAtlasBaseSize + 0.5) * (scale * 2.0));
  vec2 origin = uNativeAtlasMipRow > 0.5
    ? vec2(uNativeAtlasBaseSize.x - remainder.x, uNativeAtlasBaseSize.y)
    : vec2(uNativeAtlasBaseSize.x, uNativeAtlasBaseSize.y - remainder.y);
  return vec4(origin, mipSize);
}

vec4 nativeAtlasBilinear(vec2 coordinate, int level) {
  vec4 rect = nativeAtlasRect(level);
  vec2 pixel = clamp(coordinate / uNativeAtlasBaseSize * rect.zw - 0.5, vec2(0.0), rect.zw - 1.0);
  return texture(uAtlasTex, (rect.xy + pixel + 0.5) / uAtlasSize);
}

vec4 nativeAtlasSample(vec2 coordinate, float lod) {
  float bounded = clamp(lod, 0.0, uNativeAtlasLastLevel);
  int lower = int(floor(bounded));
  float weight = fract(bounded);
  vec4 first = nativeAtlasBilinear(coordinate, lower);
  if (weight == 0.0) return first;
  vec4 second = nativeAtlasBilinear(coordinate, lower + 1);
  return mix(first, second, weight);
}

float nativeGlassLod(float radius) {
  float packedRadius = max(radius, 0.0) * 1.6;
  return max(log2(packedRadius < 2.0 ? 1.0 + packedRadius * 0.5 : packedRadius), 0.0);
}

float nativeGlassDisplacement(float signedDistance, float inverseHeight, float signedAmount) {
  float u = clamp(-signedDistance * inverseHeight, 0.0, 1.0);
  return signedAmount * (1.0 - clamp(sqrt(u * (2.0 - u)), 0.0, 1.0));
}

float nativeGlassRefractionWeight(float signedDistance, float threshold0, float threshold1, float opacity) {
  float width = threshold1 - threshold0;
  float progress = width != 0.0 ? clamp((signedDistance - threshold0) / width, 0.0, 1.0)
    : step(threshold1, signedDistance);
  return opacity * progress;
}

vec3 nativeAtlasFlush(vec3 color) {
  return vec3(
    abs(color.r) < 0.000001 ? 0.0 : color.r,
    abs(color.g) < 0.000001 ? 0.0 : color.g,
    abs(color.b) < 0.000001 ? 0.0 : color.b
  );
}

float nativeAtlasBlurOpacity(float distance) {
  float d = distance / max(uPointScale, 0.00001);
  return d < -1.0
    ? mix(uNativeAtlasBlurParameters.y, uNativeAtlasBlurParameters.z,
        clamp((d - uNativeAtlasBlurParameters.x) / max(-1.0 - uNativeAtlasBlurParameters.x, 0.00001), 0.0, 1.0))
    : (d < 0.0 ? mix(uNativeAtlasBlurParameters.z, 0.5, d + 1.0) : 1.0);
}

vec3 nativeAtlasRayAddress(vec2 coordinate, vec3 field, bool outer) {
  float inverseHeight = outer ? uNativeAtlasLensParameters.z : uNativeAtlasLensParameters.x;
  float amount = outer ? uNativeAtlasLensParameters.w : uNativeAtlasLensParameters.y;
  float displacement = nativeGlassDisplacement(field.x, inverseHeight, amount);
  float lod = nativeGlassLod(uNativeAtlasRadii.x * nativeAtlasBlurOpacity(field.x + displacement));
  return vec3(coordinate + field.yz * displacement, lod);
}

vec4 nativeAtlasFiltered(vec2 coordinate, vec3 field) {
  bool hasFill = uNativeAtlasRadii.y > 0.0 &&
    (uNativeAtlasFillWeights.x > 0.0 || uNativeAtlasFillWeights.y > 0.0 || uNativeAtlasFillWeights.z > 0.0);
  float outerOpacity = uNativeAtlasOuterOpacity > 0.0
    ? nativeGlassRefractionWeight(field.x, -uPointScale, 0.0, uNativeAtlasOuterOpacity) : 0.0;
  float fillLod = hasFill ? nativeGlassLod(uNativeAtlasRadii.y) : 0.0;

  vec3 innerAddr = nativeAtlasRayAddress(coordinate, field, false);
  vec4 inner = nativeAtlasSample(innerAddr.xy, innerAddr.z);
  vec3 color = nativeAtlasFlush(inner.rgb / max(inner.a, 0.000001));

  if (hasFill) {
    float offset = fillLod * 0.25;
    vec4 fillPair = (nativeAtlasSample(coordinate - offset, fillLod) +
      nativeAtlasSample(coordinate + offset, fillLod)) * 0.5;
    vec3 fill = nativeAtlasFlush(fillPair.rgb / max(fillPair.a, 0.000001));
    color = uNativeAtlasFillWeights.x * min(color, fill) + uNativeAtlasFillWeights.y * max(color, fill)
      + (1.0 - uNativeAtlasFillWeights.x - uNativeAtlasFillWeights.y) * color;
    color = mix(color, fill, uNativeAtlasFillWeights.z);
  }

  vec4 result = vec4(color, 1.0);
  if (outerOpacity > 0.0) {
    vec3 outerAddr = nativeAtlasRayAddress(coordinate, field, true);
    vec4 outer = nativeAtlasSample(outerAddr.xy, outerAddr.z);
    outer.rgb = nativeAtlasFlush(outer.rgb);
    result = mix(result, outer, outerOpacity);
  }
  return result;
}

float materialLum(vec3 color) {
  return dot(color, vec3(0.2126, 0.7152, 0.0722));
}

vec4 endpointNavigationMaterialFaceRaw(vec4 sampled) {
  if (uMaterialOpacity <= 0.0) return sampled;
  vec3 color = sampled.rgb;
  if (uFace.w > 0.5) {
    float luminance = materialLum(color);
    if (uLuminanceRollOff > 0.0) {
      float gain = clamp(1.0 - luminance * uLuminanceRollOff, 0.0, 1.0);
      color = mix(vec3(luminance * gain), color * gain, 1.0 + 0.3 * (1.0 - gain));
      luminance = materialLum(color);
    }
    color = (luminance * (uFace.z - uFace.y) + uFace.y) + (color - luminance) * uFace.x;
    color = mix(color, uFaceFill.rgb, uFaceFill.a);
  }
  return vec4(color, sampled.a);
}

vec4 nativeCompletionFaceForAppearance(vec4 sampled) {
  vec4 result = sampled;
  if (uMaterialOpacity > 0.0) {
    result = mix(result, endpointNavigationMaterialFaceRaw(result), uMaterialOpacity);
  }
  return result;
}

float nativeGaussianTail(float value) {
  float x = clamp(value, -2.0, 2.0);
  float q = x * x;
  return (((0.00295448 * q - 0.03445430) * q + 0.168213) * q - 0.560546) * x + 0.5;
}

float nativeHighlightStrip(float depth, float height, float curvature, float aa) {
  float u = clamp(depth / max(height, 0.000001), 0.0, 1.0);
  float profile = mix(u < 1.0 ? 1.0 : 0.0, 1.0 - u, curvature);
  return profile * clamp(depth / aa + 0.5, 0.0, 1.0)
    * clamp((height - depth) / aa + 0.5, 0.0, 1.0);
}

float nativeHighlightAngular(float alignment, float threshold) {
  return clamp((alignment - threshold) / max(1.0 - threshold, 0.000001), 0.0, 1.0);
}

float nativeHighlightBias(float coverage, float bias) {
  return coverage / max(1.0 + bias * (1.0 - coverage), 0.000001);
}

float nativeGlassShapeCoverage(vec3 field, float shapeAlpha) {
  float aa = max(abs(field.y) + abs(field.z), 0.0001);
  return clamp(0.5 - field.x / aa, 0.0, 1.0) * shapeAlpha;
}

float nativeGlassStrokeKeyFill(vec3 field, float density, float shapeAlpha, float threshold) {
  float aa = max(abs(field.y) + abs(field.z), 0.0001);
  float coverage = nativeGlassShapeCoverage(field, shapeAlpha);
  float height = 0.5333333333333333 * density;
  float strip = (1.0 - coverage) * clamp((height - field.x) / aa + 0.5, 0.0, 1.0) * shapeAlpha;
  float key = strip * nativeHighlightAngular(field.y, threshold);
  float fill = strip * nativeHighlightAngular(-field.y, threshold);
  return nativeHighlightBias(key, 0.5) + nativeHighlightBias(fill, 0.5);
}

float nativeGlassRingCoverage(float shiftedDistance, float coverage, float density, float clear) {
  float a = shiftedDistance / (5.0 * density) * 0.7071067811865476;
  float b = (shiftedDistance + 4.0 * density) / (5.0 * density) * 0.7071067811865476;
  return clamp(nativeGaussianTail(a) - nativeGaussianTail(b), 0.0, 1.0)
    * 0.06 * (1.0 - clear) * coverage;
}

float nativeCasdfHighlightCoverage(float signedDistance, vec2 gradient,
    float height, float angle, float curvature) {
  float depth = -signedDistance;
  if (depth < -5.0) return 0.0;
  vec2 normal = normalize(gradient);
  float aa = max(abs(normal.x) + abs(normal.y), 0.0001);
  float alignment = dot(normal, vec2(sin(angle), -cos(angle)));
  float direct = nativeHighlightStrip(depth, height, curvature, aa);
  float diffuse = nativeHighlightStrip(depth, height * 8.0, 1.0, aa);
  float spread = cos(1.3962634015954636);
  float diffuseSpread = cos(1.3962634015954636 * 0.65);
  float key = direct * nativeHighlightAngular(alignment, spread);
  float fill = direct * nativeHighlightAngular(-alignment, spread);
  float diffuseKey = diffuse * nativeHighlightAngular(alignment, diffuseSpread);
  float diffuseFill = diffuse * nativeHighlightAngular(-alignment, diffuseSpread);
  return key + fill + nativeHighlightBias(diffuseKey, 11.333333333333334)
    + nativeHighlightBias(diffuseFill, 11.333333333333334);
}

vec4 nativeGlassBackgroundCompletion(vec4 coveredFace, vec3 original, vec3 originalFace,
    float keyFill, float faceOpacity, float colorBias) {
  if (keyFill <= 0.000001) return coveredFace;
  float alpha = coveredFace.a;
  vec3 color = coveredFace.rgb;
  if (alpha < 1.0) {
    vec3 corrected = colorBias < 0.0 ? min(originalFace, original) : max(originalFace, original);
    vec3 completion = mix(original, corrected, faceOpacity * keyFill);
    color += (1.0 - alpha) * completion;
  }
  color *= 1.0 + colorBias * keyFill * (3.0 - 2.0 * color);
  float extendedAlpha = alpha + (1.0 - alpha) * keyFill;
  if (alpha < 1.0) color -= (1.0 - extendedAlpha) * original;
  return vec4(color, extendedAlpha);
}

vec4 nativeVibrantColorMatrix(vec4 mask, vec4 sampledBackdrop) {
  vec4 inputColor = vec4(sampledBackdrop.rgb / max(sampledBackdrop.a, 0.000001), sampledBackdrop.a);
  vec4 transformed = vec4(
    dot(uNativeVibrantRow0, inputColor),
    dot(uNativeVibrantRow1, inputColor),
    dot(uNativeVibrantRow2, inputColor),
    dot(uNativeVibrantRow3, inputColor)
  ) + uNativeVibrantBias;
  float matrixAlpha = clamp(transformed.a, 0.0, 1.0);
  vec4 result = vec4(transformed.rgb * matrixAlpha, matrixAlpha) * mask.a;
  if (uNativeVibrantClamp.x > 0.0) {
    vec3 straight = result.rgb / max(result.a, 0.000001);
    if (uNativeVibrantClamp.y > 0.0) {
      float maximum = max(max(straight.r, straight.g), straight.b);
      if (maximum > uNativeVibrantClamp.x) straight *= uNativeVibrantClamp.x / maximum;
    } else {
      straight = clamp(straight, vec3(-0.75), vec3(uNativeVibrantClamp.x));
    }
    result.rgb = straight * result.a;
  }
  return result;
}

vec4 nativeCompletionAppearance(vec4 filtered, vec3 original,
    float coverage, float key, float ring, float highlightMask) {
  vec4 faceResult = nativeCompletionFaceForAppearance(filtered);
  vec4 covered = faceResult * coverage;
  covered.rgb *= 1.0 - ring;
  covered.a = covered.a * (1.0 - ring) + ring;
  vec3 originalFace = vec3(0.0);
  if (key > 0.000001 && covered.a < 1.0) {
    originalFace = nativeCompletionFaceForAppearance(vec4(original, 1.0)).rgb;
  }
  vec4 completed = nativeGlassBackgroundCompletion(covered, original, originalFace, key, 1.0, -0.3);
  if (highlightMask > 0.0) {
    vec4 actual = vec4(completed.rgb + (1.0 - completed.a) * original, 1.0);
    vec4 light = nativeVibrantColorMatrix(vec4(0.0, 0.0, 0.0, highlightMask), actual);
    completed = light + completed * (1.0 - light.a);
  }
  return completed;
}

void main() {
  vec2 pos = vec2(gl_FragCoord.x, uViewportSize.y - gl_FragCoord.y);
  vec2 p = pos - uNativeOutputOrigin;
  vec3 rawShapeField = glassField(p * uNativeOutputScale);
  vec3 field = vec3(rawShapeField.x / uNativeOutputScale, rawShapeField.yz);
  float coverage = nativeGlassShapeCoverage(field, 1.0);
  if (coverage <= 0.0) discard;

  float ring = 0.0;
  if (field.x >= -36.0 * uNativeOutputDensity && uNativeEdgeAlpha > 0.0) {
    vec3 shifted = glassField((p - vec2(0.0, 8.0 * uNativeOutputDensity)) * uNativeOutputScale);
    ring = nativeGlassRingCoverage(shifted.x / uNativeOutputScale, 1.0,
      uNativeOutputDensity, uNativeClearFraction) * uNativeEdgeAlpha;
  }

  float key = field.x >= -0.5333333333333333 * uNativeOutputDensity - 1.0 && uNativeEdgeAlpha > 0.0
    ? nativeGlassStrokeKeyFill(vec3(-field.x, field.yz), uNativeOutputDensity, 1.0, uNativeKeyThreshold) * uNativeEdgeAlpha
    : 0.0;

  vec2 samplePoint = uNativeTextureOrigin + p * uNativeOutputScale;
  vec4 filtered = nativeAtlasFiltered(samplePoint, rawShapeField);
  float highlightMask = uNativeTopHighlight.x > 0.0 && -field.x < 8.0 * uNativeOutputDensity + 1.0
    ? nativeCasdfHighlightCoverage(field.x, field.yz, uNativeOutputDensity,
        uNativeTopHighlight.y, 0.75) * uNativeTopHighlight.x : 0.0;

  vec2 backdropCoord = clamp(pos * uCoordScale + uScrollOffset, vec2(0.5), uBackdropSize - vec2(0.5));
  vec4 originalRaw = texture(uBackdropTex, backdropCoord / uBackdropSize);
  vec3 original = nativeAtlasFlush(originalRaw.rgb / max(originalRaw.a, 0.000001));

  vec4 completed = nativeCompletionAppearance(filtered, original, 1.0, key, ring, highlightMask);
  completed *= coverage;
  // Composite against the exact SDR backdrop in-shader so signed relative colors remain unclamped.
  vec3 resolved = completed.rgb + (1.0 - completed.a) * original;
  fragColor = vec4(clamp(resolved, 0.0, 1.0), 1.0);
}
`;

  function compileShader(gl, type, source) {
    const shader = gl.createShader(type);
    if (!shader) return null;
    gl.shaderSource(shader, source);
    gl.compileShader(shader);
    if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) {
      console.warn("WebGL glass shader compile failed:", gl.getShaderInfoLog(shader));
      gl.deleteShader(shader);
      return null;
    }
    return shader;
  }

  function createProgram(gl, vertSource, fragSource, uniformNames) {
    const vert = compileShader(gl, gl.VERTEX_SHADER, vertSource);
    const frag = compileShader(gl, gl.FRAGMENT_SHADER, fragSource);
    if (!vert || !frag) {
      if (vert) gl.deleteShader(vert);
      if (frag) gl.deleteShader(frag);
      return null;
    }
    const program = gl.createProgram();
    if (!program) return null;
    gl.attachShader(program, vert);
    gl.attachShader(program, frag);
    gl.bindAttribLocation(program, 0, "aPosition");
    gl.linkProgram(program);
    gl.deleteShader(vert);
    gl.deleteShader(frag);
    if (!gl.getProgramParameter(program, gl.LINK_STATUS)) {
      console.warn("WebGL glass program link failed:", gl.getProgramInfoLog(program));
      gl.deleteProgram(program);
      return null;
    }
    const uniforms = {};
    for (const name of uniformNames) {
      uniforms[name] = gl.getUniformLocation(program, name);
    }
    return { program, uniforms };
  }

  function createTexture(gl, width, height) {
    const texture = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, texture);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, width, height, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
    return texture;
  }

  function parseObjectPosition(value) {
    const parts = value.trim().split(/\s+/);
    const toFraction = (token, fallback) => {
      if (!token) return fallback;
      if (token.endsWith("%")) return parseFloat(token) / 100;
      if (token === "left" || token === "top") return 0;
      if (token === "center") return 0.5;
      if (token === "right" || token === "bottom") return 1;
      return fallback;
    };
    return [toFraction(parts[0], 0.5), toFraction(parts[1], 0.5)];
  }

  function roundedRectPath(ctx, x, y, w, h, radii) {
    const [tl, tr, br, bl] = radii;
    ctx.beginPath();
    if (typeof ctx.roundRect === "function") {
      ctx.roundRect(x, y, w, h, [tl, tr, br, bl]);
      return;
    }
    ctx.moveTo(x + tl, y);
    ctx.lineTo(x + w - tr, y);
    ctx.quadraticCurveTo(x + w, y, x + w, y + tr);
    ctx.lineTo(x + w, y + h - br);
    ctx.quadraticCurveTo(x + w, y + h, x + w - br, y + h);
    ctx.lineTo(x + bl, y + h);
    ctx.quadraticCurveTo(x, y + h, x, y + h - bl);
    ctx.lineTo(x, y + tl);
    ctx.quadraticCurveTo(x, y, x + tl, y);
    ctx.closePath();
  }

  function drawCoverImage(ctx, img, x, y, w, h, posX, posY) {
    const sw = img.naturalWidth;
    const sh = img.naturalHeight;
    if (!sw || !sh || !w || !h) return;
    const scale = Math.max(w / sw, h / sh);
    const drawW = sw * scale;
    const drawH = sh * scale;
    const dx = x + (w - drawW) * posX;
    const dy = y + (h - drawH) * posY;
    ctx.drawImage(img, dx, dy, drawW, drawH);
  }

  function measureTextRuns(scroller, scrollerRect) {
    const runs = [];
    const range = document.createRange();
    const walker = document.createTreeWalker(scroller, NodeFilter.SHOW_TEXT);
    const scrollX = scroller.scrollLeft;
    const scrollY = scroller.scrollTop;

    for (let node = walker.nextNode(); node; node = walker.nextNode()) {
      const text = node.nodeValue;
      if (!text || !text.trim()) continue;
      const parent = node.parentElement;
      if (!parent) continue;
      const cs = getComputedStyle(parent);
      const fontSize = parseFloat(cs.fontSize) || 17;
      const lineTolerance = Math.max(fontSize * 0.45, 4);

      let lineStart = 0;
      let lineRect = null;
      const flushLine = endIndex => {
        if (!lineRect || endIndex <= lineStart) return;
        const slice = text.slice(lineStart, endIndex);
        if (!slice.trim()) return;
        runs.push({
          text: slice.replace(/\s+/g, " "),
          x: lineRect.left - scrollerRect.left + scrollX,
          top: lineRect.top - scrollerRect.top + scrollY,
          height: lineRect.height,
          font: `${cs.fontStyle} ${cs.fontWeight} ${cs.fontSize} ${cs.fontFamily}`,
          letterSpacing: cs.letterSpacing,
          color: cs.color,
        });
      };

      for (let i = 0; i < text.length; i++) {
        range.setStart(node, i);
        range.setEnd(node, i + 1);
        const rects = range.getClientRects();
        if (!rects.length) continue;
        const charRect = rects[0];
        if (!lineRect) {
          lineRect = {
            left: charRect.left,
            top: charRect.top,
            height: charRect.height,
          };
          lineStart = i;
        } else if (Math.abs(charRect.top - lineRect.top) > lineTolerance) {
          flushLine(i);
          lineRect = {
            left: charRect.left,
            top: charRect.top,
            height: charRect.height,
          };
          lineStart = i;
        }
      }
      flushLine(text.length);
    }
    return runs;
  }

  function makeDemoMaterialUniforms({ width, height, cornerRadius, density, clarity, dark }) {
    const sizeX = width * CAPTURE_SCALE;
    const sizeY = height * CAPTURE_SCALE;
    const largestRadius = Math.min(sizeX, sizeY) * 0.5;
    const r = Math.min(Math.max(cornerRadius * CAPTURE_SCALE, 0.0), largestRadius);
    const pointScale = density * CAPTURE_SCALE;
    const tintAdjustment = (clarity - 50) / 50;

    const fillWeights = [dark ? 0.9 : 0.0, dark ? 0.0 : 0.9, 0.5];
    const face = [dark ? 1.3 : 1.2, dark ? 0.125 : 0.4, dark ? 1.125 : 1.03, 1.0];
    let faceFill = [1.0, 1.0, 1.0, dark ? 0.0 : 0.2];
    const luminanceRollOff = dark ? 0.4 : 0.0;

    if (tintAdjustment < 0.0) {
      const clear = Math.min(-tintAdjustment, 1.0);
      const lower = 1.0 - clear;
      const minMaxScale = 0.75 + 0.25 * lower;
      fillWeights[0] *= minMaxScale;
      fillWeights[1] *= minMaxScale;
      fillWeights[2] *= lower;
      faceFill[3] *= lower;
    } else if (tintAdjustment > 0.0) {
      const tinted = Math.min(tintAdjustment, 1.0);
      fillWeights[2] = 0.5 + 0.5 * tinted;
      faceFill = dark
        ? [0.125, 0.125, 0.125, 0.5 * tinted]
        : [1.0, 1.0, 1.0, 0.2 + 0.3 * tinted];
    }

    const angle = dark ? DARK_ANGLE : REGULAR_ANGLE_SDR;
    return {
      size: [sizeX, sizeY],
      cornerRadii: [r, r, r, r],
      pointScale,
      nativeAtlasRadii: [5.0 * pointScale, 8.0 * pointScale],
      nativeAtlasBlurParameters: [-EXTENT_DP * 0.5, 0.0, 0.0],
      nativeAtlasLensParameters: [
        1.0 / (INNER_HEIGHT_DP * pointScale),
        -INNER_AMOUNT_DP * pointScale,
        1.0 / (OUTER_HEIGHT_DP * pointScale),
        OUTER_AMOUNT_DP * pointScale,
      ],
      nativeAtlasFillWeights: fillWeights,
      nativeAtlasOuterOpacity: 0.6,
      materialOpacity: 1.0,
      face,
      faceFill,
      luminanceRollOff,
      nativeKeyThreshold: Math.cos(angle),
    };
  }

  function createWebGLGlassPreview({ preview, scroller, controls, darkQuery }) {
    const canvas = document.createElement("canvas");
    canvas.className = "glass-preview-canvas";
    canvas.setAttribute("aria-hidden", "true");
    preview.insertBefore(canvas, controls);

    const gl = canvas.getContext("webgl2", {
      alpha: false,
      antialias: false,
      depth: false,
      stencil: false,
      preserveDrawingBuffer: false,
      powerPreference: "high-performance",
    });
    if (!gl) {
      canvas.remove();
      return null;
    }

    const backdropProgram = createProgram(gl, VERT_SOURCE, BACKDROP_FRAG_SOURCE, [
      "uBackdropTex", "uViewportSize", "uBackdropSize", "uScrollOffset", "uFlipY", "uCoordScale",
    ]);
    const downsampleProgram = createProgram(gl, VERT_SOURCE, DOWNSAMPLE_FRAG_SOURCE, [
      "uContent", "uBaseSize", "uLevelSize", "uOutputSize", "uKernelWeights", "uKernelOffsets",
    ]);
    const glassProgram = createProgram(gl, VERT_SOURCE, GLASS_FRAG_SOURCE, [
      "uAtlasTex", "uBackdropTex", "uViewportSize", "uBackdropSize", "uScrollOffset", "uCoordScale",
      "uAtlasSize", "uSize", "uCornerRadii", "uNativeAtlasBaseSize", "uNativeAtlasLastLevel",
      "uNativeAtlasMipRow", "uPointScale", "uNativeAtlasRadii", "uNativeAtlasBlurParameters",
      "uNativeAtlasLensParameters", "uNativeAtlasFillWeights", "uNativeAtlasOuterOpacity",
      "uMaterialOpacity", "uFace", "uFaceFill", "uLuminanceRollOff", "uNativeVibrantRow0",
      "uNativeVibrantRow1", "uNativeVibrantRow2", "uNativeVibrantRow3", "uNativeVibrantBias",
      "uNativeVibrantClamp", "uNativeOutputOrigin", "uNativeOutputScaleSize", "uNativeOutputScale",
      "uNativeOutputDensity", "uNativeTextureOrigin", "uNativeClearFraction", "uNativeEdgeAlpha",
      "uNativeKeyThreshold", "uNativeTopHighlight",
    ]);
    if (!backdropProgram || !downsampleProgram || !glassProgram) {
      canvas.remove();
      return null;
    }

    const quadBuffer = gl.createBuffer();
    const vao = gl.createVertexArray();
    gl.bindVertexArray(vao);
    gl.bindBuffer(gl.ARRAY_BUFFER, quadBuffer);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([
      -1, -1, 1, -1, -1, 1,
      -1, 1, 1, -1, 1, 1,
    ]), gl.STATIC_DRAW);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
    gl.bindVertexArray(null);

    const maxTexSize = gl.getParameter(gl.MAX_TEXTURE_SIZE) || 4096;
    const backdropCanvas = document.createElement("canvas");
    const backdropCtx = backdropCanvas.getContext("2d", { alpha: false });
    if (!backdropCtx) {
      canvas.remove();
      return null;
    }

    const imgs = [...scroller.querySelectorAll("img")];
    const controlEls = [...controls.querySelectorAll(".glass-preview-control")];
    let backdropTex = null;
    let backdropTexW = 0;
    let backdropTexH = 0;
    let backdropScale = 1;

    let atlasTex = null;
    let atlasW = 0;
    let atlasH = 0;
    const stageTex = [null, null];
    const stageFbo = [null, null];
    const stageSize = [[0, 0], [0, 0]];

    let clarity = 50;
    let backdropDirty = true;
    let framePending = false;
    let contextLost = false;
    let layout = null;

    function ensureStage(slot, width, height) {
      if (stageTex[slot] && stageSize[slot][0] === width && stageSize[slot][1] === height) {
        return;
      }
      if (stageTex[slot]) gl.deleteTexture(stageTex[slot]);
      if (stageFbo[slot]) gl.deleteFramebuffer(stageFbo[slot]);
      stageTex[slot] = createTexture(gl, width, height);
      const fbo = gl.createFramebuffer();
      gl.bindFramebuffer(gl.FRAMEBUFFER, fbo);
      gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, stageTex[slot], 0);
      stageFbo[slot] = fbo;
      stageSize[slot] = [width, height];
    }

    function ensureAtlas(width, height) {
      if (atlasTex && atlasW === width && atlasH === height) return;
      if (atlasTex) gl.deleteTexture(atlasTex);
      atlasTex = createTexture(gl, width, height);
      atlasW = width;
      atlasH = height;
    }

    function measureLayout() {
      const previewRect = preview.getBoundingClientRect();
      const scrollerRect = scroller.getBoundingClientRect();
      if (previewRect.width <= 0 || previewRect.height <= 0) return null;

      const controlRects = controlEls.map(el => {
        const r = el.getBoundingClientRect();
        const radius = parseFloat(getComputedStyle(el).borderTopLeftRadius) || r.height * 0.5;
        return {
          left: r.left - previewRect.left,
          top: r.top - previewRect.top,
          width: r.width,
          height: r.height,
          radius: Math.min(radius, Math.min(r.width, r.height) * 0.5),
        };
      }).filter(r => r.width > 0 && r.height > 0);

      if (!controlRects.length) return null;
      const unionLeft = Math.min(...controlRects.map(r => r.left));
      const unionTop = Math.min(...controlRects.map(r => r.top));
      const unionRight = Math.max(...controlRects.map(r => r.left + r.width));
      const unionBottom = Math.max(...controlRects.map(r => r.top + r.height));

      return {
        width: previewRect.width,
        height: previewRect.height,
        scrollHeight: Math.max(scroller.scrollHeight, previewRect.height),
        scrollWidth: Math.max(scrollerRect.width, previewRect.width),
        dpr: Math.min(Math.max(window.devicePixelRatio || 1, 1), 4),
        controlRects,
        union: {
          left: unionLeft,
          top: unionTop,
          width: unionRight - unionLeft,
          height: unionBottom - unionTop,
        },
      };
    }

    function rebuildBackdrop(info) {
      const scrollerRect = scroller.getBoundingClientRect();
      const scale = Math.min(info.dpr, (maxTexSize - 4) / Math.max(info.scrollHeight, 1),
        (maxTexSize - 4) / Math.max(info.scrollWidth, 1));
      const texW = Math.max(1, Math.round(info.scrollWidth * scale));
      const texH = Math.max(1, Math.round(info.scrollHeight * scale));
      backdropCanvas.width = texW;
      backdropCanvas.height = texH;
      backdropScale = scale;

      backdropCtx.setTransform(scale, 0, 0, scale, 0, 0);
      const surfaceColor = getComputedStyle(preview).backgroundColor || "#ffffff";
      backdropCtx.fillStyle = surfaceColor;
      backdropCtx.fillRect(0, 0, info.scrollWidth, info.scrollHeight);

      const scrollX = scroller.scrollLeft;
      const scrollY = scroller.scrollTop;
      for (const img of imgs) {
        const r = img.getBoundingClientRect();
        if (r.width <= 0 || r.height <= 0) continue;
        const cs = getComputedStyle(img);
        const x = r.left - scrollerRect.left + scrollX;
        const y = r.top - scrollerRect.top + scrollY;
        const rad = parseFloat(cs.borderTopLeftRadius) || 0;
        const [posX, posY] = parseObjectPosition(cs.objectPosition || "50% 50%");

        backdropCtx.save();
        if (rad > 0) {
          roundedRectPath(backdropCtx, x, y, r.width, r.height, [rad, rad, rad, rad]);
          backdropCtx.clip();
        } else {
          backdropCtx.beginPath();
          backdropCtx.rect(x, y, r.width, r.height);
          backdropCtx.clip();
        }
        backdropCtx.fillStyle = cs.backgroundColor || surfaceColor;
        backdropCtx.fillRect(x, y, r.width, r.height);
        if (img.complete && img.naturalWidth > 0) {
          drawCoverImage(backdropCtx, img, x, y, r.width, r.height, posX, posY);
        }
        backdropCtx.restore();
      }

      const runs = measureTextRuns(scroller, scrollerRect);
      for (const run of runs) {
        backdropCtx.font = run.font;
        backdropCtx.fillStyle = run.color;
        if ("letterSpacing" in backdropCtx) {
          backdropCtx.letterSpacing = run.letterSpacing === "normal" ? "0px" : run.letterSpacing;
        }
        const metrics = backdropCtx.measureText(run.text);
        if (Number.isFinite(metrics.fontBoundingBoxAscent)) {
          backdropCtx.textBaseline = "alphabetic";
          backdropCtx.textAlign = "left";
          backdropCtx.fillText(run.text, run.x, run.top + metrics.fontBoundingBoxAscent);
        } else {
          backdropCtx.textBaseline = "middle";
          backdropCtx.textAlign = "left";
          backdropCtx.fillText(run.text, run.x, run.top + run.height * 0.5);
        }
      }

      if (!backdropTex) backdropTex = createTexture(gl, texW, texH);
      gl.bindTexture(gl.TEXTURE_2D, backdropTex);
      gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, false);
      if (texW !== backdropTexW || texH !== backdropTexH) {
        gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, gl.RGBA, gl.UNSIGNED_BYTE, backdropCanvas);
        backdropTexW = texW;
        backdropTexH = texH;
      } else {
        gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, gl.RGBA, gl.UNSIGNED_BYTE, backdropCanvas);
      }
      backdropDirty = false;
    }

    function render() {
      framePending = false;
      if (contextLost || preview.closest("[hidden]")) return;

      const measured = measureLayout();
      if (!measured) return;
      if (
        backdropDirty ||
        !layout ||
        Math.abs(measured.width - layout.width) > 0.25 ||
        Math.abs(measured.height - layout.height) > 0.25 ||
        Math.abs(measured.dpr - layout.dpr) > 0.01
      ) {
        layout = measured;
        rebuildBackdrop(layout);
      } else {
        layout = measured;
      }

      if (!backdropTex || backdropTexW <= 0 || backdropTexH <= 0) return;

      const dpr = layout.dpr;
      const vpW = Math.max(1, Math.round(layout.width * dpr));
      const vpH = Math.max(1, Math.round(layout.height * dpr));
      if (canvas.width !== vpW || canvas.height !== vpH) {
        canvas.width = vpW;
        canvas.height = vpH;
      }

      const scrollX = scroller.scrollLeft * backdropScale;
      const scrollY = scroller.scrollTop * backdropScale;
      const coordScaleViewport = backdropScale / dpr;
      const coordScaleCapture = backdropScale / (dpr * CAPTURE_SCALE);

      // Build shared 13-tap packed mip atlas matching demo_renderer.cpp around the controls strip.
      const pointScale = dpr * CAPTURE_SCALE;
      const packed = 8.0 * pointScale * 1.6;
      const requestedLod = Math.max(Math.ceil(Math.log2(packed < 2.0 ? 1.0 + packed * 0.5 : packed)), 1);
      const support = 4.5 * (Math.pow(2.0, requestedLod) - 1.0);
      const padding = support + OUTER_AMOUNT_DP * pointScale;

      const union = layout.union;
      const baseW = Math.max(1, Math.ceil(union.width * dpr * CAPTURE_SCALE + padding * 2.0));
      const baseH = Math.max(1, Math.ceil(union.height * dpr * CAPTURE_SCALE + padding * 2.0));
      const row = baseW >= baseH;
      const packedW = baseW + (row ? 0 : Math.max(Math.floor(baseW / 2), 1));
      const packedH = baseH + (row ? Math.max(Math.floor(baseH / 2), 1) : 0);
      ensureAtlas(packedW, packedH);

      gl.bindVertexArray(vao);
      gl.disable(gl.SCISSOR_TEST);
      gl.disable(gl.BLEND);

      // Mip level 0 capture centered on union box at captureScale.
      ensureStage(0, baseW, baseH);
      gl.bindFramebuffer(gl.FRAMEBUFFER, stageFbo[0]);
      gl.viewport(0, 0, baseW, baseH);
      gl.useProgram(backdropProgram.program);
      gl.activeTexture(gl.TEXTURE0);
      gl.bindTexture(gl.TEXTURE_2D, backdropTex);
      gl.uniform1i(backdropProgram.uniforms.uBackdropTex, 0);
      gl.uniform2f(backdropProgram.uniforms.uViewportSize, baseW, baseH);
      gl.uniform2f(backdropProgram.uniforms.uBackdropSize, backdropTexW, backdropTexH);
      gl.uniform1f(backdropProgram.uniforms.uFlipY, 0.0);
      gl.uniform1f(backdropProgram.uniforms.uCoordScale, coordScaleCapture);
      const unionOriginCssX = union.left - padding / (dpr * CAPTURE_SCALE);
      const unionOriginCssY = union.top - padding / (dpr * CAPTURE_SCALE);
      gl.uniform2f(
        backdropProgram.uniforms.uScrollOffset,
        (unionOriginCssX + scroller.scrollLeft) * backdropScale,
        (unionOriginCssY + scroller.scrollTop) * backdropScale
      );
      gl.drawArrays(gl.TRIANGLES, 0, 6);

      // Copy mip 0 into atlas (0, 0).
      gl.bindFramebuffer(gl.READ_FRAMEBUFFER, stageFbo[0]);
      gl.bindTexture(gl.TEXTURE_2D, atlasTex);
      gl.copyTexSubImage2D(gl.TEXTURE_2D, 0, 0, 0, 0, 0, baseW, baseH);

      let prevSlot = 0;
      let prevW = baseW;
      let prevH = baseH;
      let lastLevel = 0;
      gl.useProgram(downsampleProgram.program);
      gl.uniform4fv(downsampleProgram.uniforms.uKernelWeights, COMPUTE_13_TAP_WEIGHTS);
      gl.uniform2fv(downsampleProgram.uniforms.uKernelOffsets, COMPUTE_13_TAP_OFFSETS);

      for (let index = 1; index <= requestedLod && (prevW > 1 || prevH > 1); index++) {
        const outW = Math.max(Math.floor(prevW / 2), 1);
        const outH = Math.max(Math.floor(prevH / 2), 1);
        const left = row ? baseW - (baseW >> (index - 1)) : baseW;
        const top = row ? baseH : baseH - (baseH >> (index - 1));
        const nextSlot = 1 - prevSlot;
        ensureStage(nextSlot, outW, outH);

        gl.bindFramebuffer(gl.FRAMEBUFFER, stageFbo[nextSlot]);
        gl.viewport(0, 0, outW, outH);
        gl.activeTexture(gl.TEXTURE0);
        gl.bindTexture(gl.TEXTURE_2D, stageTex[prevSlot]);
        gl.uniform1i(downsampleProgram.uniforms.uContent, 0);
        gl.uniform2f(downsampleProgram.uniforms.uBaseSize, prevW, prevH);
        gl.uniform2f(downsampleProgram.uniforms.uLevelSize, prevW, prevH);
        gl.uniform2f(downsampleProgram.uniforms.uOutputSize, outW, outH);
        gl.drawArrays(gl.TRIANGLES, 0, 6);

        gl.bindFramebuffer(gl.READ_FRAMEBUFFER, stageFbo[nextSlot]);
        gl.bindTexture(gl.TEXTURE_2D, atlasTex);
        gl.copyTexSubImage2D(gl.TEXTURE_2D, 0, left, top, 0, 0, outW, outH);

        prevSlot = nextSlot;
        prevW = outW;
        prevH = outH;
        lastLevel = index;
      }

      // Draw crisp scrolled backdrop + 1:1 glass controls onto default framebuffer.
      gl.bindFramebuffer(gl.FRAMEBUFFER, null);
      gl.viewport(0, 0, vpW, vpH);
      gl.useProgram(backdropProgram.program);
      gl.activeTexture(gl.TEXTURE0);
      gl.bindTexture(gl.TEXTURE_2D, backdropTex);
      gl.uniform1i(backdropProgram.uniforms.uBackdropTex, 0);
      gl.uniform2f(backdropProgram.uniforms.uViewportSize, vpW, vpH);
      gl.uniform2f(backdropProgram.uniforms.uBackdropSize, backdropTexW, backdropTexH);
      gl.uniform1f(backdropProgram.uniforms.uFlipY, 1.0);
      gl.uniform1f(backdropProgram.uniforms.uCoordScale, coordScaleViewport);
      gl.uniform2f(backdropProgram.uniforms.uScrollOffset, scrollX, scrollY);
      gl.drawArrays(gl.TRIANGLES, 0, 6);

      // Draw each glass pill with exact scissor bounds and shared mip atlas.
      const dark = darkQuery.matches;
      gl.useProgram(glassProgram.program);
      gl.activeTexture(gl.TEXTURE0);
      gl.bindTexture(gl.TEXTURE_2D, atlasTex);
      gl.uniform1i(glassProgram.uniforms.uAtlasTex, 0);
      gl.activeTexture(gl.TEXTURE1);
      gl.bindTexture(gl.TEXTURE_2D, backdropTex);
      gl.uniform1i(glassProgram.uniforms.uBackdropTex, 1);

      const u = glassProgram.uniforms;
      gl.uniform2f(u.uViewportSize, vpW, vpH);
      gl.uniform2f(u.uBackdropSize, backdropTexW, backdropTexH);
      gl.uniform2f(u.uScrollOffset, scrollX, scrollY);
      gl.uniform1f(u.uCoordScale, coordScaleViewport);
      gl.uniform2f(u.uAtlasSize, packedW, packedH);
      gl.uniform2f(u.uNativeAtlasBaseSize, baseW, baseH);
      gl.uniform1f(u.uNativeAtlasLastLevel, lastLevel);
      gl.uniform1f(u.uNativeAtlasMipRow, row ? 1.0 : 0.0);
      gl.uniform4f(u.uNativeVibrantRow0, 1.1201999187, -0.1894000024, -0.0189999994, 0.0);
      gl.uniform4f(u.uNativeVibrantRow1, -0.0562999994, 0.9870999455, -0.0190999992, 0.0);
      gl.uniform4f(u.uNativeVibrantRow2, -0.0562999994, -0.1893000007, 1.1574000120, 0.0);
      gl.uniform4f(u.uNativeVibrantRow3, 0.0, 0.0, 0.0, 1.0);
      gl.uniform4f(u.uNativeVibrantBias, 0.1471000016, 0.1471000016, 0.1471000016, 0.0);
      gl.uniform2f(u.uNativeVibrantClamp, 1.2, 0.0);

      gl.enable(gl.SCISSOR_TEST);
      for (const rect of layout.controlRects) {
        const outW = rect.width * dpr;
        const outH = rect.height * dpr;
        const outOriginX = rect.left * dpr;
        const outOriginY = rect.top * dpr;
        const texOriginX = padding + (rect.left - union.left) * dpr * CAPTURE_SCALE;
        const texOriginY = padding + (rect.top - union.top) * dpr * CAPTURE_SCALE;
        const uniforms = makeDemoMaterialUniforms({
          width: outW,
          height: outH,
          cornerRadius: rect.radius * dpr,
          density: dpr,
          clarity,
          dark,
        });

        gl.uniform2fv(u.uSize, uniforms.size);
        gl.uniform4fv(u.uCornerRadii, uniforms.cornerRadii);
        gl.uniform1f(u.uPointScale, uniforms.pointScale);
        gl.uniform2fv(u.uNativeAtlasRadii, uniforms.nativeAtlasRadii);
        gl.uniform3fv(u.uNativeAtlasBlurParameters, uniforms.nativeAtlasBlurParameters);
        gl.uniform4fv(u.uNativeAtlasLensParameters, uniforms.nativeAtlasLensParameters);
        gl.uniform3fv(u.uNativeAtlasFillWeights, uniforms.nativeAtlasFillWeights);
        gl.uniform1f(u.uNativeAtlasOuterOpacity, uniforms.nativeAtlasOuterOpacity);
        gl.uniform1f(u.uMaterialOpacity, uniforms.materialOpacity);
        gl.uniform4fv(u.uFace, uniforms.face);
        gl.uniform4fv(u.uFaceFill, uniforms.faceFill);
        gl.uniform1f(u.uLuminanceRollOff, uniforms.luminanceRollOff);
        gl.uniform2f(u.uNativeOutputOrigin, outOriginX, outOriginY);
        gl.uniform2f(u.uNativeOutputScaleSize, outW, outH);
        gl.uniform1f(u.uNativeOutputScale, CAPTURE_SCALE);
        gl.uniform1f(u.uNativeOutputDensity, dpr);
        gl.uniform2f(u.uNativeTextureOrigin, texOriginX, texOriginY);
        gl.uniform1f(u.uNativeClearFraction, 0.0);
        gl.uniform1f(u.uNativeEdgeAlpha, 1.0);
        gl.uniform1f(u.uNativeKeyThreshold, uniforms.nativeKeyThreshold);
        gl.uniform2f(u.uNativeTopHighlight, 1.0, 0.0);

        const padPx = Math.ceil(2 * dpr);
        const sx = Math.max(0, Math.floor(outOriginX) - padPx);
        const sy = Math.max(0, Math.floor(vpH - (outOriginY + outH)) - padPx);
        const sw = Math.min(vpW - sx, Math.ceil(outW) + padPx * 2);
        const sh = Math.min(vpH - sy, Math.ceil(outH) + padPx * 2);
        if (sw > 0 && sh > 0) {
          gl.scissor(sx, sy, sw, sh);
          gl.drawArrays(gl.TRIANGLES, 0, 6);
        }
      }
      gl.disable(gl.SCISSOR_TEST);
    }

    function requestRender(dirtyBackdrop = false) {
      if (dirtyBackdrop) backdropDirty = true;
      if (framePending || contextLost) return;
      framePending = true;
      requestAnimationFrame(render);
    }

    // Ensure lazy article images load/decode for offscreen backdrop capture.
    for (const img of imgs) {
      if (img.loading === "lazy") img.loading = "eager";
      if (img.complete) {
        img.decode?.().then(() => requestRender(true)).catch(() => {});
      } else {
        img.addEventListener("load", () => {
          img.decode?.().finally(() => requestRender(true));
        }, { once: true });
      }
    }

    scroller.addEventListener("scroll", () => requestRender(false), { passive: true });
    darkQuery.addEventListener("change", () => requestRender(true));
    if (typeof ResizeObserver === "function") {
      new ResizeObserver(() => requestRender(true)).observe(preview);
    } else {
      window.addEventListener("resize", () => requestRender(true));
    }

    canvas.addEventListener("webglcontextlost", event => {
      event.preventDefault();
      contextLost = true;
      delete preview.dataset.renderer;
    });
    canvas.addEventListener("webglcontextrestored", () => {
      contextLost = false;
      preview.dataset.renderer = "webgl2";
      requestRender(true);
    });

    preview.dataset.renderer = "webgl2";
    return {
      setClarity(value) {
        clarity = value;
        requestRender(false);
      },
      refresh() {
        requestRender(true);
      },
    };
  }

  window.createWebGLGlassPreview = createWebGLGlassPreview;
})();
