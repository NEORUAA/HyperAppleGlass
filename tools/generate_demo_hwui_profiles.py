#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate relocation-aware ABI checks from reviewed AArch64 libhwui images."""

import argparse
from collections import Counter, defaultdict
from dataclasses import dataclass
import lzma
from pathlib import Path
import struct

from capstone import CS_ARCH_ARM64, CS_GRP_BRANCH_RELATIVE, CS_GRP_CALL, CS_GRP_JUMP, CS_GRP_RET, CS_MODE_LITTLE_ENDIAN, Cs
from capstone.arm64 import ARM64_OP_IMM


SYMBOLS = {
    "onMakeBackground": "_ZN7android10uirenderer12skiapipeline7MiGlass16onMakeBackgroundEP18GrRecordingContext5sk_spI7SkImageEfPNS1_10MiMaterialE",
    "onDrawBackground": "_ZN7android10uirenderer12skiapipeline7MiGlass16onDrawBackgroundEP8SkCanvash",
    "onMakeCustom": "_ZN7android10uirenderer12skiapipeline13MiGlassCustom12onMakeCustomEP18GrRecordingContext5sk_spI7SkImageEPNS1_10MiMaterialEh",
    "drawImageClock": "_ZN13MiGlassFilter14drawImageClockEP8SkCanvasRK6SkRectS4_RK15ContainerExtendRK5sk_spI7SkImageESC_SC_SC_R7SkPaintRK18MiGlassFilterParam",
    "stringCreate": "_ZN8SkStringC1EPKcm",
    "stringDestroy": "_ZN8SkStringD1Ev",
    "effectCreate": "_ZN15SkRuntimeEffect13MakeForShaderE8SkString",
    "effectResultDestroy": "_ZN15SkRuntimeEffect6ResultD2Ev",
    "effectMakeShader": "_ZNK15SkRuntimeEffect10makeShaderE5sk_spIK6SkDataE6SkSpanIKNS_8ChildPtrEEPK8SkMatrix",
    "dataMakeWithCopy": "_ZN6SkData12MakeWithCopyEPKvm",
    "paintDestroy": "_ZN7SkPaintD1Ev",
    "paintSetShader": "_ZN7SkPaint9setShaderE5sk_spI8SkShaderE",
    "paintSetBlendMode": "_ZN7SkPaint12setBlendModeE11SkBlendMode",
    "canvasDrawRect": "_ZN8SkCanvas8drawRectERK6SkRectRK7SkPaint",
    "imageMakeShader": "_ZNK7SkImage10makeShaderE10SkTileModeS0_RK17SkSamplingOptionsPK8SkMatrix",
    "imageMakeRawShader": "_ZNK7SkImage13makeRawShaderE10SkTileModeS0_RK17SkSamplingOptionsPK8SkMatrix",
    "surfaceRenderTarget": "_ZN10SkSurfaces12RenderTargetEP18GrRecordingContextN5skgpu8BudgetedERK11SkImageInfoi15GrSurfaceOriginPK14SkSurfacePropsbb",
    "surfaceGetCanvas": "_ZN9SkSurface9getCanvasEv",
    "surfaceSnapshot": "_ZN9SkSurface17makeImageSnapshotEv",
    "releaseShader": "_ZN5sk_spI8SkShaderED2Ev",
    "releaseImage": "_ZN5sk_spIK7SkImageED2Ev",
    "releaseData": "_ZN5sk_spIK6SkDataED2Ev",
    "releaseSurface": "_ZN5sk_spI9SkSurfaceED2Ev",
    "clearEffect": "_ZN7android10uirenderer12skiapipeline7MiGlass11clearEffectEv",
    "clearCustomEffect": "_ZN7android10uirenderer12skiapipeline13MiGlassCustom11clearEffectEv",
    "destroyGlass": "_ZN7android10uirenderer12skiapipeline7MiGlassD2Ev",
    "canvasSave": "_ZN8SkCanvas4saveEv",
    "canvasRestoreToCount": "_ZN8SkCanvas14restoreToCountEi",
    "canvasClipPath": "_ZN8SkCanvas8clipPathERK6SkPath8SkClipOpb",
    "canvasDrawImageRectSubset": "_ZN8SkCanvas13drawImageRectEPK7SkImageRK6SkRectS5_RK17SkSamplingOptionsPK7SkPaintNS_17SrcRectConstraintE",
    "paintCreate": "_ZN7SkPaintC1Ev",
    "paintSetAlphaf": "_ZN7SkPaint9setAlphafEf",
    "imageInfoMakeWH": "_ZNK11SkImageInfo6makeWHEii",
    "imageInfoDestroy": "_ZN11SkImageInfoD2Ev",
    "matrixSet9": "_ZN8SkMatrix4set9EPKf",
    "pathDataAsRRect": "_ZNK10SkPathData7asRRectEv",
    "canvasImageInfo": "_ZNK8SkCanvas9imageInfoEv",
    "colorSpaceIsSrgb": "_ZNK12SkColorSpace6isSRGBEv",
    "snapshotCaller": "_ZN7android10uirenderer11StretchMask4drawEP18GrRecordingContextRKNS0_13StretchEffectERK6SkRectPNS0_12skiapipeline15SkiaDisplayListEP8SkCanvas",
    "snapshotBody": "_ZN14SkSurface_Base14refCachedImageEv",
    "surfaceReleaseCaller": "_ZNK8SkPixmap11scalePixelsERKS_RK17SkSamplingOptions",
    "containerLayout": "_ZN7android10uirenderer12skiapipeline21MiBackgroundBlurBlend18updateVisibleBoundEP8SkCanvas",
    "containerCleanup": "_ZN7android10uirenderer12skiapipeline21MiBackgroundBlurBlend13clearResourceEv",
    "outlineAccess": "_ZNK7android10uirenderer10RenderNode17getClippedOutlineERK6SkRect",
    "outlinePath": "_ZNK7android10uirenderer7Outline7getPathEv",
    "imageLayout": "_ZN12SkImage_BaseC2ERK11SkImageInfoj",
    "recordingContextBody": "_ZN13MiGlassFilter9drawImageEP8SkCanvasRK6SkRectS4_RK15ContainerExtendRK5sk_spI7SkImageESC_SC_SC_R7SkPaintRK18MiGlassFilterParamb",
    "setBackgroundBlurRadius": "_ZN7androidL47android_view_RenderNode_setBackgroundBlurRadiusEli",
    "createRenderNode": "_ZN7androidL30android_view_RenderNode_createEP7_JNIEnvP8_jobjectP8_jstring",
    "getRenderNodeId": "_ZN7androidL35android_view_RenderNode_getUniqueIdEl",
    "shaderReleaseCaller": "_ZN9SkShaders13SweepGradientE7SkPointffRK10SkGradientPK8SkMatrix",
    "imageReleaseCaller": "_ZN9SkRecords9DrawAtlasD2Ev",
}

