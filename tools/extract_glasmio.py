#!/usr/bin/env python3
"""Export the pinned Glasmio Materials shader fragments from a local Git checkout."""

import argparse
from functools import cache
from hashlib import sha256
from pathlib import Path
import re
import subprocess


REVISION = "f56a534e8881f91fdfd2563fac1a85653ce3be0f"
LICENSE_SHA256 = "cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30"
SOURCE_ROOT = "glasmio-glass/src/main/java/io/github/neoruaa/glasmio/glass/"
REFRACTION = "render/optics/NativeGlassRefraction.kt"
EDGES = "render/highlight/NativeGlassEdges.kt"
HIGHLIGHT = "render/highlight/HighlightStyle.kt"
COLOR_SPACE = "render/GlassColorSpace.kt"
VIBRANT = "render/highlight/NativeVibrantColorMatrix.kt"
FILTER = "NavigationGlassFilter.kt"
MIP = "NativeGlassMipPyramid.kt"
COMPLETION = "NativeGlassCompletion.kt"
FACE = "NavigationMaterialRenderer.kt"
SDF = "render/optics/GlassSdf.kt"

EXPORTS = {
    "NativeGlassRefractionFunctions": REFRACTION,
    "NativeGlassEdgeFunctions": EDGES,
    "NativeCasdfHighlightMaskFunctions": HIGHLIGHT,
    "GlassColorSpaceShaderFunctions": COLOR_SPACE,
    "NativeAtlasMaterialFunctions": FILTER,
    "GlassSdfShader": SDF,
    "NativeDefaultFieldShader": FILTER,
    "NativeVibrantColorMatrixFunctions": VIBRANT,
    "NativeAtlasRawColorFunctions": MIP,
    "NativeAtlasManagedColorFunctions": MIP,
    "NativeGlassAtlasSamplingFunctions": MIP,
    "NativeGlassAtlasManagedSamplingFunctions": MIP,
    "NativeMipAtlasDownsampleShader": MIP,
    "NativeMipAtlasManagedDownsampleShader": MIP,
    "NativeGlassCompletionShaderBodyPrefixWithoutShadow": COMPLETION,
    "NativeGlassCompletionAfterTintMaskWithoutShadow": COMPLETION,
    "NativeGlassCompletionOriginalSuffixWithoutShadow": COMPLETION,
    "NativeGlassCompletionShaderSuffix": COMPLETION,
    "NativePressGlowApplyFunctions": "PressHighlightRenderer.kt",
}

RAW = r'"""(.*?)"""'
TERM = re.compile(f"{RAW}|([A-Za-z_]\\w*)", re.DOTALL)
DELIMITER = "GLASMIO_SKSL"


def remove_prefix(text, prefix, name):
    if not text.startswith(prefix):
        raise ValueError(f"{name} no longer has its expected shader prefix")
    return text[len(prefix):]


def cpp_float(value):
    if value in ("true", "false"):
        return "1.0f" if value == "true" else "0.0f"
    return value if "." in value else value[:-1] + ".0f"


