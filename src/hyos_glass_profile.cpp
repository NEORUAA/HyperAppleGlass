// SPDX-License-Identifier: Apache-2.0
#include "hyos_glass_profile.h"

#include <link.h>

#include <cstring>
#include <span>
#include <string_view>

namespace hyperapple {
namespace {

constexpr auto kCodeFlags = PF_R | PF_X;
constexpr auto kLoadFlags = PF_R | PF_W | PF_X;
constexpr auto kGnuEhFrame = 0x6474e550U;
constexpr auto kPageMask = ~std::uintptr_t{0xfff};
constexpr auto kInstructionBytes = sizeof(std::uint32_t);
constexpr auto kCount = static_cast<std::size_t>(HyosSite::Count);

enum class Relocation : std::uint8_t {
    Branch,
    Address,
    Page,
    PageOffset,
};

struct RelocatedWord {
    std::uint16_t word;
    std::uint16_t producer;
    Relocation kind;
    std::uint8_t flags;
    std::uint8_t width;
};

struct Signature {
    HyosSite site;
    std::uint32_t anchor;
    std::uint64_t hash;
    std::uint16_t anchorWord;
    std::uint16_t entryWord;
    std::uint16_t words;
    std::uint16_t relocations;
    std::uint16_t relocationCount;
};

struct ControlFlow {
    HyosSite source;
    HyosSite target;
    std::int16_t offset;
};

struct FunctionOwner {
    HyosSite site;
    HyosSite owner;
};

#include "hyos_glass_signatures.inc"

constexpr auto index(HyosSite site) { return static_cast<std::size_t>(site); }
constexpr unsigned kAnchorBits = 12;
constexpr std::size_t kAnchorSlots = 1U << kAnchorBits;

constexpr std::size_t anchorBucket(std::uint32_t word) {
    return ((word ^ (word >> 13)) * 0x9e3779b1U) >> (32 - kAnchorBits);
}

struct SignatureSet {
    std::span<const std::uint8_t, kCount> signatureIndices;
    std::span<const ControlFlow> links;
    std::span<const FunctionOwner> owners;
    HyosBackdropAbi backdropAbi;