# These functions have identical or very short wrappers. Require a call from a
# semantically known caller as well as validating the resolved wrapper's code.
# A target must appear before any edges that use it as a caller.
EDGES = {
    "imageMakeShader": "onMakeBackground",
    "imageMakeRawShader": "drawImageClock",
    "surfaceSnapshot": "snapshotCaller",
    "snapshotBody": "surfaceSnapshot",
    "releaseSurface": "surfaceReleaseCaller",
    "outlinePath": "outlineAccess",
    "recordingContextBody": "onDrawBackground",
    "releaseShader": "shaderReleaseCaller",
    "releaseImage": "imageReleaseCaller",
}
# Linker folding can leave only the SkImage name for the common refcount
# destructor. Check its complete body and require the shader-specific caller.
FOLDED_RELEASE_SYMBOL = "_ZN5sk_spI7SkImageED2Ev"
FOLDED_RELEASE_CODE = bytes.fromhex(
    "5f2403d5 000040f9 400000b5 c0035fd6"  # Load sk_sp pointer and return on null.
    "08200091 09008012 0801e9b8 1f050071"  # Atomic decrement at object +8.
    "61ffff54 080040f9 100940f9 00021fd6"  # Dispose via the virtual slot at +16.
)
# HyperRoundCorners hooks the beginning of drawImage. Only its untouched body
# establishes the virtual slot used by the cached raw-snapshot fallback.
ENTRY_SKIP = {"recordingContextBody": 32}
JNI = ("setBackgroundBlurRadius", "createRenderNode", "getRenderNodeId")