class Glasmio:
    def __init__(self, checkout):
        self.checkout = checkout
        if sha256(self.git_file("LICENSE")).hexdigest() != LICENSE_SHA256:
            raise ValueError("Glasmio's Apache-2.0 license differs from the pinned copy")

    def git_file(self, path):
        return subprocess.check_output(
            ["git", "--no-replace-objects", "-C", str(self.checkout), "show", f"{REVISION}:{path}"],
            stderr=subprocess.PIPE,
        )

    @cache
    def source(self, path):
        return self.git_file(SOURCE_ROOT + path).decode("utf-8")

    @cache
    def constant(self, name, path, chain=()):
        if name in chain:
            raise ValueError(f"Cyclic shader constant reference: {' -> '.join((*chain, name))}")
        source = self.source(path)
        declaration = re.compile(
            rf"^[ \t]*(?:(?:internal|private|public) )?(?:const )?val {name}\s*=\s*",
            re.MULTILINE,
        )
        declarations = list(declaration.finditer(source))
        if len(declarations) != 1:
            raise ValueError(f"Expected one declaration of {name} in {path}")
        cursor = declarations[0].end()
        parts = []
        while True:
            term = TERM.match(source, cursor)
            if term is None:
                raise ValueError(f"Unsupported expression in {path}: {name}")
            literal, reference = term.groups()
            if reference is not None:
                literal = self.constant(reference, EXPORTS.get(reference, path), (*chain, name))
            if "$" in literal:
                raise ValueError(f"Unsupported template interpolation in {path}: {name}")
            parts.append(literal)
            tail = re.match(r"\s*\+\s*", source[term.end():])
            if tail is None:
                if source[term.end():].partition("\n")[0].strip():
                    raise ValueError(f"Unexpected expression suffix in {path}: {name}")
                return "".join(parts)
            cursor = term.end() + tail.end()

    def endpoint(self):
        source = self.source(FACE)
        declaration = (
            "private fun buildEndpointOnlyNativeShaderFunctions(prefix: String, "
            "hasFills: Boolean, hasTint: Boolean): String = "
        )
        if source.count(declaration) != 1 or (
            'EndpointTargetNoFillNoTint by lazy { buildEndpointOnlyNativeShaderFunctions('
            '"", hasFills = false, hasTint = false) }'
        ) not in source:
            raise ValueError("Cannot locate the untinted, unfilled Glasmio endpoint")
        expression = source.split(declaration, 1)[1].split("\n\nprivate val EndpointTarget", 1)[0]
        pattern = (
            RAW + r' \+ \(if \(hasFills\) ' + RAW + r' else ""\) \+ ' + RAW
            + r' \+ \(if \(hasFills\) ' + RAW + r' else ""\) \+ ' + RAW
            + r' \+ \(if \(hasTint\) ' + RAW + r' else ""\) \+ "\\n"'
        )
        match = re.fullmatch(pattern, expression, re.DOTALL)
        if not match:
            raise ValueError("Unsupported Glasmio endpoint expression")
        return "".join(match.group(index) for index in (1, 3, 5)).replace("${prefix}", "") + "\n"

    def regular_atlas(self, color):
        source = self.source(MIP)
        layout = re.search(
            r"private val NativeAtlasRegularSamplingFunctions: Array<Array<Lazy<String>>> by lazy "
            r"{\n    val lookup = " + RAW + r"\n    nativeAtlasSamplingVariants\(lookup\)\n}",
            source,
            re.DOTALL,
        )
        expected_index = {"Raw": 0, "Managed": 1}[color]
        getter = {"Raw": "Sdr", "Managed": "Managed"}[color]
        required = (
            f"nativeRegularHardware{getter}Sampling: String get() = "
            f"NativeAtlasRegularSamplingFunctions[1][{expected_index}].value",
            f"{expected_index} -> NativeAtlas{color}ColorFunctions",
            "1 -> NativeAtlasHardwareLinearSamplingBody",
            "colors + NativeAtlasSamplingUniforms + lookup + body",
        )
        if layout is None or not all(line in source for line in required):
            raise ValueError("Unsupported Glasmio hardware atlas sampling layout")
        sampling = (
            self.constant(f"NativeAtlas{color}ColorFunctions", MIP)
            + self.constant("NativeAtlasSamplingUniforms", MIP)
            + layout[1]
            + self.constant("NativeAtlasHardwareLinearSamplingBody", MIP)
        )
        # HyperAppleGlass builds an integer-packed mip strip with level zero
        # at the origin and never uses the separately positioned two-rate layout.
        return (sampling.replace("uniform float4 nativeAtlasRects[32];\n", "")
                .replace("return nativeAtlasRects[0]", "return float4(0.0, 0.0, nativeAtlasBaseSize)")
                .replace("    if (level == 1 && nativeAtlasLastLevel < 0.0) return nativeAtlasRects[1];\n", ""))

    def compute13tap(self):
        match = re.search(
            r"val Compute13Tap = NativeGlassMipKernel\(\n(.*?)\n[ \t]*\)",
            self.source(MIP), re.DOTALL,
        )
        if not match:
            raise ValueError("Cannot locate the Glasmio Compute13Tap uniform values")
        entries = [re.fullmatch(r"\s*(\w+) = ((?:\d*\.?\d+)f|true|false),", line)
                   for line in match[1].splitlines()]
        if not all(entries):
            raise ValueError("Unsupported Glasmio Compute13Tap uniform values")
        fields = {entry[1]: entry[2] for entry in entries}
        groups = {
            "Offsets": ("innerOffset", "outerOffset"),
            "Weights": ("centerWeight", "innerWeight", "diagonalWeight", "outerWeight"),
            "Mode": ("outputGridOffsets", "halfArithmetic", "flushSmallRgb"),
        }
        if set(fields) != {field for group in groups.values() for field in group}:
            raise ValueError("Unexpected Glasmio Compute13Tap uniform configuration")
        return {
            "Compute13Tap" + name: tuple(cpp_float(fields[field]) for field in group)
            for name, group in groups.items()
        }

    def texture_downsample(self, managed):
        source = self.source(MIP)
        grid = re.search(
            r"private fun nativeMipTextureGridFunctions\(\n[^)]*?\): String = "
            + RAW + r' \+ \(if \(clampToZero\) ' + RAW + r' else ""\) \+ ' + RAW
            + r' \+ \(if \(clampToZero\) "" else ' + RAW
            + r'\) \+ \(if \(hardwareLinear\) ' + RAW
            + r" else if \(sharedManagedLoop\) " + RAW + r" else " + RAW + r"\) \+ " + RAW,
            source, re.DOTALL,
        )
        kernel = re.search(
            r"private fun nativeMipTextureKernelFunctions\(\n[^)]*?\): String =\n"
            r"    NativeMipKernelUniforms \+ " + RAW
            + r" \+ \(if \(halfArithmetic\) \(if \(sharedManagedLoop\) NativeMipHalfKernelManagedLoopBody "
            r"else NativeMipHalfKernelBody\) \+\n"
            r'        \(if \(flushSmallRgb\) NativeMipHalfKernelFlush else ""\) \+ "    return value;\\n"\n'
            r'    else NativeMipFloatKernelBody\) \+ "\}\\n"',
            source, re.DOTALL,
        )
        main = re.search(
            r"private fun nativeMipTextureDownsampleMain\(outputGridOffsets: Boolean\): String = " + RAW,
            source, re.DOTALL,
        )
        output_grid = '${if (outputGridOffsets) "nativeMipOutputSize" else "nativeMipLevelSize"}'
        if not grid or not kernel or not main or main[1].count(output_grid) != 1:
            raise ValueError("Unsupported Glasmio Compute13Tap texture-stage shader")
        return (
            self.constant("NativeAtlasManagedColorFunctions" if managed else "NativeAtlasRawColorFunctions", MIP)
            + "".join(grid[index] for index in (1, 3, 4, 5, 8))
            + self.constant("NativeMipKernelUniforms", MIP)
            + kernel[1]
            + self.constant("NativeMipHalfKernelManagedLoopBody" if managed else "NativeMipHalfKernelBody", MIP)
            + self.constant("NativeMipHalfKernelFlush", MIP)
            + "    return value;\n}\n"
            + main[1].replace(output_grid, "nativeMipOutputSize")
        )


