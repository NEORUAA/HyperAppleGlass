#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace hyperapple {

inline constexpr std::size_t kDemoImageWidthOffset = 0x20;
inline constexpr std::size_t kDemoImageHeightOffset = 0x24;
inline constexpr std::size_t kDemoImageUniqueIdOffset = 0x30;
inline constexpr std::size_t kDemoImageInfoSize = 32;
inline constexpr std::size_t kDemoPaintSize = 96;
inline constexpr std::size_t kDemoMatrixSize = 40;
inline constexpr std::size_t kDemoRRectOptionalEngagedOffset = 56;
inline constexpr std::size_t kDemoRRectOptionalSize = 60;

struct DemoShadeHwui {
    void* setBackgroundBlurRadius = nullptr;
    std::size_t renderNodeNameOffset = 0;
    std::uint64_t (*renderNodeId)(const void*) = nullptr;

    std::string_view renderNodeName(const void* node) const;
};

struct DemoHwuiProfile {
    void* onMakeBackground = nullptr;
    void* onDrawBackground = nullptr;
    void* onMakeCustom = nullptr;
    void* drawImageClock = nullptr;
    void* stringCreate = nullptr;
    void* stringDestroy = nullptr;
    void* effectCreate = nullptr;
    void* effectResultDestroy = nullptr;
    void* effectMakeShader = nullptr;
    void* dataMakeWithCopy = nullptr;
    void* paintDestroy = nullptr;
    void* paintSetShader = nullptr;
    void* paintSetBlendMode = nullptr;
    void* canvasDrawRect = nullptr;
    void* imageMakeShader = nullptr;
    void* imageMakeRawShader = nullptr;
    void* surfaceRenderTarget = nullptr;
    void* surfaceGetCanvas = nullptr;
    void* surfaceSnapshot = nullptr;
    void* releaseShader = nullptr;
    void* releaseImage = nullptr;
    void* releaseData = nullptr;
    void* releaseSurface = nullptr;
    void* clearEffect = nullptr;
    void* clearCustomEffect = nullptr;
    void* destroyGlass = nullptr;
    void* canvasSave = nullptr;
    void* canvasRestoreToCount = nullptr;
    void* canvasClipPath = nullptr;
    void* canvasDrawImageRectSubset = nullptr;
    void* paintCreate = nullptr;
    void* paintSetAlphaf = nullptr;
    void* imageInfoMakeWH = nullptr;
    void* imageInfoDestroy = nullptr;
    void* matrixSet9 = nullptr;
    void* pathDataAsRRect = nullptr;
    void* canvasImageInfo = nullptr;
    void* colorSpaceIsSrgb = nullptr;
    std::size_t recordingContextOffset = 0;
    DemoShadeHwui shade;

    explicit operator bool() const { return onMakeBackground != nullptr; }
};

DemoHwuiProfile resolveDemoHwuiProfile();

struct DemoHwuiImageSegment {
    std::span<const char> bytes;
    std::uintptr_t vaddr;
    std::size_t memorySize;
    unsigned flags;
};

// Segment addresses are ELF virtual addresses. Relocated JNI pointers include loadBias.
DemoHwuiProfile resolveDemoHwuiProfileForImage(std::span<const DemoHwuiImageSegment> segments,
                                              std::span<const char> relro, std::uintptr_t loadBias = 0);

} // namespace hyperapple