    constexpr const Signature& signature(HyosSite site) const {
        return kSignatures[signatureIndices[index(site)]];
    }
};

constexpr auto kSignatureSets = std::array{
    SignatureSet{compact::kSignatureIndices, compact::kControlFlow,
                 compact::kFunctionOwners, compact::kBackdropAbi},
    SignatureSet{compactAlternate::kSignatureIndices, compactAlternate::kControlFlow,
                 compactAlternate::kFunctionOwners, compactAlternate::kBackdropAbi},
    SignatureSet{extended::kSignatureIndices, extended::kControlFlow,
                 extended::kFunctionOwners, extended::kBackdropAbi},
    SignatureSet{sharedTexture::kSignatureIndices, sharedTexture::kControlFlow,
                 sharedTexture::kFunctionOwners, sharedTexture::kBackdropAbi},
};

// Each byte selects one signature for a profile. All profiles share a single text scan.
// Omit sites resolved from their callers, whose shapes can match other instantiations.
constexpr auto kAnchors = [] {
    std::array<std::uint32_t, kAnchorSlots> table{};
    std::array<bool, kCount> derived{};
    for (const auto& edge : kDerivedSites) {
        derived[index(edge.target)] = true;
    }
    for (std::size_t i = 0; i < kSignatureSets.size(); ++i) {
        const auto& set = kSignatureSets[i];
        for (std::size_t n = 0; n < kCount; ++n) {
            if (!derived[n]) {
                const auto signatureIndex = set.signatureIndices[n];
                table[anchorBucket(kSignatures[signatureIndex].anchor)] |=
                    (std::uint32_t{signatureIndex} + 1) << (8 * i);
            }
        }
    }
    return table;
}();

static_assert(kSignatureSets.size() <= sizeof(std::uint32_t) && std::size(kSignatures) < 255);
static_assert([] {
    for (std::size_t i = 0; i < kSignatureSets.size(); ++i) {
        std::size_t count = 0;
        for (const auto entry : kAnchors) {
            count += ((entry >> (8 * i)) & 0xff) != 0;
        }
        if (count != kCount - std::size(kDerivedSites)) {
            return false;
        }
    }
    return true;
}());

template <class T>
T read(std::uintptr_t address) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
    return value;
}

bool mapped(const dl_phdr_info& image, std::uintptr_t address, std::size_t size,
            unsigned flags, bool fileBacked = false) {
    for (const auto& header : std::span(image.dlpi_phdr, image.dlpi_phnum)) {
        const auto start = image.dlpi_addr + header.p_vaddr;
        const auto extent = fileBacked ? header.p_filesz : header.p_memsz;
        if (header.p_type == PT_LOAD && (header.p_flags & kLoadFlags) == flags &&
            address >= start && size <= extent && address - start <= extent - size) {
            return true;
        }
    }
    return false;
}

bool mappedPage(const dl_phdr_info& image, std::uintptr_t page, unsigned flags) {
    for (const auto& header : std::span(image.dlpi_phdr, image.dlpi_phnum)) {
        const auto start = image.dlpi_addr + header.p_vaddr;
        if (header.p_type == PT_LOAD && (header.p_flags & kLoadFlags) == flags && header.p_memsz &&
            page <= ((start + header.p_memsz - 1) & kPageMask) && page >= (start & kPageMask)) {
            return true;
        }
    }
    return false;
}

constexpr std::int64_t signExtend(std::uint32_t value, unsigned bits) {
    const auto sign = 1U << (bits - 1);
    return static_cast<std::int64_t>(value ^ sign) - sign;
}

std::uintptr_t branchTarget(std::uintptr_t pc, std::uint32_t word) {
    return pc + signExtend(word & 0x03ffffff, 26) * 4;
}

std::int64_t adrImmediate(std::uint32_t word) {
    return signExtend((((word >> 5) & 0x7ffff) << 2) | ((word >> 29) & 3), 21);
}

std::uintptr_t adrpTarget(std::uintptr_t pc, std::uint32_t word) {
    return (pc & kPageMask) + adrImmediate(word) * 4096;
}

std::uintptr_t pageOperandTarget(std::uintptr_t producer, std::uint32_t word, unsigned width) {
    return adrpTarget(producer, read<std::uint32_t>(producer)) + ((word >> 10) & 0xfff) * width;
}

std::uint32_t normalizedWord(Relocation kind, std::uint32_t word) {
    switch (kind) {
        case Relocation::Branch: return word & 0xfc000000;
        case Relocation::Address:
        case Relocation::Page: return word & 0x9f00001f;
        case Relocation::PageOffset: return word & 0xffc003ff;
    }
    return word;
}

bool validOperand(const dl_phdr_info& image, std::uintptr_t start, const RelocatedWord& reference) {
    const auto pc = start + reference.word * kInstructionBytes;
    const auto word = read<std::uint32_t>(pc);
    switch (reference.kind) {
        case Relocation::Branch:
            return mapped(image, branchTarget(pc, word), kInstructionBytes, reference.flags, true);
        case Relocation::Address:
            return mapped(image, pc + adrImmediate(word), 1, reference.flags);
        case Relocation::Page:
            return mappedPage(image, adrpTarget(pc, word), reference.flags);
        case Relocation::PageOffset:
            return mapped(image, pageOperandTarget(start + reference.producer * kInstructionBytes,
                                                    word, reference.width), reference.width, reference.flags);
    }
    return false;
}

bool matches(const dl_phdr_info& image, const Signature& signature, std::uintptr_t start) {
    const auto* reference = kRelocations + signature.relocations;
    const auto* end = reference + signature.relocationCount;
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned i = 0; i < signature.words; ++i) {
        auto word = read<std::uint32_t>(start + i * kInstructionBytes);
        if (reference != end && reference->word == i) {
            word = normalizedWord(reference->kind, word);
            ++reference;
        }
        for (unsigned shift = 0; shift < 32; shift += 8) {
            hash = (hash ^ ((word >> shift) & 0xff)) * 1099511628211ULL;
        }
    }
    if (hash != signature.hash) {
        return false;
    }
    for (reference = kRelocations + signature.relocations; reference != end; ++reference) {
        if (!validOperand(image, start, *reference)) {
            return false;
        }
    }
    return true;
}

struct UnwindTable {
    std::uintptr_t base = 0;
    std::uint32_t count = 0;

    std::uintptr_t owner(std::uintptr_t address) const {
        std::uint32_t first = 0;
        std::uint32_t last = count;
        while (first < last) {
            const auto middle = first + (last - first) / 2;
            if (function(middle) <= address) {
                first = middle + 1;
            } else {
                last = middle;
            }
        }
        return first ? function(first - 1) : 0;
    }