def generate(glasmio):
    kernels = {name: glasmio.constant(name, path) for name, path in EXPORTS.items()}
    # At the clear endpoint the min/max contribution still needs the fill pair.
    material = kernels["NativeAtlasMaterialFunctions"]
    fill_test = "nativeAtlasRadii.y > 0.0 && nativeAtlasFillWeights.z > 0.0"
    if material.count(fill_test) != 1:
        raise ValueError("Cannot locate the material fill test")
    kernels["NativeAtlasMaterialFunctions"] = material.replace(fill_test,
        "nativeAtlasRadii.y > 0.0 &&\n        (nativeAtlasFillWeights.x > 0.0 || "
        "nativeAtlasFillWeights.y > 0.0 || nativeAtlasFillWeights.z > 0.0)")
    kernels["NativeAtlasMaterialFunctionsBody"] = remove_prefix(
        kernels["NativeAtlasMaterialFunctions"],
        kernels["NativeGlassRefractionFunctions"],
        "NativeAtlasMaterialFunctions",
    )
    # The HWUI face and highlight preserve opaque alpha. Only a translucent
    # sample or partial silhouette coverage needs the unrefracted backdrop.
    completion = kernels["NativeGlassCompletionAfterTintMaskWithoutShadow"]
    original_test = "coverage != 1.0 || filtered.a != 1.0 || highlightMask > 0.0 || key > .000001"
    if completion.count(original_test) != 1:
        raise ValueError("Cannot locate the completion backdrop sample")
    kernels["NativeGlassCompletionAfterTintMaskWithoutShadow"] = completion.replace(
        original_test, "coverage != 1.0 || filtered.a != 1.0",
    )
    prefix = "".join(kernels[name] for name in (
        "NativeGlassEdgeFunctions", "NativeCasdfHighlightMaskFunctions", "NativeVibrantColorMatrixFunctions",
    ))
    kernels["NativeGlassCompletionShaderPrefixBody"] = remove_prefix(
        glasmio.constant("NativeGlassCompletionShaderPrefix", COMPLETION), prefix, "NativeGlassCompletionShaderPrefix",
    )
    kernels["NavigationMaterialEndpointNoFillNoTint"] = glasmio.endpoint()
    kernels["NativeRegularHardwareSdrSampling"] = glasmio.regular_atlas("Raw")
    kernels["NativeRegularHardwareManagedSampling"] = glasmio.regular_atlas("Managed")
    kernels["NativeMipTextureSdrDownsampleShader"] = glasmio.texture_downsample(managed=False)
    kernels["NativeMipTextureManagedDownsampleShader"] = glasmio.texture_downsample(managed=True)

    declarations = [
        "// SPDX-License-Identifier: Apache-2.0",
        "// Generated by tools/extract_glasmio.py. Do not edit.",
        "// Shader source from Glasmio and its contributors, licensed under Apache 2.0.",
        f"// https://github.com/NEORUAA/Glasmio/tree/{REVISION}",
        "#pragma once",
        "",
        "namespace hyperapple::glasmio {",
        "",
        f'inline constexpr char kSourceRevision[] = "{REVISION}";',
    ]
    for name, kernel in kernels.items():
        if not kernel or "$" in kernel or "\x00" in kernel or f'){DELIMITER}"' in kernel:
            raise ValueError(f"Cannot represent {name} as a literal C++ shader string")
        declarations.append(f'\ninline constexpr char k{name}[] = R"{DELIMITER}({kernel}){DELIMITER}";')
    for name, values in glasmio.compute13tap().items():
        declarations.append(f"\ninline constexpr float k{name}[] = {{{', '.join(values)}}};")
    declarations.append("\n} // namespace hyperapple::glasmio\n")
    return "\n".join(declarations)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkout", type=Path, help="Glasmio Git checkout")
    parser.add_argument("output", type=Path, help="Output C++ header")
    args = parser.parse_args()
    try:
        args.output.write_bytes(generate(Glasmio(args.checkout)).encode("utf-8"))
    except subprocess.CalledProcessError as error:
        parser.exit(1, error.stderr.decode("utf-8"))
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")
    print(f"{args.output} from Glasmio {REVISION}")


if __name__ == "__main__":
    main()
