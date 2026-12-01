// SPDX-License-Identifier: Apache-2.0
#include "demo_hwui_profile.h"

#include <array>
#include <cstring>
#include <limits>

#ifdef __ANDROID__
#include <link.h>
#endif

namespace hyperapple {
namespace {

// The material pipeline accesses these private layouts directly. Match the ABI-bearing
// code, including object field offsets, before publishing any function pointers.
constexpr std::array kFunctions{
    &DemoHwuiProfile::onMakeBackground,
    &DemoHwuiProfile::onDrawBackground,
    &DemoHwuiProfile::onMakeCustom,
    &DemoHwuiProfile::drawImageClock,
    &DemoHwuiProfile::stringCreate,
    &DemoHwuiProfile::stringDestroy,
    &DemoHwuiProfile::effectCreate,
    &DemoHwuiProfile::effectResultDestroy,
    &DemoHwuiProfile::effectMakeShader,
    &DemoHwuiProfile::dataMakeWithCopy,
    &DemoHwuiProfile::paintDestroy,
    &DemoHwuiProfile::paintSetShader,
    &DemoHwuiProfile::paintSetBlendMode,
    &DemoHwuiProfile::canvasDrawRect,
    &DemoHwuiProfile::imageMakeShader,
    &DemoHwuiProfile::imageMakeRawShader,
    &DemoHwuiProfile::surfaceRenderTarget,
    &DemoHwuiProfile::surfaceGetCanvas,
    &DemoHwuiProfile::surfaceSnapshot,
    &DemoHwuiProfile::releaseShader,
    &DemoHwuiProfile::releaseImage,
    &DemoHwuiProfile::releaseData,
    &DemoHwuiProfile::releaseSurface,
    &DemoHwuiProfile::clearEffect,
    &DemoHwuiProfile::clearCustomEffect,
    &DemoHwuiProfile::destroyGlass,
    &DemoHwuiProfile::canvasSave,
    &DemoHwuiProfile::canvasRestoreToCount,
    &DemoHwuiProfile::canvasClipPath,
    &DemoHwuiProfile::canvasDrawImageRectSubset,
    &DemoHwuiProfile::paintCreate,
    &DemoHwuiProfile::paintSetAlphaf,
    &DemoHwuiProfile::imageInfoMakeWH,
    &DemoHwuiProfile::imageInfoDestroy,
    &DemoHwuiProfile::matrixSet9,
    &DemoHwuiProfile::pathDataAsRRect,
    &DemoHwuiProfile::canvasImageInfo,
    &DemoHwuiProfile::colorSpaceIsSrgb,
};

enum class Function : std::uint8_t {
    onMakeBackground, onDrawBackground, onMakeCustom, drawImageClock, stringCreate, stringDestroy,
    effectCreate, effectResultDestroy, effectMakeShader, dataMakeWithCopy, paintDestroy, paintSetShader,
    paintSetBlendMode, canvasDrawRect, imageMakeShader, imageMakeRawShader, surfaceRenderTarget,
    surfaceGetCanvas, surfaceSnapshot, releaseShader, releaseImage, releaseData, releaseSurface,
    clearEffect, clearCustomEffect, destroyGlass, canvasSave, canvasRestoreToCount, canvasClipPath,
    canvasDrawImageRectSubset, paintCreate, paintSetAlphaf, imageInfoMakeWH, imageInfoDestroy,
    matrixSet9, pathDataAsRRect, canvasImageInfo, colorSpaceIsSrgb,
    snapshotCaller, snapshotBody, surfaceReleaseCaller,
    containerLayout, containerCleanup, outlineAccess, outlinePath, imageLayout,
    recordingContextBody,
    setBackgroundBlurRadius, createRenderNode, getRenderNodeId,
    shaderReleaseCaller, imageReleaseCaller,
    count,
};
static_assert(kFunctions.size() == static_cast<std::size_t>(Function::snapshotCaller));

struct CodeRecipe {
    Function function;
    std::uint16_t anchorOffset;
    std::uint64_t anchor;
    std::uint16_t extent;
    std::uint64_t hash;
    std::uint16_t referenceStart;
    std::uint16_t referenceCount;
};

struct DataReference {
    std::uint16_t offset;
    std::uint16_t producer;
    std::uint8_t flags;
};

struct CallerEdge {
    Function source;
    Function target;
    std::uint16_t offset;
    std::uint16_t targetSkip;
    std::uint64_t sourceHash;
};

struct RecordingContextSite {
    std::uint64_t bodyHash;
    std::uint16_t vtableOffset;
};

#include "demo_hwui_profiles.inc"

constexpr unsigned kRead = 4;
constexpr unsigned kWrite = 2;
constexpr unsigned kExecute = 1;
constexpr auto kExecutable = kRead | kExecute;
constexpr auto kWritable = kRead | kWrite;
constexpr std::uint64_t kHashOffset = 0xcbf29ce484222325ULL;
constexpr std::uint64_t kHashPrime = 0x100000001b3ULL;
constexpr std::uintptr_t kPageMask = ~std::uintptr_t{0xfff}; // ADRP uses 4 KiB pages on all devices.

struct Image {
    std::span<const DemoHwuiImageSegment> segments;
    std::span<const char> relro;
    std::uintptr_t loadBias;