    std::uintptr_t function(std::uint32_t row) const {
        return base + read<std::int32_t>(base + 12 + std::size_t{row} * 8);
    }
};

UnwindTable unwindTable(const dl_phdr_info& image) {
    for (const auto& header : std::span(image.dlpi_phdr, image.dlpi_phnum)) {
        const auto base = image.dlpi_addr + header.p_vaddr;
        if (header.p_type != kGnuEhFrame || header.p_filesz < 12 ||
            !mapped(image, base, header.p_filesz, PF_R, true)) {
            continue;
        }
        // version 1, pcrel sdata4 pointer, udata4 count, datarel sdata4 rows
        if (read<std::uint32_t>(base) != 0x3b031b01) {
            return {};
        }
        const auto rows = read<std::uint32_t>(base + 8);
        if (rows && rows <= (header.p_filesz - 12) / 8) {
            return {base, rows};
        }
    }
    return {};
}

struct DiscoveryCandidate {
    HyosGlassProfile profile;
    bool ambiguous = false;
};

auto findWindows(const dl_phdr_info& image) {
    std::array<DiscoveryCandidate, kSignatureSets.size()> candidates{};
    for (const auto& header : std::span(image.dlpi_phdr, image.dlpi_phnum)) {
        if (header.p_type != PT_LOAD || (header.p_flags & kLoadFlags) != kCodeFlags || header.p_vaddr % 4) {
            continue;
        }
        const auto segment = image.dlpi_addr + header.p_vaddr;
        const auto bytes = static_cast<std::size_t>(header.p_filesz & ~std::uintptr_t{3});
        for (std::size_t offset = 0; offset < bytes; offset += kInstructionBytes) {
            const auto word = read<std::uint32_t>(segment + offset);
            auto entries = kAnchors[anchorBucket(word)];
            if (!entries) {
                continue;
            }
            std::uint8_t checked = 0;
            std::uintptr_t address = 0;
            for (std::size_t i = 0; entries; ++i, entries >>= 8) {
                const auto entry = static_cast<std::uint8_t>(entries);
                auto& candidate = candidates[i];
                if (!entry || candidate.ambiguous) {
                    continue;
                }
                const auto& signature = kSignatures[entry - 1];
                if (entry != checked) {
                    checked = entry;
                    address = 0;
                    const auto prefix = std::size_t{signature.anchorWord} * kInstructionBytes;
                    if (signature.anchor == word && offset >= prefix &&
                        signature.words * kInstructionBytes <= bytes - (offset - prefix)) {
                        const auto start = segment + offset - prefix;
                        if (matches(image, signature, start)) {
                            address = start + signature.entryWord * kInstructionBytes;
                        }
                    }
                }
                if (address) {
                    auto& site = candidate.profile.code[index(signature.site)];
                    candidate.ambiguous = site != 0;
                    site = address;
                }
            }
        }
    }
    return candidates;
}

bool resolveCalls(const dl_phdr_info& image, const SignatureSet& set, HyosGlassProfile& profile) {
    for (const auto& edge : kDerivedSites) {
        const auto source = profile.address(edge.source);
        if (!source) {
            return false;
        }
        const auto pc = source + edge.offset;
        const auto instruction = read<std::uint32_t>(pc);
        if ((instruction & 0xfc000000) != 0x94000000) {
            return false;
        }
        const auto address = branchTarget(pc, instruction);
        const auto& signature = set.signature(edge.target);
        const auto start = address - signature.entryWord * kInstructionBytes;
        if (!mapped(image, start, signature.words * kInstructionBytes, kCodeFlags, true) ||
            !matches(image, signature, start)) {
            return false;
        }
        profile.code[index(edge.target)] = address;
    }
    for (std::size_t i = 0; i < profile.code.size(); ++i) {
        const auto address = profile.code[i];
        if (!address) {
            return false;
        }
        for (std::size_t j = 0; j < i; ++j) {
            if (profile.code[j] == address) {
                return false;
            }
        }
    }
    for (const auto& edge : set.links) {
        const auto pc = profile.address(edge.source) + edge.offset;
        if (branchTarget(pc, read<std::uint32_t>(pc)) != profile.address(edge.target)) {
            return false;
        }
    }
    return true;
}

struct FragmentResource {
    std::string_view name;
    std::uint64_t binding;
};

