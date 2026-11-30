// SPDX-License-Identifier: Apache-2.0
// Host fixture for the actual mapped-image resolver, using stock ARM64 libhwui ELF files.
#include "../src/demo_hwui_profile.cpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

namespace {

using namespace hyperapple;

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

struct Fixture {
    std::vector<char> data;
    std::vector<DemoHwuiImageSegment> loads;
    std::span<char> relro;
    std::span<char> buildId;

    explicit Fixture(const char* path) {
        std::ifstream file(path, std::ios::binary);
        data.assign(std::istreambuf_iterator<char>{file}, {});
        require(data.size() >= 64 && read<std::uint32_t>(data.data()) == 0x464c457fU &&
                data[4] == 2 && data[5] == 1 && read<std::uint16_t>(data.data() + 18) == 183,
                "Expected a little-endian AArch64 ELF");
        const auto offset = read<std::uint64_t>(data.data() + 32);
        const auto stride = read<std::uint16_t>(data.data() + 54);
        const auto count = read<std::uint16_t>(data.data() + 56);
        require(stride == 56 && offset <= data.size() && count <= (data.size() - offset) / stride,
                "Invalid ELF program headers");
        for (std::size_t i = 0; i < count; ++i) {
            const auto* header = data.data() + offset + i * stride;
            const auto type = read<std::uint32_t>(header);
            const auto flags = read<std::uint32_t>(header + 4) & 7U;
            const auto fileOffset = read<std::uint64_t>(header + 8);
            const auto vaddr = read<std::uint64_t>(header + 16);
            const auto fileSize = read<std::uint64_t>(header + 32);
            const auto memorySize = read<std::uint64_t>(header + 40);
            require(fileOffset <= data.size() && fileSize <= data.size() - fileOffset, "Invalid ELF load extent");
            const auto section = std::span{data}.subspan(fileOffset, fileSize);
            if (type == 1 && (flags & kRead)) {
                loads.push_back({section, vaddr, memorySize, flags});
            } else if (type == 0x6474e552) {
                relro = section;
            } else if (type == 4) {
                auto notes = section;
                while (notes.size() >= 12) {
                    const std::size_t nameSize = read<std::uint32_t>(notes.data());
                    const std::size_t descSize = read<std::uint32_t>(notes.data() + 4);
                    const auto descStart = 12 + ((nameSize + 3) & ~std::size_t{3});
                    const auto next = descStart + ((descSize + 3) & ~std::size_t{3});
                    require(next <= notes.size(), "Malformed ELF note fixture");
                    if (nameSize == 4 && descSize && read<std::uint32_t>(notes.data() + 8) == 3 &&
                        std::memcmp(notes.data() + 12, "GNU\0", 4) == 0) {
                        buildId = notes.subspan(descStart, descSize);
                    }
                    notes = notes.subspan(next);
                }
            }
        }
    }