    std::span<const char> bytes(std::uintptr_t address, std::size_t size, unsigned flags) const {
        for (const auto& segment : segments) {
            if (segment.flags == flags && address >= segment.vaddr) {
                const auto offset = address - segment.vaddr;
                if (offset <= segment.bytes.size() && size <= segment.bytes.size() - offset) {
                    return segment.bytes.subspan(offset, size);
                }
            }
        }
        return {};
    }

    bool contains(std::uintptr_t address, std::size_t size, unsigned flags) const {
        for (const auto& segment : segments) {
            if (segment.flags == flags && address >= segment.vaddr) {
                const auto offset = address - segment.vaddr;
                if (offset <= segment.memorySize && size <= segment.memorySize - offset) {
                    return true;
                }
            }
        }
        return false;
    }

    bool containsPage(std::uintptr_t address) const {
        for (const auto& segment : segments) {
            if (segment.memorySize && address >= (segment.vaddr & kPageMask) &&
                (address < segment.vaddr || address - segment.vaddr < segment.memorySize)) {
                return true;
            }
        }
        return false;
    }

    bool hasString(std::uintptr_t pointer, std::string_view value) const {
        if (pointer < loadBias) {
            return false;
        }
        const auto source = bytes(pointer - loadBias, value.size() + 1, kRead);
        return !source.empty() && source.back() == '\0' &&
               std::memcmp(source.data(), value.data(), value.size()) == 0;
    }
};

template<typename T>
T read(const char* address) {
    T result;
    std::memcpy(&result, address, sizeof(result));
    return result;
}

constexpr std::int64_t signExtend(std::uint32_t bits, unsigned width) {
    const auto sign = std::uint32_t{1} << (width - 1);
    return static_cast<std::int64_t>(bits ^ sign) - sign;
}

constexpr bool isBranch(std::uint32_t code) {
    return (code & 0x7c000000U) == 0x14000000U;
}

constexpr std::uintptr_t branchTarget(std::uintptr_t pc, std::uint32_t code) {
    return pc + signExtend(code & 0x03ffffffU, 26) * 4;
}

constexpr bool isAddress(std::uint32_t code) {
    return (code & 0x1f000000U) == 0x10000000U;
}

constexpr std::uintptr_t addressTarget(std::uintptr_t pc, std::uint32_t code) {
    const auto immediate = ((code >> 29) & 3U) | (((code >> 5) & 0x7ffffU) << 2);
    const auto displacement = signExtend(immediate, 21);
    return (code & 0x80000000U) ? (pc & kPageMask) + displacement * 4096 : pc + displacement;
}

bool validDataReference(const Image& image, std::uintptr_t entry, std::span<const char> code,
                        const DataReference& reference, std::uint32_t instruction) {
    const auto adrp = read<std::uint32_t>(code.data() + reference.producer);
    const auto base = (instruction >> 5) & 31U;
    if (base == 31U || (adrp & 0x9f00001fU) != (0x90000000U | base)) {
        return false;
    }
    const auto opcode = instruction & 0xffc00000U;
    std::size_t width;
    switch (opcode) {
        case 0x39000000U: // STRB
        case 0x39400000U: // LDRB
        case 0x91000000U: width = 1; break; // ADD X
        case 0x79400000U: width = 2; break; // LDRH
        case 0xb9000000U: // STR W
        case 0xb9400000U: // LDR W
        case 0xb9800000U: // LDRSW
        case 0xbd400000U: width = 4; break; // LDR S
        case 0xf9000000U: // STR X
        case 0xf9400000U: // LDR X
        case 0xfd400000U: width = 8; break; // LDR D
        case 0x3dc00000U: width = 16; break; // LDR Q
        default: return false;
    }
    if ((opcode == 0x39000000U || opcode == 0xb9000000U || opcode == 0xf9000000U) &&
        reference.flags != kWritable) {
        return false;
    }
    const auto target = addressTarget(entry + reference.producer, adrp) + ((instruction >> 10) & 0xfffU) * width;
    return image.contains(target, width, reference.flags);
}

bool matches(const Image& image, std::uintptr_t address, const CodeRecipe& recipe) {
    const auto code = image.bytes(address, recipe.extent, kExecutable);
    if (code.empty() || (recipe.anchor && read<std::uint64_t>(code.data() + recipe.anchorOffset) != recipe.anchor)) {
        return false;
    }
    const auto references = std::span{kDataReferences}.subspan(recipe.referenceStart, recipe.referenceCount);
    auto next = references.begin();
    auto hash = kHashOffset;
    for (std::size_t offset = 0; offset < code.size(); offset += 4) {
        auto instruction = read<std::uint32_t>(code.data() + offset);
        if (next != references.end() && next->offset == offset) {
            if (!validDataReference(image, address, code, *next, instruction)) {
                return false;
            }
            ++next;
            instruction &= ~0x003ffc00U;
        } else if (isBranch(instruction)) {
            const auto target = branchTarget(address + offset, instruction);
            if (target < address || target - address >= code.size()) {
                if (image.bytes(target, 4, kExecutable).empty()) {
                    return false;
                }
                instruction &= 0xfc000000U;
            }
        } else if (isAddress(instruction)) {
            const auto target = addressTarget(address + offset, instruction);
            const bool page = (instruction & 0x80000000U) != 0;
            if (page ? !image.containsPage(target)
                     : !(image.contains(target, 1, kRead) || image.contains(target, 1, kWritable) ||
                         image.contains(target, 1, kExecutable))) {
                return false;
            }
            instruction &= 0x9f00001fU;
        }
        for (unsigned shift = 0; shift < 32; shift += 8) {
            hash = (hash ^ ((instruction >> shift) & 0xffU)) * kHashPrime;
        }
    }
    return hash == recipe.hash;
}

constexpr std::size_t kAnchorBits = 12;
constexpr std::size_t kAnchorBuckets = std::size_t{1} << kAnchorBits;

constexpr std::size_t anchorBucket(std::uint32_t instruction) {
    return ((instruction ^ (instruction >> 13)) * 0x9e3779b1U) >> (32 - kAnchorBits);
}

constexpr auto kAnchorIndex = [] {
    struct Index {
        std::array<std::int16_t, kAnchorBuckets> heads{};
        std::array<std::int16_t, kCodeRecipes.size()> next{};
    } index;
    static_assert(kCodeRecipes.size() <= std::numeric_limits<std::int16_t>::max());
    index.heads.fill(-1);
    index.next.fill(-1);
    for (std::size_t i = 0; i < kCodeRecipes.size(); ++i) {
        const auto anchor = kCodeRecipes[i].anchor;
        if (anchor) {
            auto& head = index.heads[anchorBucket(static_cast<std::uint32_t>(anchor))];
            index.next[i] = head;
            head = static_cast<std::int16_t>(i);
        }
    }
    return index;
}();

struct Matches {
    static constexpr auto kAmbiguous = std::numeric_limits<std::uintptr_t>::max();
    struct Match {
        std::uintptr_t address = 0;
        const CodeRecipe* recipe = nullptr;
    };
    std::array<Match, static_cast<std::size_t>(Function::count)> found{};