# These instructions witness fields read directly by glass_hooks.cpp and
# demo_renderer.cpp. Alternatives preserve field offsets under known register
# allocation and inlining changes. Match full function bodies at runtime.
# In the nested owner chain, another object also has a field at +0xb8.
# Match the ordered dereferences to distinguish the material owner's state.
ABI_OWNER_CHAINS = (
    (0xF9400808, 0x1E204008, 0x1E211000, 0x1E331003, 0xF9400009, 0xAA0203F8, 0xF9405D14,
     0xF81E83A1, 0xAA0003F3, 0xF9402129, 0x910683FC, 0x910223FA, 0xBD441681, 0xBD441284,
     0xBD441A85, 0xF9407E88),
    (0xF9400808, 0x9104A3E0, 0xF9405D08, 0xF9407D08),
)
ABI_LAYOUT_WITNESSES = {
    "onDrawBackground": {
        "normal and processed image": ((0xF8428E88, 0xF8430EA8),),
        "owner RenderNode and native outline": ((0xF9400508, 0x9102E100), (0xF9400528, 0x9102E100)),
        "outline clipping and clip bounds": ((0x394696E8, 0x9112F2E8), (0x39469748, 0x9112F348)),
        "alternate destination and source": (
            (0x39457EE8, 0x52800608, 0x910102E2), (0x39457F48, 0x52800608, 0x91010342),
        ),
        "material parameters": ((0x91104129,), (0x91104108,)),
        "container extension and mask": ((0x91147104, 0x910F6107), (0x91147124, 0x910F6127)),
    },
    "drawImageClock": {
        "Custom glass opacity and refraction depth": ((0xFD402740, 0xBD404F40),),
        "Custom glass background mix and color adjustment": (
            (0xFC43C340, 0xFC484341, 0x2D518740), (0xFC43C340, 0xFC484341, 0x2D518B41),
        ),
        "Custom glass clip bounds": ((0xFC4ACF40,),),
    },
    "containerLayout": {
        "container extension position and scale": ((0xB9052509, 0xB9052909, 0xBD052D00),),
    },
    "containerCleanup": {
        "container raw snapshot and mask": (
            (0xF941EAD4, 0xF901EADF, 0xF941ED14, 0xF901ED1F),
            (0xF941EAA0, 0xF901EABF, 0xF941ED00, 0xF901ED1F),
        ),
    },
    "outlineAccess": {
        "RenderNode outline": ((0x9102E000,),),
    },
    "outlinePath": {
        "outline mode, path and has-path byte": ((0xB9400409, 0x91008000, 0x3940C00A),),
        "outline bounds and radius": ((0x3CC08101, 0xBD401900), (0x3CC08102, 0xBD401900)),
    },
    "imageLayout": {
        "SkImage reference count, dimensions and generation ID": (
            (0xB9000808, 0xF9001268, 0xB9003260), (0xB9000808, 0xF9001008, 0xB9003002),
        ),
    },
    "createRenderNode": {
        "RenderNode name": ((0x9100C2A0,),),
    },
    "getRenderNodeId": {
        "RenderNode unique ID": ((0xF9401400,),),
    },
}
ADDRESS_OPERANDS = {
    0x91000000: 1,  # ADD X
    0x39400000: 1,  # LDRB W
    0x79400000: 2,  # LDRH W
    0xB9400000: 4,  # LDR W
    0xB9800000: 4,  # LDRSW X
    0xBD400000: 4,  # LDR S
    0xF9400000: 8,  # LDR X
    0xFD400000: 8,  # LDR D
    0x3DC00000: 16,  # LDR Q
    0x39000000: 1,  # STRB W
    0xB9000000: 4,  # STR W
    0xF9000000: 8,  # STR X
}
STORES = {0x39000000, 0xB9000000, 0xF9000000}