bool matchesResources(const dl_phdr_info& image, std::uintptr_t binder,
                      std::span<const FragmentResource> resources) {
    // The stock binder passes a pointer to its refract descriptor in x3.
    // Atlas replacement also relies on the neighboring uniforms and samplers.
    constexpr auto kDescriptorStride = 0x20;
    constexpr auto kDescriptorPage = 0x1c;
    constexpr auto kDescriptorOffset = 0x20;
    const auto address = pageOperandTarget(binder + kDescriptorPage, read<std::uint32_t>(binder + kDescriptorOffset), 1);
    if (address % alignof(std::uintptr_t) ||
        !mapped(image, address, resources.size() * kDescriptorStride, PF_R | PF_W, true)) {
        return false;
    }
    for (const auto& expected : resources) {
        const auto descriptor = address + (&expected - resources.data()) * kDescriptorStride;
        const auto name = read<std::uintptr_t>(descriptor);
        if (read<std::uint64_t>(descriptor + 8) != expected.binding ||
            read<std::uint64_t>(descriptor + 16) != 0 ||
            read<std::uint64_t>(descriptor + 24) != expected.binding ||
            !mapped(image, name, expected.name.size() + 1, PF_R, true) ||
            std::memcmp(reinterpret_cast<const void*>(name), expected.name.data(), expected.name.size()) != 0 ||
            read<char>(name + expected.name.size()) != '\0') {
            return false;
        }
    }
    return true;
}

} // namespace

void* HyosGlassProfile::at(HyosSite site, std::size_t verifiedBytes) const {
    const auto& signature = kSignatureSets[signatureSet_].signature(site);
    return verifiedBytes <= (signature.words - signature.entryWord) * kInstructionBytes ? at(site) : nullptr;
}

const void* HyosGlassProfile::afterCall(HyosSite site, std::size_t instructionOffset) const {
    const auto* entry = at(site, instructionOffset + kInstructionBytes);
    if (!entry || instructionOffset % kInstructionBytes) {
        return nullptr;
    }
    const auto pc = reinterpret_cast<std::uintptr_t>(entry) + instructionOffset;
    const auto instruction = read<std::uint32_t>(pc);
    const bool call = (instruction & 0xfc000000) == 0x94000000 || (instruction & 0xfffffc1f) == 0xd63f0000;
    return call ? reinterpret_cast<const void*>(pc + kInstructionBytes) : nullptr;
}

HyosBackdropAbi HyosGlassProfile::backdropAbi() const {
    return kSignatureSets[signatureSet_].backdropAbi;
}

namespace {

HyosGlassProfile resolveProfile(const dl_phdr_info& image, const UnwindTable& unwind,
                                const SignatureSet& set, HyosGlassProfile profile) {
    if (!resolveCalls(image, set, profile)) {
        return {};
    }
    for (const auto& rule : set.owners) {
        if (unwind.owner(profile.address(rule.site)) != profile.address(rule.owner)) {
            return {};
        }
    }
    constexpr FragmentResource legacy[]{{"uRefractTex", 65}, {"uBgColorTex", 66},
                                        {"uSdfTex", 68}, {"uMaskTex", 67}, {"UBO", 64}};
    constexpr FragmentResource modern[]{{"uRefractTex", 65}, {"uSdfTex", 67}, {"uMaskTex", 66}, {"UBO", 64}};
    if (!matchesResources(image, profile.address(HyosSite::LegacyBindRefract), legacy) ||
        !matchesResources(image, profile.address(HyosSite::ModernBindRefract), modern)) {
        return {};
    }
    // ADRP followed by LDR D at +8 in the verified density computation.
    const auto densityUse = profile.address(HyosSite::DensityUse);
    const auto address = pageOperandTarget(densityUse, read<std::uint32_t>(densityUse + 8), sizeof(double));
    if (address % alignof(double) || !mapped(image, address, sizeof(double), PF_R | PF_W)) {
        return {};
    }
    profile.density = reinterpret_cast<const double*>(address);
    return profile;
}

} // namespace

HyosGlassProfile resolveHyosGlassProfile(const dl_phdr_info& image) {
    const auto unwind = unwindTable(image);
    if (!unwind.count) {
        return {};
    }
    const auto candidates = findWindows(image);
    HyosGlassProfile resolved;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if (!candidates[i].ambiguous) {
            auto profile = resolveProfile(image, unwind, kSignatureSets[i], candidates[i].profile);
            if (profile) {
                if (resolved) {
                    return {};
                }
                profile.signatureSet_ = i;
                resolved = profile;
            }
        }
    }
    return resolved;
}

} // namespace hyperapple