    std::uintptr_t get(Function function) const {
        const auto value = found[static_cast<std::size_t>(function)].address;
        return value == kAmbiguous ? 0 : value;
    }

    void add(const CodeRecipe& recipe, std::uintptr_t address) {
        auto& match = found[static_cast<std::size_t>(recipe.function)];
        if (match.address == 0) {
            match = {address, &recipe};
        } else if (match.address != address || match.recipe->hash != recipe.hash) {
            match = {kAmbiguous, nullptr};
        }
    }

    void scan(const Image& image) {
        for (const auto& segment : image.segments) {
            if (segment.flags != kExecutable || segment.bytes.size() < 8) {
                continue;
            }
            for (std::size_t offset = 0; offset <= segment.bytes.size() - 8; offset += 4) {
                const auto* cursor = segment.bytes.data() + offset;
                const auto instruction = read<std::uint32_t>(cursor);
                for (auto i = kAnchorIndex.heads[anchorBucket(instruction)]; i >= 0; i = kAnchorIndex.next[i]) {
                    const auto& recipe = kCodeRecipes[i];
                    if (offset >= recipe.anchorOffset && recipe.anchor == read<std::uint64_t>(cursor)) {
                        const auto address = segment.vaddr + offset - recipe.anchorOffset;
                        if (matches(image, address, recipe)) {
                            add(recipe, address);
                        }
                    }
                }
            }
        }
    }