def sections(data):
    if data[:6] != b"\x7fELF\x02\x01" or struct.unpack_from("<H", data, 18)[0] != 183:
        raise ValueError("Expected a little-endian AArch64 ELF")
    offset = struct.unpack_from("<Q", data, 40)[0]
    stride, count, name_index = struct.unpack_from("<HHH", data, 58)
    headers = [struct.unpack_from("<IIQQQQIIQQ", data, offset + i * stride) for i in range(count)]
    names = headers[name_index][4]
    return {data[names + h[0]:data.index(b"\0", names + h[0])].decode(): h for h in headers}


def section(data, header):
    return data[header[4]:header[4] + header[5]]


def load_segments(data):
    offset = struct.unpack_from("<Q", data, 32)[0]
    stride, count = struct.unpack_from("<HH", data, 54)
    for index in range(count):
        kind, flags, _, address, _, _, size, _ = struct.unpack_from("<IIQQQQQQ", data, offset + index * stride)
        if kind == 1 and flags & 4:
            yield address, address + size, flags & 7


def symbols(data, headers, table, strings):
    if table not in headers:
        return
    string_data = section(data, headers[strings])
    for name, info, _, index, address, extent in struct.iter_unpack("<IBBHQQ", section(data, headers[table])):
        if info & 15 == 2 and index and extent:
            symbol = string_data[name:string_data.index(b"\0", name)].decode()
            yield symbol.split(".__uniq.", 1)[0], (address, extent)


def sign_extend(value, bits):
    sign = 1 << (bits - 1)
    return (value ^ sign) - sign


def is_branch(word):
    return word & 0x7C000000 == 0x14000000


def is_address(word):
    return word & 0x1F000000 == 0x10000000


def branch_target(word, address):
    return address + sign_extend(word & 0x03FFFFFF, 26) * 4


def relocatable_data(code, address, segments, disassembler):
    instructions = list(disassembler.disasm(code, address))
    if len(instructions) != len(code) // 4:
        raise ValueError(f"Could not decode function at {address:#x}")
    targets = {i.operands[-1].imm for i in instructions
               if i.id and i.group(CS_GRP_BRANCH_RELATIVE) and i.operands[-1].type == ARM64_OP_IMM}
    # Link a low-12 use only to an ADRP proven to reach it in the same straight-line block.
    pages = {}
    for i in instructions:
        pc = i.address
        if pc in targets or not i.id:
            pages.clear()
        if not i.id:
            continue
        word = struct.unpack("<I", i.bytes)[0]
        source = (word >> 5) & 31
        opcode = word & 0xFFC00000
        width = ADDRESS_OPERANDS.get(opcode)
        if width and source in pages:
            producer, page = pages[source]
            target = page + ((word >> 10) & 0xFFF) * width
            for start, end, flags in segments:
                if start <= target and target + width <= end and (opcode not in STORES or flags & 2):
                    yield pc - address, producer - address, flags
                    break
        for register in i.regs_access()[1]:
            name = i.reg_name(register)
            name = {"fp": "x29", "lr": "x30"}.get(name, name)
            if name.startswith(("x", "w")) and name[1:].isdigit():
                pages.pop(int(name[1:]), None)
        if word & 0x9F000000 == 0x90000000 and word & 31 != 31:
            pages[word & 31] = (pc, i.operands[1].imm)
        if any(i.group(group) for group in (CS_GRP_JUMP, CS_GRP_CALL, CS_GRP_RET)):
            pages.clear()