    DemoHwuiProfile resolve(std::uintptr_t loadBias = 0) const {
        return resolveDemoHwuiProfileForImage(loads, relro, loadBias);
    }
};

void sameProfile(const DemoHwuiProfile& a, const DemoHwuiProfile& b) {
    require(bool(a) && bool(b), "Expected complete MiGlass profile");
    for (auto member : kFunctions) {
        require(a.*member == b.*member, "Resolved different native function");
    }
    require(a.recordingContextOffset == b.recordingContextOffset, "Resolved different SkCanvas virtual slot");
    require(a.shade.setBackgroundBlurRadius == b.shade.setBackgroundBlurRadius &&
            a.shade.renderNodeNameOffset == b.shade.renderNodeNameOffset &&
            a.shade.renderNodeId == b.shade.renderNodeId, "Resolved different RenderNode ABI");
}

void checkDisplacement(Fixture& fixture, const DemoHwuiProfile& profile) {
    constexpr std::uintptr_t kRvaShift = 0x20000000;
    constexpr std::uintptr_t kLoadBias = 0x7000000000;
    const auto backup = std::vector<char>(fixture.relro.begin(), fixture.relro.end());
    // RELR stores pointer addends in the file. Simulate a separately linked image and runtime load bias.
    const Image image{fixture.loads, fixture.relro, 0};
    for (std::size_t offset = 0; offset + sizeof(std::uintptr_t) <= fixture.relro.size(); offset += sizeof(std::uintptr_t)) {
        auto* word = fixture.relro.data() + offset;
        const auto pointer = read<std::uintptr_t>(word);
        if (image.contains(pointer, 1, kRead) || image.contains(pointer, 1, kExecutable) ||
            image.contains(pointer, 1, kWritable)) {
            const auto relocated = pointer + kRvaShift + kLoadBias;
            std::memcpy(word, &relocated, sizeof(relocated));
        }
    }
    for (auto& load : fixture.loads) {
        load.vaddr += kRvaShift;
    }
    sameProfile(profile, fixture.resolve(kLoadBias));
    for (auto& load : fixture.loads) {
        load.vaddr -= kRvaShift;
    }
    std::copy(backup.begin(), backup.end(), fixture.relro.begin());
}

void checkPrivateField(Fixture& fixture, const DemoHwuiProfile& profile) {
    // onMakeBackground reads its owner's state pointer at +0xb8, after the entry prefix.
    constexpr std::uint32_t kReadOwnerStateFromX8 = 0xf9405d00U;
    constexpr std::uint32_t kMaskDestinationRegister = 0xffffffe0U;
    Image image{fixture.loads, fixture.relro, 0};
    const auto* entry = static_cast<const char*>(profile.onMakeBackground);
    for (const auto& segment : fixture.loads) {
        if (segment.flags != kExecutable || entry < segment.bytes.data() || entry >= segment.bytes.data() + segment.bytes.size()) {
            continue;
        }
        const auto address = segment.vaddr + (entry - segment.bytes.data());
        for (const auto& recipe : kCodeRecipes) {
            if (recipe.function != Function::onMakeBackground || !matches(image, address, recipe)) {
                continue;
            }
            for (std::size_t offset = 24; offset < recipe.extent; offset += 4) {
                auto* field = const_cast<char*>(entry + offset);
                const auto original = read<std::uint32_t>(field);
                if ((original & kMaskDestinationRegister) == kReadOwnerStateFromX8) {
                    const auto shifted = original + (1U << 10);
                    std::memcpy(field, &shifted, sizeof(shifted));
                    require(!fixture.resolve(), "Shifted private field passed ABI verification");
                    std::memcpy(field, &original, sizeof(original));
                    return;
                }
            }
        }
    }
    require(false, "Expected owner-state field access in the sample");
}

void checkCallee(Fixture& fixture) {
    const Image image{fixture.loads, fixture.relro, 0};
    Matches found;
    found.scan(image);
    const auto& source = found.found[static_cast<std::size_t>(Function::snapshotCaller)];
    const auto unrelated = found.get(Function::canvasImageInfo);
    require(source.recipe && unrelated, "Expected both caller and alternate executable address");
    for (const auto& edge : kCallerEdges) {
        if (edge.target != Function::surfaceSnapshot || edge.sourceHash != source.recipe->hash) {
            continue;
        }
        const auto pc = source.address + edge.offset;
        auto* site = const_cast<char*>(image.bytes(pc, 4, kExecutable).data());
        require(site != nullptr, "Missing caller instruction");
        const auto original = read<std::uint32_t>(site);
        if (!isBranch(original)) {
            continue;
        }
        const auto redirected = (original & 0xfc000000U) |
            (static_cast<std::uint32_t>((static_cast<std::int64_t>(unrelated) - static_cast<std::int64_t>(pc)) / 4) & 0x03ffffffU);
        std::memcpy(site, &redirected, sizeof(redirected));
        require(!fixture.resolve(), "Unrelated executable target passed caller verification");
        std::memcpy(site, &original, sizeof(original));
        return;
    }
    require(false, "Expected original snapshot call");
}

void checkRecordingContext(Fixture& fixture, const DemoHwuiProfile& profile) {
    const Image image{fixture.loads, fixture.relro, 0};
    Matches found;
    found.scan(image);
    found.findCallees(image);
    const auto body = found.found[static_cast<std::size_t>(Function::recordingContextBody)];
    const auto edge = std::ranges::find(kCallerEdges, Function::recordingContextBody, &CallerEdge::target);
    require(body.recipe && edge != kCallerEdges.end() && profile.recordingContextOffset,
            "Expected verified recordingContext fallback");

    const auto overwritten = image.bytes(body.address - edge->targetSkip, edge->targetSkip, kExecutable);
    require(!overwritten.empty(), "Missing detour entry");
    const std::vector<char> original(overwritten.begin(), overwritten.end());
    auto* detour = const_cast<char*>(overwritten.data());
    std::fill_n(detour, overwritten.size(), '\0');
    sameProfile(profile, fixture.resolve());
    std::copy(original.begin(), original.end(), detour);

    const auto code = image.bytes(body.address, body.recipe->extent, kExecutable);
    for (std::size_t i = 0; i + 20 <= code.size(); i += 4) {
        const auto* cursor = code.data() + i;
        if (read<std::uint32_t>(cursor) != 0xf9400028U || read<std::uint32_t>(cursor + 4) != 0xaa0103e0U ||
            read<std::uint32_t>(cursor + 12) != 0xd63f0100U || read<std::uint32_t>(cursor + 16) != 0xaa0003f5U) {
            continue;
        }
        auto* load = const_cast<char*>(cursor + 8);
        const auto nativeSlotLoad = read<std::uint32_t>(load);
        if ((nativeSlotLoad & 0xffc003ffU) != 0xf9400108U) {
            continue;
        }
        const auto wrongSlot = nativeSlotLoad ^ 0x400U;
        std::memcpy(load, &wrongSlot, sizeof(wrongSlot));
        const auto partial = fixture.resolve();
        require(partial && partial.recordingContextOffset == 0, "Unknown virtual slot did not disable only its fallback");
        std::memcpy(load, &nativeSlotLoad, sizeof(nativeSlotLoad));
        return;
    }
    require(false, "Missing recordingContext virtual dispatch");
}

void verify(const char* path) {
    Fixture fixture(path);
    const auto start = std::chrono::steady_clock::now();
    const auto profile = fixture.resolve();
    const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
    require(profile && profile.shade.setBackgroundBlurRadius && profile.shade.renderNodeNameOffset &&
            profile.shade.renderNodeId, "Missing stock MiGlass or RenderNode profile");
    require(!fixture.buildId.empty(), "Missing Build ID fixture");
    fixture.buildId.front() ^= 0x42;
    sameProfile(profile, fixture.resolve());
    checkDisplacement(fixture, profile);
    checkPrivateField(fixture, profile);
    checkCallee(fixture);
    checkRecordingContext(fixture, profile);
    auto loads = fixture.loads;
    for (auto& load : loads) {
        if (load.flags == kExecutable) {
            load.bytes = load.bytes.first(4);
        }
    }
    require(!resolveDemoHwuiProfileForImage(loads, fixture.relro), "Truncated code resolved");
    const auto withoutShade = resolveDemoHwuiProfileForImage(fixture.loads, {});
    require(withoutShade && !withoutShade.shade.setBackgroundBlurRadius && !withoutShade.shade.renderNodeId,
            "Missing JNI metadata invalidated ordinary glass or exposed unverified callbacks");
    std::cout << path << ": " << kFunctions.size() << " core targets + 3 JNI methods, "
              << elapsed.count() << " ms; relocation and rejection checks passed\n";
}

} // namespace

int main(int argc, char* argv[]) {
    require(argc > 1, "Supply one or more stock libhwui ELF files");
    for (int i = 1; i < argc; ++i) {
        verify(argv[i]);
    }
}
