// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "demo_hwui_profile.h"
#include "demo_material_shader.h"

#include <cstdint>
#include <utility>

namespace hyperapple {

struct DemoRect {
    float left;
    float top;
    float right;
    float bottom;

    float width() const { return right - left; }
    float height() const { return bottom - top; }
    bool operator==(const DemoRect&) const = default;
};

enum class SkiaObject { Image, Shader, Data, Surface };

extern DemoHwuiProfile demoHwui;
void releaseSkiaObject(SkiaObject kind, void** object);

// Mirror the nontrivial, one-pointer AArch64 ABI used by Skia's sk_sp<T>.
template<SkiaObject Kind>
struct SkiaRef {
    void* object = nullptr;

    SkiaRef() = default;
    SkiaRef(SkiaRef&& other) noexcept : object(std::exchange(other.object, nullptr)) {}
    SkiaRef& operator=(SkiaRef&& other) noexcept {
        std::swap(object, other.object);
        return *this;
    }
    ~SkiaRef() {
        if (object) {
            releaseSkiaObject(Kind, &object);
        }
    }

    explicit operator bool() const { return object != nullptr; }
};

using DemoImageRef = SkiaRef<SkiaObject::Image>;
using DemoShaderRef = SkiaRef<SkiaObject::Shader>;

struct DemoBackdrop {
    void* context;
    const void* image;
    DemoRect source;
};

struct MiGlassColor {
    std::array<float, 4> tint{};
    std::array<float, 4> tintBackdrop{1.0f, 0.0f, 1.0f, 0.0f};  // White, mix, saturation, brightness.
    std::array<float, 4> tone{1.0f, 0.0f, 1.0f, 0.0f};  // Saturation, brightness, exponent, solid mix.
    std::array<float, 4> luminanceCurve{};
    std::array<float, 4> luminance{0.0f, 0.0f, 0.0f, 1.0f};  // Amount, curve mode, darker range.
    std::array<float, 2> tintFilter{1.0f, 0.0f};  // Burn, darker.

    bool isActive() const {
        return tint[3] != 0.0f || tintBackdrop[0] != 1.0f || tintBackdrop[1] != 0.0f ||
            tone != MiGlassColor{}.tone || luminance[0] != 0.0f || tintFilter[1] != 0.0f;
    }
};

static_assert(sizeof(MiGlassColor) == 22 * sizeof(float));

struct DemoGlassShape {
    const void* normal = nullptr;
    DemoRect normalSource{};
    float depthPixels = 0;
    const void* pressMask = nullptr;
    DemoRect pressMaskSource{};
    float pressStrength = 0.75f;
    MiGlassColor color;
};

int demoImageWidth(const void* image);
int demoImageHeight(const void* image);
bool renderDemoGlass(void* canvas, const DemoBackdrop& backdrop, const DemoRect& destination,
                     DemoMaterialInputs inputs, float alpha, const DemoGlassShape& shape);

} // namespace hyperapple
