#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build the HyOS Impeller shaders and verify their Vulkan interfaces."""

import argparse
import re
import struct
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "src" / "shaders"
KERNELS = ROOT / "src" / "glasmio_kernels.h"

GLASS_VARIANTS = (
    ("Legacy", 1, (64, 65, 66, 67, 68), (8, 12, 416, 420, 424)),
    ("Modern", 0, (64, 65, 66, 67),
     (8, 12, 352, 356, 360, 384, 400, 416, 424, 428, 432, 436, 440, 444, 448, 452, 456, 460)),
)


def kernel(header, name):
    pattern = rf'inline constexpr char {name}\[\] = R"GLASMIO_SKSL\((.*?)\)GLASMIO_SKSL";'
    match = re.search(pattern, header, re.DOTALL)
    if not match:
        raise ValueError(f"Missing Glasmio shader section {name}")
    return match[1]


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f"Expected one shader expression: {old}")
    return source.replace(old, new)


def glasmio_functions():
    header = KERNELS.read_text()
    sampling = kernel(header, "kNativeRegularHardwareSdrSampling")
    sampling = sampling.replace("content.eval(", "readAtlas(")
    optics = kernel(header, "kNativeAtlasMaterialFunctions")
    optics = replace_once(optics, "field.yz * displacement", "atlasDisplacement(field.yz, displacement)")
    completion = kernel(header, "kNativeGlassCompletionShaderBodyPrefixWithoutShadow")
    completion = replace_once(completion, "half4 main(float2 coordinate) {", "")
    parts = (
        sampling,
        optics,
        kernel(header, "kNativeGlassEdgeFunctions"),
        kernel(header, "kNativeCasdfHighlightMaskFunctions"),
        kernel(header, "kNativeVibrantColorMatrixFunctions"),
        kernel(header, "kNavigationMaterialEndpointNoFillNoTint"),
        kernel(header, "kNativePressGlowApplyFunctions"),
        completion,
    )
    source = re.sub(r"^uniform [^\n]*\n", "", "\n".join(parts), flags=re.MULTILINE)
    source = re.sub(r"\b(?:float|half)([234])\b", r"vec\1", source)
    return "// Generated from the pinned Glasmio shader functions.\n" + source


def spirv_instructions(words):
    if len(words) < 5 or words[0] != 0x07230203:
        raise ValueError("Expected a SPIR-V module")
    offset = 5
    while offset < len(words):
        word_count, opcode = divmod(words[offset], 1 << 16)
        if word_count == 0 or offset + word_count > len(words):
            raise ValueError("Invalid SPIR-V instruction length")
        yield opcode, words[offset + 1:offset + word_count]
        offset += word_count


def verify_interface(words, execution_model, expected_bindings, expected_offsets=None):
    bindings = {}
    descriptor_sets = {}
    offsets = {}
    entry_points = []
    pointers = {}
    variables = {}
    for opcode, args in spirv_instructions(words):
        if opcode == 15:  # OpEntryPoint
            name = struct.pack(f"<{len(args) - 2}I", *args[2:]).partition(b"\0")[0]
            entry_points.append((args[0], name))
        elif opcode == 32:  # OpTypePointer
            pointers[args[0]] = args[2]
        elif opcode == 59:  # OpVariable
            variables[args[1]] = args[0]
        elif opcode == 71:  # OpDecorate
            if args[1] == 33:  # Binding
                bindings[args[0]] = args[2]
            elif args[1] == 34:  # DescriptorSet
                descriptor_sets[args[0]] = args[2]
        elif opcode == 72 and args[2] == 35:  # OpMemberDecorate Offset
            offsets.setdefault(args[0], {})[args[1]] = args[3]

    actual_bindings = tuple(sorted(bindings.values()))
    if entry_points != [(execution_model, b"main")] or actual_bindings != expected_bindings:
        raise ValueError(f"Unexpected shader interface: {entry_points}, bindings {actual_bindings}")
    if any(descriptor_sets.get(binding) != 0 for binding in bindings):
        raise ValueError("The fragment resources must belong to descriptor set zero")
    if expected_offsets is not None:
        uniform_block = next(variable for variable, binding in bindings.items() if binding == 64)
        block_offsets = sorted(offsets[pointers[variables[uniform_block]]].values())
        if (*block_offsets[1:3], *block_offsets[-(len(expected_offsets) - 2):]) != expected_offsets:
            raise ValueError(f"Unexpected MiGlass UBO offsets: {block_offsets}")


def compile_module(glslc, spirv_val, includes, source, output, defines=()):
    subprocess.run([
        str(glslc), "--target-env=vulkan1.1", "-O", "-Werror",
        f"-I{includes}", *(f"-D{define}" for define in defines),
        "-o", str(output), str(source),
    ], check=True)
    if spirv_val:
        subprocess.run([str(spirv_val), "--target-env", "vulkan1.1", str(output)], check=True)
    data = output.read_bytes()
    return struct.unpack(f"<{len(data) // 4}I", data)


def word_array(name, words):
    lines = [f"inline constexpr std::uint32_t {name}[] = {{"]
    for offset in range(0, len(words), 8):
        lines.append("    " + " ".join(f"0x{word:08x}," for word in words[offset:offset + 8]))
    lines.append("};")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--glslc", type=Path, required=True, help="NDK shader compiler")
    parser.add_argument("--spirv-val", type=Path, help="SPIR-V validator (defaults to the one beside glslc)")
    parser.add_argument("--output", type=Path, required=True, help="Generated C++ header")
    parser.add_argument("--spirv-dir", type=Path, help="Also retain the compiled SPIR-V modules")
    args = parser.parse_args()
    validator = args.spirv_val or args.glslc.with_name("spirv-val")
    if not validator.is_file():
        validator = None
    arrays = []
    with TemporaryDirectory(prefix="hag-hyos-shaders-") as directory:
        temp = Path(directory)
        (temp / "hyos_glasmio.glsl").write_text(glasmio_functions())
        modules = args.spirv_dir or temp
        modules.mkdir(parents=True, exist_ok=True)
        for variant, legacy, bindings, offsets in GLASS_VARIANTS:
            words = compile_module(args.glslc, validator, temp, SHADERS / "hyos_glass.frag",
                                   modules / f"hyos_glass_{variant.lower()}.spv",
                                   [f"HYOS_GLASS_LEGACY={legacy}"])
            verify_interface(words, 4, bindings, offsets)  # Fragment
            arrays.append(word_array(f"kHyos{variant}GlassFragment", words))
        words = compile_module(args.glslc, validator, temp, SHADERS / "hyos_downsample.frag",
                               modules / "hyos_downsample.spv")
        verify_interface(words, 4, (64,))
        arrays.append(word_array("kHyosDownsampleFragment", words))
        words = compile_module(args.glslc, validator, temp, SHADERS / "hyos_fullscreen.vert",
                               modules / "hyos_fullscreen.spv")
        verify_interface(words, 0, ())  # Vertex
        arrays.append(word_array("kHyosFullscreenVertex", words))
    content = "\n\n".join([
        "// Generated by tools/build_hyos_shaders.py.\n// SPDX-License-Identifier: Apache-2.0",
        "#pragma once\n\n#include <cstdint>",
        "namespace hyperapple {",
        *arrays,
        "} // namespace hyperapple",
    ]) + "\n"
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if not args.output.exists() or args.output.read_text() != content:
        args.output.write_text(content)


if __name__ == "__main__":
    main()
