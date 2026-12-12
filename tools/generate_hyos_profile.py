#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate relocation-aware Impeller ABI signatures from reviewed ARM64 samples.

The coordinates below are used only to extract the audited code windows. The
module does not open this file or use those coordinates to locate code.
"""

import argparse
from bisect import bisect_right
from collections import Counter
from pathlib import Path
import struct

from capstone import CS_ARCH_ARM64, CS_GRP_CALL, CS_GRP_JUMP, CS_GRP_RET, CS_MODE_LITTLE_ENDIAN, Cs
from capstone.arm64 import ARM64_OP_IMM


# Name, two compact RVAs, extended RVA, shared-texture RVA, window length,
# and optional length for samples with extended backdrop arguments.
# Shared-texture sample: pandora OS4.0.10.0.XBLCNXM, system_ext/lib64/libhyper_os_flutter.so.
WINDOW_COORDINATES = (
    ("Render", 0xd69e00, 0xd5c3bc, 0xd73e18, 0xda1d50, 0x80),
    ("RenderGeometry", 0xd69e80, 0xd5c43c, 0xd73e98, 0xda1dd0, 0x90),
    ("RenderLegacyBackdrop", 0xd6ae30, 0xd5d3ec, 0xd74e48, 0xda2d80, 0x28),
    ("RenderDrawCall", 0xd6b984, 0xd5df40, 0xd7599c, 0xda38d4, 0x28),
    ("RenderPassDraw", 0xb556bc, 0xb48e00, 0xb5c338, 0xb8802c, 0x60),
    ("RenderPassVulkanDraw", 0xe016a4, 0xdf2b68, 0xe0b810, 0xe39dc4, 0x60),
    ("TextureGetSize", 0xdb2860, 0xda3ccc, 0xdbcaa0, 0xdeb298, 0xc),
    ("LegacyPipeline", 0xcf5064, 0xce7fc4, 0xcfefd4, 0xd2c2b8, 0x80),
    ("LegacyPipelineCaller", 0xd6ac84, 0xd5d240, 0xd74c9c, 0xda2bd4, 0x18),
    ("ModernPipeline", 0xcf5d54, 0xce8cb4, 0xcffcc4, 0xd2cfa8, 0x80),
    ("ModernPipelineCaller", 0xd6b588, 0xd5db44, 0xd755a0, 0xda34d8, 0x18),
    ("RegisterFunction", 0xe044bc, 0xdf5968, 0xe0e628, 0xe3cb94, 0x50),
    ("RegisterCreateShader", 0xe04608, 0xdf5ab4, 0xe0e774, 0xe3cce0, 0x3c),
    ("GetFunction", 0xe051cc, 0xdf6678, 0xe0f338, 0xe3d8a4, 0x50),
    ("ContextShaderLibrary", 0xd9ef68, 0xd903c0, 0xda91a8, 0xdd79a0, 0x24),
    ("SurfaceShaderLibrary", 0xd9f738, 0xd90b94, 0xda9978, 0xdd8170, 0x28),
    ("CopyDescriptor", 0xb5300c, 0xb46750, 0xb59728, 0xb85418, 0x60),
    ("DestroyDescriptor", 0xb53ef4, 0xb47638, 0xb5a610, 0xb86300, 0x60),
    ("AddShaderStage", 0xb54054, 0xb47798, 0xb5a770, 0xb86460, 0x60),
    ("ReplaceShaderStage", 0xb54114, 0xb47858, 0xb5a830, 0xb86520, 0x28),
    ("CreatePipelineHandle", 0xccd0cc, 0xcbffc0, 0xcd6c30, 0xd03f28, 0x68),
    ("PipelineHandleInit", 0xccd3c8, 0xcc02bc, 0xcd6f2c, 0xd04210, 0x50),
    ("WaitForPipeline", 0xcd96a0, 0xccc600, 0xce3674, 0xd10958, 0x50),
    ("DestroyPipelineHandle", 0xcd2e40, 0xcc5d34, 0xcdce14, 0xd0a0f8, 0x60),
    ("WaitForFuture", 0x711470, 0x704bbc, 0x717708, 0x71d310, 0x40),
    ("ReleaseReference", 0x6df804, 0x6d3b58, 0x6e4e60, 0x6ea868, 0x70),
    ("VulkanPipelineValid", 0xdf9c40, 0xdeb14c, 0xe03d40, 0xe32538, 0x8),
    ("DrawHyperMaterial", 0xc3c20c, 0xc2ff38, 0xc444e0, 0xc704cc, 0x68),
    ("FindGlassFilter", 0xc42840, 0xc3655c, 0xc4ac34, 0xc76cac, 0x68),
    ("BuildGlassTint", 0xc486cc, 0xc3c1c8, 0xc50ba8, 0xc7cfcc, 0xcc),
    ("SelectTintTexture", 0xc3fa94, 0xc337b4, 0xc47e2c, 0xc73df0, 0x94),
    ("SelectTintFromReflect", 0xc3fc0c, 0xc3392c, 0xc47fa8, 0xc73f60, 0x84),
    ("EmplaceBufferRange", 0xb6018c, 0xb538d0, 0xb66dec, 0xb92bd8, 0xcc),
    ("BindBufferRange", 0xe0260c, 0xdf3ad0, 0xe0c778, 0xe3ace4, 0x48),
    ("AcquireGlass", 0xc45964, 0xc39460, 0xc4dd74, 0xc79dec, 0x64),
    ("AcquireCaller", 0xc3f278, 0xc32f98, 0xc47624, 0xc735dc, 0x30),
    ("CaptureBounds", 0xc47020, 0xc3ab1c, 0xc4f504, 0xc7b660, 0x20),
    ("SetPipeline", 0xe00f04, 0xdf23c8, 0xe0b070, 0xe39630, 0x38),
    ("Downsample", 0xd12db4, 0xd05c40, 0xd1cd38, 0xd4a504, 0x60),
    ("DownsampleClosure", 0xd0ecbc, 0xd01b48, 0xd18c40, 0xd46110, 0x64),
    ("DownsampleSetPipeline", 0xd141f8, 0xd07084, 0xd1e17c, 0xd4b948, 0x20),
    ("DownsampleDraw", 0xd14988, 0xd07814, 0xd1e90c, 0xd4c0d8, 0x20),
    ("Emplace", 0xb5ff7c, 0xb536c0, 0xb66bdc, 0xb929c8, 0x50),
    ("LegacyEmplaceCaller", 0xd6b07c, 0xd5d638, 0xd75094, 0xda2fcc, 0x34),
    ("ModernEmplaceCaller", 0xd6b954, 0xd5df10, 0xd7596c, 0xda38a4, 0x34),
    ("LegacyBindRefract", 0xd6bd1c, 0xd5e2d8, 0xd75d34, 0xda3c6c, 0x50),
    ("LegacyBindCaller", 0xd6ae18, 0xd5d3d4, 0xd74e30, 0xda2d68, 0x30),
    ("ModernBindRefract", 0xd6c068, 0xd5e624, 0xd76080, 0xda3fb8, 0x50),
    ("ModernBindCaller", 0xd6b71c, 0xd5dcd8, 0xd75734, 0xda366c, 0x30),
    ("ContextDarkMode", 0xb528fc, 0xb46040, 0xb59018, 0xb84d24, 0x8),
    ("SurfaceDarkMode", 0xd9f5b0, 0xd90a0c, 0xda97f0, 0xdd7fe8, 0x10),
    ("ComposeTextures", 0xc76290, 0xc69694, 0xc7f704, 0xcabdd0, 0x78, 0x2b4),
    ("ComposeCaller", 0xc46ec0, 0xc3a9bc, 0xc4f3ac, 0xc7b4dc, 0x40),
    ("DirectRenderCaller", 0xc40488, 0xc341a8, 0xc48820, 0xc74888, 0x128),
    ("LayerAcquireCaller", 0xc35b80, 0xc298a4, 0xc40994, 0xc6c980, 0x38),
    ("LeaseTexture", 0xd90dcc, 0xd82224, 0xd9ade8, 0xdc9014, 0x5c, 0x68),
    ("RenewLease", 0xd91228, 0xd82680, 0xd9b24c, 0xdc9538, 0x60),
    ("FindTextureEntry", 0xd8f878, 0xd80cd0, 0xd99894, 0xdc7918, 0xf8),
    ("FindTextureCaller", 0xd8f84c, 0xd80ca4, 0xd99868, 0xdc78ec, 0x2c),
    ("DensityUse", 0xc45b24, 0xc39620, 0xc4df34, 0xc79fac, 0x28),
    ("QueryGlassCache", 0xc8461c, 0xc77a3c, 0xc8dc44, 0xcba990, 0x90, 0xd0),
    ("AcquireQueryCaller", 0xc45bd8, 0xc396d4, 0xc4e07c, 0xc7a184, 0x50),
    ("AcquireQueryMiss", 0xc45e30, 0xc3992c, 0xc4e2d4, 0xc7a3dc, 0x10),
    ("MaterialQueryCaller", 0xc3ee78, 0xc32b98, 0xc47218, 0xc731d0, 0x4c),
    ("MaterialQueryMiss", 0xc3f17c, 0xc32e9c, 0xc47528, 0xc734e0, 0xfc),
    ("TryGetGlassCache", 0xd629c8, 0xd54f84, 0xd6c9bc, 0xd9ac00, 0x48),
    ("SharedQueryCaller", 0xc3e994, 0xc326b4, 0xc46d1c, 0xc72cd4, 0x50),
    ("SharedQueryResult", 0xd62c28, 0xd551e4, 0xd6cc28, 0xd9accc, 0x24),
    ("PipelineLibraryUse", 0xe01c00, 0xdf30c4, 0xe0bd6c, 0xe3a2fc, 0x20),
    ("MakeSubpassWithFormat", 0xcd924c, 0xccc1ac, 0xce3220, 0xd10504, 0x338),
    ("StatusOrValue", 0xc32cd8, 0xc269fc, 0xc3aa08, 0xc669f4, 0x14),
    ("RenderTargetDestroy", 0xb565a0, 0xb49ce4, 0xb5d21c, 0xb89008, 0x40),
    ("TextureCopy", 0x6e170c, 0x6d5a50, 0x6e6d70, 0x6ec780, 0x8c),
    ("VulkanTextureValidate", 0xe11824, 0xe02ca0, 0xe1cbd8, 0xe4b158, 0x20),
    ("CreateOffscreenTarget", 0xb5740c, 0xb4ab50, 0xb5e088, 0xb89e74, 0x200),
    ("CreateCachedTarget", 0xd8c17c, 0xd7d7ac, 0xd961b8, 0xdc41c0, 0x300),
    ("CreateBlitPass", 0xb51e34, 0xb45578, 0xb58550, 0xb8425c, 0xcc),
    ("VulkanCreateBlitPass", 0xdce750, 0xdbfc78, 0xdd8840, 0xe07038, 0x50),
    ("BlitPassAddCopy", 0xb50894, 0xb43fd8, 0xb56fb0, 0xb82cbc, 0x190),
    ("VulkanCopy", 0xdca138, 0xdbb660, 0xdd4228, 0xe02a20, 0x468),
    ("VulkanShaderReadable", 0xdc9bd0, 0xdbb0f8, 0xdd3cc0, 0xe024b8, 0x158),
    ("VulkanEncodeBlits", 0x6b0b28, 0x6a5768, 0x6b5a28, 0x6bb428, 0x8),
    ("MipCopyCaller", 0xc74aac, 0xc67eb0, 0xc7df20, 0xcaa5ec, 0x68),
    ("MipFinishCaller", 0xc74bd4, 0xc67fd8, 0xc7e048, 0xcaa714, 0x40),
)


def profile_windows(sample_index):
    windows = []
    for name, compact, alternate, extended, shared, extent, *extra in WINDOW_COORDINATES:
        start = (compact, alternate, extended, shared)[sample_index]
        length = extra[0] if sample_index >= 2 and extra else extent
        if sample_index == 3 and name == "LeaseTexture":
            # Cover the indirect texture load, cache lookup and lease flags.
            length = 0x70
        windows.append((name, start, length))
    return windows


LOAD, EH_FRAME = 1, 0x6474E550
EXECUTABLE, WRITABLE, READABLE = 1, 2, 4
BRANCH_MASK = 0xFC000000
ADR_MASK = 0x9F00001F
PAGE_OFFSET_MASK = 0xFFC003FF
PAGE_ACCESS_WIDTH = {
    0x91000000: 1,  # ADD Xd, Xn, #imm12
    0x39400000: 1, 0x39000000: 1,  # LDRB/STRB
    0x79400000: 2, 0x79000000: 2,  # LDRH/STRH
    0xB9400000: 4, 0xB9000000: 4,  # LDR/STR W
    0xBD400000: 4, 0xBD000000: 4,  # LDR/STR S
    0xF9400000: 8, 0xF9000000: 8,  # LDR/STR X
    0xFD400000: 8, 0xFD000000: 8,  # LDR/STR D
    0x3DC00000: 16, 0x3D800000: 16,  # LDR/STR Q
}
DERIVED_SITES = {
    "LegacyPipeline": ("LegacyPipelineCaller", 0),
    "ModernPipeline": ("ModernPipelineCaller", 0),
    "LegacyBindRefract": ("LegacyBindCaller", 12),
    "ModernBindRefract": ("ModernBindCaller", 12),
}
ASSOCIATED_WINDOWS = (
    ("Render", "RenderGeometry", "RenderLegacyBackdrop", "RenderDrawCall", "LegacyPipelineCaller",
     "ModernPipelineCaller", "LegacyEmplaceCaller", "ModernEmplaceCaller", "LegacyBindCaller", "ModernBindCaller"),
    ("DrawHyperMaterial", "SelectTintTexture", "SelectTintFromReflect", "AcquireCaller", "DirectRenderCaller",
     "MaterialQueryCaller", "MaterialQueryMiss", "SharedQueryCaller"),
    ("RegisterFunction", "RegisterCreateShader"),
    ("AddShaderStage", "ReplaceShaderStage"),
    ("CreatePipelineHandle", "PipelineHandleInit"),
    ("AcquireGlass", "CaptureBounds", "DensityUse", "ComposeCaller", "AcquireQueryCaller", "AcquireQueryMiss"),
    ("Downsample", "DownsampleSetPipeline", "DownsampleDraw"),
    ("TryGetGlassCache", "SharedQueryResult"),
)


def sxt(value, bits):
    sign = 1 << (bits - 1)
    return (value ^ sign) - sign


def branch_target(word, pc):
    return pc + sxt(word & 0x03FFFFFF, 26) * 4


def hash_words(words):
    value = 0xCBF29CE484222325
    for word in words:
        for byte in struct.pack("<I", word):
            value = ((value ^ byte) * 0x100000001B3) & ((1 << 64) - 1)
    return value


def anchor_bucket(word):
    return ((word ^ (word >> 13)) * 0x9E3779B1 & 0xFFFFFFFF) >> 20


class Elf:
    def __init__(self, path):
        self.data = path.read_bytes()
        if self.data[:6] != b"\x7fELF\x02\x01" or struct.unpack_from("<H", self.data, 18)[0] != 183:
            raise ValueError("Expected a little-endian ARM64 ELF")
        offset = struct.unpack_from("<Q", self.data, 32)[0]
        stride, count = struct.unpack_from("<HH", self.data, 54)
        self.headers = [struct.unpack_from("<IIQQQQQQ", self.data, offset + i * stride) for i in range(count)]
        self.exec = [(file, addr, size) for kind, flags, file, addr, _, size, _, _ in self.headers
                     if kind == LOAD and flags == READABLE | EXECUTABLE]
        eh = next(h for h in self.headers if h[0] == EH_FRAME)
        _, _, file, addr, _, size, _, _ = eh
        if self.data[file:file + 4] != b"\x01\x1b\x03\x3b":
            raise ValueError("Unexpected Impeller unwind table encoding")
        count = struct.unpack_from("<I", self.data, file + 8)[0]
        if count > (size - 12) // 8:
            raise ValueError("Truncated Impeller unwind table")
        self.function_starts = [addr + struct.unpack_from("<i", self.data, file + 12 + i * 8)[0]
                                for i in range(count)]

    def owner(self, addr):
        position = bisect_right(self.function_starts, addr)
        return self.function_starts[position - 1] if position else None

    def code(self, addr, size):
        for file, start, extent in self.exec:
            if start <= addr <= start + extent - size:
                offset = file + addr - start
                return self.data[offset:offset + size]
        raise ValueError(f"Not executable: {addr:#x}+{size:#x}")

    def flags(self, addr, size):
        for kind, flags, _, start, _, _, extent, _ in self.headers:
            if kind == LOAD and start <= addr <= start + extent - size:
                return flags
        return None

    def page_flags(self, page):
        # A segment may begin inside the referenced page.
        for kind, flags, _, start, _, _, extent, _ in self.headers:
            if kind == LOAD and start < page + 4096 and page < start + extent:
                return flags
        return None

    def occurrences(self, word):
        needle = struct.pack("<I", word)
        for file, start, size in self.exec:
            pos = self.data.find(needle, file, file + size)
            while pos >= 0:
                if (pos - file) % 4 == 0:
                    yield start + pos - file
                pos = self.data.find(needle, pos + 1, file + size)


def signature(elf, dis, start, size):
    words = [word for (word,) in struct.iter_unpack("<I", elf.code(start, size))]
    instructions = list(dis.disasm(elf.code(start, size), start))
    if len(instructions) != len(words):
        raise ValueError(f"Cannot decode window at {start:#x}")
    targets = {insn.operands[-1].imm for insn in instructions
               if insn.id and insn.group(CS_GRP_JUMP) and insn.operands[-1].type == ARM64_OP_IMM}
    pages = {}
    refs = {}
    masks = [0xFFFFFFFF] * len(words)
    for i, (word, insn) in enumerate(zip(words, instructions)):
        pc = insn.address
        if pc in targets or not insn.id:
            pages.clear()
        if not insn.id:
            continue
        rn = (word >> 5) & 31
        rd = word & 31
        width = PAGE_ACCESS_WIDTH.get(word & 0xFFC00000)
        if width and rn in pages:
            producer, page = pages[rn]
            target = page + ((word >> 10) & 0xFFF) * width
            if elf.flags(target, width) is not None:
                masks[i] = PAGE_OFFSET_MASK
                refs[i] = (producer, "PageOffset", elf.flags(target, width), width)
        if word & 0x7C000000 == 0x14000000:
            target = branch_target(word, pc)
            if elf.owner(target) != elf.owner(pc) and elf.flags(target, 4) == READABLE | EXECUTABLE:
                masks[i] = BRANCH_MASK
                refs[i] = (i, "Branch", READABLE | EXECUTABLE, 4)
        elif word & 0x1F000000 == 0x10000000 and rd != 31:
            immediate = sxt(((word >> 5) & 0x7FFFF) << 2 | ((word >> 29) & 3), 21)
            if word & 0x80000000:
                page = (pc & ~0xFFF) + immediate * 4096
                flags = elf.page_flags(page)
                if flags is not None:
                    masks[i] = ADR_MASK
                    refs[i] = (i, "Page", flags, 0)
            else:
                flags = elf.flags(pc + immediate, 1)
                if flags is not None:
                    masks[i] = ADR_MASK
                    refs[i] = (i, "Address", flags, 1)
        for reg in insn.regs_access()[1]:
            name = {"fp": "x29", "lr": "x30"}.get(insn.reg_name(reg), insn.reg_name(reg))
            if name.startswith(("x", "w")) and name[1:].isdigit():
                pages.pop(int(name[1:]), None)
        if i in refs and refs[i][1] == "Page":
            pages[rd] = (i, page)
        if any(insn.group(group) for group in (CS_GRP_JUMP, CS_GRP_CALL, CS_GRP_RET)):
            pages.clear()
    return words, masks, refs


def generate_profile(elf, windows, preferred=()):
    dis = Cs(CS_ARCH_ARM64, CS_MODE_LITTLE_ENDIAN)
    dis.detail = True
    dis.skipdata = True
    by_name = {name: start for name, start, _ in windows}
    for root, *members in ASSOCIATED_WINDOWS:
        if any(elf.owner(by_name[child]) != by_name[root] for child in members):
            raise ValueError(f"Unexpected unwind owner for one of {members}: expected {root}")
    for target, (source, displacement) in DERIVED_SITES.items():
        branch = by_name[source] + displacement
        instruction = struct.unpack("<I", elf.code(branch, 4))[0]
        if instruction & BRANCH_MASK != 0x94000000 or branch_target(instruction, branch) != by_name[target]:
            raise ValueError(f"Expected {source} to call {target}")
    by_address = {start: name for name, start, _ in windows}
    preferred_anchors = {row[0]: (row[3], row[1]) for row in preferred}
    used_buckets = set()
    anchor_counts = Counter()
    # Raw loads and mapped sections may contain other copies. Select discriminating,
    # exact opcodes and verify each normalized window has one aligned match.
    entries, links, owners = [], [], []
    for name, site, extent in windows:
        matches = []
        for extra in range(0, 72, 8):
            start = site - extra // 2
            words, masks, operands = signature(elf, dis, start, extent + extra)
            options = [(i, word) for i, word in enumerate(words)
                       if masks[i] == 0xFFFFFFFF and anchor_bucket(word) not in used_buckets]
            if not options:
                continue
            for _, word in options:
                if word not in anchor_counts:
                    anchor_counts[word] = elf.data.count(struct.pack("<I", word))
            preferred_anchor = preferred_anchors.get(name)
            ai, aw = min(options, key=lambda option: (option != preferred_anchor, anchor_counts[option[1]]))
            normalized = [word & mask for word, mask in zip(words, masks)]
            matches = []
            for address in elf.occurrences(aw):
                try:
                    candidate = elf.code(address - ai * 4, len(words) * 4)
                except ValueError:
                    continue
                if all((word & mask) == expected for (word,), mask, expected in
                       zip(struct.iter_unpack("<I", candidate), masks, normalized)):
                    matches.append(address - ai * 4)
            if name in DERIVED_SITES or matches == [start]:
                break
        else:
            raise ValueError(f"No unique shape for {name}: {[hex(m) for m in matches]}")
        used_buckets.add(anchor_bucket(aw))
        refs = tuple(f"    {{{i}, {producer}, Relocation::{kind}, {flags}, {width}}},"
                     for i, (producer, kind, flags, width) in operands.items())
        for i, word in enumerate(words):
            if word & 0x7C000000 == 0x14000000:
                target = by_address.get(branch_target(word, start + i * 4))
                if target is not None and target != name:
                    links.append(f"    {{HyosSite::{name}, HyosSite::{target}, {start + i * 4 - site}}},")
        owner = by_address.get(elf.owner(site))
        if owner:
            owners.append(f"    {{HyosSite::{name}, HyosSite::{owner}}},")
        entries.append((name, aw, hash_words(normalized), ai, extra // 8, len(words), refs))
    return entries, tuple(links), tuple(owners)


def write_profiles(output, profiles):
    shapes = {}
    relocation_blocks = {}
    refs, entries = [], []
    for profile, (_, windows, _, _) in profiles.items():
        for window in windows:
            if window in shapes:
                continue
            name, anchor, digest, ai, entry_word, words, relocations = window
            if relocations not in relocation_blocks:
                relocation_blocks[relocations] = len(refs)
                refs.extend(relocations)
            first = relocation_blocks[relocations]
            shapes[window] = len(entries)
            entries.append(f"    {{HyosSite::{name}, 0x{anchor:08x}U, 0x{digest:016x}ULL, "
                           f"{ai}, {entry_word}, {words}, {first}, {len(relocations)}}},")
    if len(shapes) >= 255:
        raise ValueError("The packed search table allows at most 254 distinct windows")
    output.write("constexpr RelocatedWord kRelocations[]{\n" + "\n".join(refs) + "\n};\n")
    output.write("constexpr Signature kSignatures[]{\n" + "\n".join(entries) + "\n};\n")

    seen_tables = {}
    for profile, (abi, windows, links, owners) in profiles.items():
        output.write(f"namespace {profile} {{\n")
        output.write(f"constexpr auto kBackdropAbi = HyosBackdropAbi::{abi};\n")
        output.write("constexpr std::uint8_t kSignatureIndices[]{\n")
        indices = list(shapes[window] for window in windows)
        for offset in range(0, len(indices), 16):
            output.write("    " + ", ".join(map(str, indices[offset:offset + 16])) + ",\n")
        output.write("};\n")
        for type_name, name, values in (("ControlFlow", "kControlFlow", links),
                                        ("FunctionOwner", "kFunctionOwners", owners)):
            key = name, values
            if owner := seen_tables.get(key):
                output.write(f"constexpr auto& {name} = {owner}::{name};\n")
            else:
                seen_tables[key] = profile
                output.write(f"constexpr {type_name} {name}[]{{\n" + "\n".join(values) + "\n};\n")
        output.write("}\n")
        print(f"Generated {profile} ABI: {len(windows)} windows, {len(links)} call edges and {len(owners)} unwind checks")
    print(f"Shared {len(shapes)} signature windows across all profiles")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path, help="Primary sample with compact backdrop arguments")
    parser.add_argument("output", type=Path)
    parser.add_argument("--alternate-elf", type=Path, required=True, help="Alternate sample with compact backdrop arguments")
    parser.add_argument("--extended-elf", type=Path, required=True, help="Sample with extended backdrop arguments")
    parser.add_argument("--shared-texture-elf", type=Path, required=True,
                        help="Sample with shared texture leases and a sixth shared cache argument")
    args = parser.parse_args()
    compact = generate_profile(Elf(args.elf), profile_windows(0))
    alternate = generate_profile(Elf(args.alternate_elf), profile_windows(1), compact[0])
    extended = generate_profile(Elf(args.extended_elf), profile_windows(2), compact[0])
    shared = generate_profile(Elf(args.shared_texture_elf), profile_windows(3), extended[0])
    with args.output.open("w") as output:
        output.write("// SPDX-License-Identifier: Apache-2.0\n"
                     "// Generated by tools/generate_hyos_profile.py.\n"
                     "#ifdef HYPERAPPLE_HYOS_SITE\n")
        output.writelines(f"HYPERAPPLE_HYOS_SITE({name})\n" for name, *_ in WINDOW_COORDINATES)
        output.write("#else\nconstexpr ControlFlow kDerivedSites[]{\n")
        for target, (source, displacement) in DERIVED_SITES.items():
            output.write(f"    {{HyosSite::{source}, HyosSite::{target}, {displacement}}},\n")
        output.write("};\n")
        write_profiles(output, {"compact": ("Compact", *compact), "compactAlternate": ("Compact", *alternate),
                                "extended": ("Extended", *extended), "sharedTexture": ("SharedTexture", *shared)})
        output.write("#endif\n")


if __name__ == "__main__":
    main()