    void admit(const Image& image, Function function, std::uintptr_t address) {
        if (address % 4 != 0 || address == 0) {
            return;
        }
        for (const auto& recipe : kCodeRecipes) {
            if (recipe.function == function && matches(image, address, recipe)) {
                add(recipe, address);
                break;
            }
        }
    }

    void findCallees(const Image& image) {
        for (const auto& edge : kCallerEdges) {
            const auto& source = found[static_cast<std::size_t>(edge.source)];
            if (!source.recipe || source.recipe->hash != edge.sourceHash || edge.offset + 4 > source.recipe->extent) {
                continue;
            }
            const auto branch = image.bytes(source.address + edge.offset, 4, kExecutable);
            if (!branch.empty()) {
                const auto instruction = read<std::uint32_t>(branch.data());
                if (isBranch(instruction)) {
                    const auto destination = branchTarget(source.address + edge.offset, instruction);
                    admit(image, edge.target, destination + edge.targetSkip);
                }
            }
        }
    }

    void findRenderNodeMethods(const Image& image) {
        constexpr std::size_t kRowSize = 3 * sizeof(std::uintptr_t);
        if (image.relro.size() < kRowSize) {
            return;
        }
        // JNINativeMethod rows are identified by the name and signature and then by
        // the native body. This disambiguates ABI-identical methods from other classes.
        for (std::size_t offset = 0; offset <= image.relro.size() - kRowSize; offset += sizeof(std::uintptr_t)) {
            const auto* row = image.relro.data() + offset;
            const auto target = read<std::uintptr_t>(row + 2 * sizeof(std::uintptr_t));
            if (target < image.loadBias || image.bytes(target - image.loadBias, 4, kExecutable).empty()) {
                continue;
            }
            const auto name = read<std::uintptr_t>(row);
            const auto signature = read<std::uintptr_t>(row + sizeof(std::uintptr_t));
            if (image.hasString(name, "nSetBackgroundBlurRadius") && image.hasString(signature, "(JI)Z")) {
                admit(image, Function::setBackgroundBlurRadius, target - image.loadBias);
            } else if (image.hasString(name, "nGetUniqueId") && image.hasString(signature, "(J)J")) {
                admit(image, Function::getRenderNodeId, target - image.loadBias);
            } else if (image.hasString(name, "nCreate") && image.hasString(signature, "(Ljava/lang/String;)J")) {
                admit(image, Function::createRenderNode, target - image.loadBias);
            }
        }
    }
};

#ifdef __ANDROID__
int findHwui(dl_phdr_info* image, std::size_t, void* opaque) {
    const std::string_view path(image->dlpi_name);
    if (path != "libhwui.so" && !path.ends_with("/libhwui.so")) {
        return 0;
    }
    std::array<DemoHwuiImageSegment, 16> segments;
    std::size_t count = 0;
    std::span<const char> relro;
    for (ElfW(Half) i = 0; i < image->dlpi_phnum; ++i) {
        const auto& header = image->dlpi_phdr[i];
        if (header.p_type == PT_LOAD && (header.p_flags & PF_R) != 0) {
            if (count == segments.size() || header.p_filesz > header.p_memsz) {
                return 1;
            }
            const auto* bytes = reinterpret_cast<const char*>(image->dlpi_addr + header.p_vaddr);
            segments[count++] = {{bytes, header.p_filesz}, header.p_vaddr, header.p_memsz, header.p_flags & 7U};
        } else if (header.p_type == PT_GNU_RELRO) {
            for (ElfW(Half) j = 0; j < image->dlpi_phnum; ++j) {
                const auto& load = image->dlpi_phdr[j];
                if (load.p_type == PT_LOAD && (load.p_flags & PF_R) && header.p_vaddr >= load.p_vaddr &&
                    header.p_vaddr - load.p_vaddr <= load.p_filesz &&
                    header.p_filesz <= load.p_filesz - (header.p_vaddr - load.p_vaddr)) {
                    const auto* bytes = reinterpret_cast<const char*>(image->dlpi_addr + header.p_vaddr);
                    relro = {bytes, header.p_filesz};
                    break;
                }
            }
        }
    }
    auto& result = *static_cast<DemoHwuiProfile*>(opaque);
    result = resolveDemoHwuiProfileForImage(std::span{segments}.first(count), relro, image->dlpi_addr);
    return result ? 1 : 0;
}
#endif

} // namespace

std::string_view DemoShadeHwui::renderNodeName(const void* node) const {
    if (!node || renderNodeNameOffset == 0) {
        return {};
    }
    // RenderNode creation stores the last component of the Java class name in String8.
    const char* name;
    std::memcpy(&name, static_cast<const std::byte*>(node) + renderNodeNameOffset, sizeof(name));
    return name ? std::string_view(name) : std::string_view{};
}

DemoHwuiProfile resolveDemoHwuiProfileForImage(std::span<const DemoHwuiImageSegment> segments,
                                              std::span<const char> relro, std::uintptr_t loadBias) {
    const Image image{segments, relro, loadBias};
    Matches matches;
    matches.scan(image);
    matches.findCallees(image);
    // These non-hooked functions establish layouts the renderer reads itself.
    for (auto witness : {Function::snapshotBody, Function::containerLayout, Function::containerCleanup,
                         Function::outlineAccess, Function::outlinePath, Function::imageLayout}) {
        if (!matches.get(witness)) {
            return {};
        }
    }
    const auto entry = [&](Function function) -> void* {
        const auto address = matches.get(function);
        return address ? const_cast<char*>(image.bytes(address, 4, kExecutable).data()) : nullptr;
    };
    DemoHwuiProfile profile;
    for (std::size_t i = 0; i < kFunctions.size(); ++i) {
        void* target = entry(static_cast<Function>(i));
        if (!target) {
            return {};
        }
        profile.*kFunctions[i] = target;
    }
    // The stock filter's entry can be hooked by a companion module. Verify
    // only the untouched body before using its SkCanvas virtual slot.
    const auto* context = matches.found[static_cast<std::size_t>(Function::recordingContextBody)].recipe;
    if (context) {
        for (const auto& site : kRecordingContextSites) {
            if (site.bodyHash == context->hash) {
                profile.recordingContextOffset = site.vtableOffset;
                break;
            }
        }
    }
    matches.findRenderNodeMethods(image);
    profile.shade = {
        entry(Function::setBackgroundBlurRadius),
        entry(Function::createRenderNode) ? 0x30U : 0U,
        reinterpret_cast<decltype(DemoShadeHwui::renderNodeId)>(entry(Function::getRenderNodeId)),
    };
    return profile;
}

DemoHwuiProfile resolveDemoHwuiProfile() {
    DemoHwuiProfile result;
#ifdef __ANDROID__
    dl_iterate_phdr(findHwui, &result);
#endif
    return result;
}

} // namespace hyperapple
