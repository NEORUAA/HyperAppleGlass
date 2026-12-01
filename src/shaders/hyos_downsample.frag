#version 450
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require
// SPDX-License-Identifier: Apache-2.0

layout(set = 0, binding = 64) uniform sampler2D sourceTexture;
layout(location = 0) out vec4 color;

f16vec4 tap(vec2 center, vec2 maxPixel, vec2 sourceSize) {
    vec2 pixel = clamp(center, vec2(0.5), maxPixel);
    return f16vec4(textureLod(sourceTexture, pixel / sourceSize, 0.0));
}

void main() {
    vec2 sourceSize = vec2(textureSize(sourceTexture, 0));
    vec2 maxPixel = sourceSize - 0.5;
    vec2 outputSize = max(floor(sourceSize * 0.5), vec2(1.0));
    vec2 stepSize = sourceSize / outputSize;
    vec2 center = (floor(gl_FragCoord.xy) + 0.5) * stepSize;
    vec2 outer = 2.0 * stepSize;

    f16vec4 innerAxis = tap(center + vec2(0.0, -stepSize.y), maxPixel, sourceSize)
        + tap(center + vec2(-stepSize.x, 0.0), maxPixel, sourceSize);
    innerAxis = innerAxis + tap(center + vec2(0.0, stepSize.y), maxPixel, sourceSize);
    innerAxis = innerAxis + tap(center + vec2(stepSize.x, 0.0), maxPixel, sourceSize);
    f16vec4 sampleValue = innerAxis * float16_t(0.0902099609375)
        + tap(center, maxPixel, sourceSize) * float16_t(0.10546875);

    f16vec4 diagonal = tap(center - stepSize, maxPixel, sourceSize)
        + tap(center + vec2(-stepSize.x, stepSize.y), maxPixel, sourceSize);
    diagonal = diagonal + tap(center + vec2(stepSize.x, -stepSize.y), maxPixel, sourceSize);
    diagonal = diagonal + tap(center + stepSize, maxPixel, sourceSize);
    sampleValue = sampleValue + diagonal * float16_t(0.07708740234375);

    f16vec4 outerAxis = tap(center + vec2(-outer.x, 0.0), maxPixel, sourceSize)
        + tap(center + vec2(0.0, -outer.y), maxPixel, sourceSize);
    outerAxis = outerAxis + tap(center + vec2(0.0, outer.y), maxPixel, sourceSize);
    outerAxis = outerAxis + tap(center + vec2(outer.x, 0.0), maxPixel, sourceSize);
    sampleValue = sampleValue + outerAxis * float16_t(0.05633544921875);

    const float16_t threshold = float16_t(0.00010001659393310547);
    sampleValue.rgb = mix(sampleValue.rgb, f16vec3(0.0),
                          lessThan(abs(sampleValue.rgb), f16vec3(threshold)));
    color = vec4(sampleValue);
}