def fingerprint(code, references):
    relocated = {offset for offset, _, _ in references}
    result = 0xCBF29CE484222325
    for i, (word,) in enumerate(struct.iter_unpack("<I", code)):
        offset = i * 4
        if offset in relocated:
            word &= ~0x003FFC00
        elif is_branch(word) and not 0 <= branch_target(word, offset) < len(code):
            word &= 0xFC000000
        elif is_address(word):
            word &= 0x9F00001F
        for byte in struct.pack("<I", word):
            result = ((result ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return result


@dataclass(frozen=True)
class Recipe:
    extent: int
    anchor_offset: int
    anchor: int
    hash: int
    data_references: tuple


def inspect(path):
    data = path.read_bytes()
    headers = sections(data)
    segments = list(load_segments(data))
    text = section(data, headers[".text"])
    text_address = headers[".text"][3]
    by_name = defaultdict(set)
    for entry in symbols(data, headers, ".dynsym", ".dynstr"):
        by_name[entry[0]].add(entry[1])
    if ".gnu_debugdata" in headers:
        mini = lzma.decompress(section(data, headers[".gnu_debugdata"]))
        for entry in symbols(mini, sections(mini), ".symtab", ".strtab"):
            by_name[entry[0]].add(entry[1])
    for entry in symbols(data, headers, ".symtab", ".strtab"):
        by_name[entry[0]].add(entry[1])

    addresses, codes = {}, {}
    for role, name in SYMBOLS.items():
        folded_release = role == "releaseShader" and not by_name[name]
        if folded_release:
            name = FOLDED_RELEASE_SYMBOL
        if role == "recordingContextBody" and not by_name[name]:
            # The filter overload without the trailing bool still establishes the
            # same virtual call. This function is inspected and never invoked.
            name = name.removesuffix("b")
        if len(by_name[name]) != 1:
            raise ValueError(f"{path}: expected one symbol for {role}, got {by_name[name]}")
        address, extent = by_name[name].pop()
        skip = ENTRY_SKIP.get(role, 0)
        address += skip
        extent -= skip
        start = address - text_address
        if not 0 <= start <= len(text) - extent or not 4 <= extent <= 0xFFFF or extent % 4:
            raise ValueError(f"{path}: invalid extent for {role}")
        addresses[role] = address
        codes[role] = text[start:start + extent]
        if folded_release and codes[role] != FOLDED_RELEASE_CODE:
            raise ValueError(f"{path}: unverified folded Skia release routine")
    owner_words = tuple(word for (word,) in struct.iter_unpack("<I", codes["onMakeBackground"]))
    if not any(owner_words[i:i + len(chain)] == chain
               for chain in ABI_OWNER_CHAINS for i in range(len(owner_words) - len(chain) + 1)):
        raise ValueError(f"{path}: unverified onMakeBackground layout for material owner, state and container")
    for role, witnesses in ABI_LAYOUT_WITNESSES.items():
        words = Counter(word for (word,) in struct.iter_unpack("<I", codes[role]))
        for label, alternatives in witnesses.items():
            if not any(not (Counter(required) - words) for required in alternatives):
                raise ValueError(f"{path}: unverified {role} layout for {label}")

    disassembler = Cs(CS_ARCH_ARM64, CS_MODE_LITTLE_ENDIAN)
    disassembler.detail = True
    disassembler.skipdata = True
    refs = {role: tuple(relocatable_data(code, addresses[role], segments, disassembler)) for role, code in codes.items()}
    pairs = {}
    for role, code in codes.items():
        if role in EDGES or role in JNI:
            continue
        relocated = {offset for offset, _, _ in refs[role]}
        pairs[role] = [(i, struct.unpack_from("<Q", code, i)[0]) for i in range(0, min(len(code) - 7, 256), 4)
                       if i not in relocated and i + 4 not in relocated and
                       all(not is_branch(word) and not is_address(word) for word in struct.unpack_from("<II", code, i))]
    anchors = {word for pairs_ in pairs.values() for _, word in pairs_}
    counts = Counter()
    words = struct.iter_unpack("<I", text)
    previous = next(words)[0]
    for (word,) in words:
        pair = previous | word << 32
        if pair in anchors:
            counts[pair] += 1
        previous = word

    recipes = {}
    for role, code in codes.items():
        at, anchor = min(pairs[role], key=lambda pair: (counts[pair[1]], pair[0])) if role in pairs else (0, 0)
        recipes[role] = Recipe(len(code), at, anchor, fingerprint(code, refs[role]), refs[role])
    edges = []
    for target, source in EDGES.items():
        skip = ENTRY_SKIP.get(target, 0)
        offsets = [4 * i for i, (word,) in enumerate(struct.iter_unpack("<I", codes[source]))
                   if is_branch(word) and branch_target(word, addresses[source] + 4 * i) == addresses[target] - skip]
        if not offsets:
            raise ValueError(f"{path}: missing verified caller {source} -> {target}")
        # One witness is sufficient. The whole caller is verified before this edge is used.
        edges.append((source, target, min(offsets), skip, recipes[source].hash))
    body = tuple(word for (word,) in struct.iter_unpack("<I", codes["recordingContextBody"]))
    dispatches = []
    for i in range(len(body) - 4):
        load, move_arg, load_slot, call, store_result = body[i:i + 5]
        if (load, move_arg, call, store_result) == (0xF9400028, 0xAA0103E0, 0xD63F0100, 0xAA0003F5) and \
                load_slot & 0xFFC003FF == 0xF9400108:
            slot = (load_slot >> 10) & 0xFFF
            if 0 < slot <= 31:
                dispatches.append((recipes["recordingContextBody"].hash, slot * 8))
    if len(dispatches) != 1:
        raise ValueError(f"{path}: expected one verified recordingContext dispatch")
    return recipes, edges, dispatches[0]


def render(images):
    recipes = {role: list(dict.fromkeys(image[0][role] for image in images)) for role in SYMBOLS}
    edges = list(dict.fromkeys(edge for _, items, _ in images for edge in items))
    edge_order = {role: i for i, role in enumerate(EDGES)}
    edges.sort(key=lambda edge: edge_order[edge[1]])
    dispatches = list(dict.fromkeys(image[2] for image in images))
    references = []
    ranges = {(): (0, 0)}
    for variants in recipes.values():
        for recipe in variants:
            key = recipe.data_references
            if key not in ranges:
                ranges[key] = len(references), len(key)
                references.extend(key)
    lines = ["// Generated by tools/generate_demo_hwui_profiles.py.", "constexpr std::array kDataReferences{"]
    for consumer, producer, flags in references:
        lines.append(f"    DataReference{{{consumer}, {producer}, {flags}}},")
    lines.extend(["};", "constexpr std::array kCodeRecipes{"])
    for role, variants in recipes.items():
        for recipe in variants:
            index, count = ranges[recipe.data_references]
            lines.append(f"    CodeRecipe{{Function::{role}, {recipe.anchor_offset}, 0x{recipe.anchor:016x}ULL, "
                         f"{recipe.extent}, 0x{recipe.hash:016x}ULL, {index}, {count}}},")
    lines.extend(["};", "constexpr std::array kCallerEdges{"])
    for source, target, offset, skip, source_hash in edges:
        lines.append(f"    CallerEdge{{Function::{source}, Function::{target}, {offset}, {skip}, 0x{source_hash:016x}ULL}},")
    lines.extend(["};", "constexpr std::array kRecordingContextSites{"])
    for body_hash, offset in dispatches:
        lines.append(f"    RecordingContextSite{{0x{body_hash:016x}ULL, {offset}}},")
    return "\n".join([*lines, "};", ""])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("images", nargs="+", type=Path)
    args = parser.parse_args()
    args.output.write_text(render([inspect(path) for path in args.images]))


if __name__ == "__main__":
    main()
