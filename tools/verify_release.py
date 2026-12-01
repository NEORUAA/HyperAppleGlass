#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Verify release metadata and Android ELF load segment alignment."""

import json
import struct
import sys
from pathlib import Path
from zipfile import ZipFile


def verify_load_alignment(package, path):
    elf = package.read(path)
    if len(elf) < 64 or not elf.startswith(b"\x7fELF\x02\x01"):
        raise SystemExit(f"{path} is not a little-endian ELF64 binary")

    program_offset, = struct.unpack_from("<Q", elf, 32)
    entry_size, entry_count = struct.unpack_from("<HH", elf, 54)
    program_header = struct.Struct("<IIQQQQQQ")
    if entry_size != program_header.size or program_offset + entry_size * entry_count > len(elf):
        raise SystemExit(f"{path} has an invalid ELF program header table")

    page_size = 16 * 1024
    load_segments = 0
    for index in range(entry_count):
        segment_type, _, offset, address, _, _, _, alignment = program_header.unpack_from(
            elf, program_offset + index * entry_size
        )
        if segment_type != 1:  # PT_LOAD
            continue
        load_segments += 1
        if alignment < page_size or (address - offset) % page_size:
            raise SystemExit(f"{path} has a load segment without 16 KiB alignment")
    if load_segments == 0:
        raise SystemExit(f"{path} has no ELF load segments")


def main():
    root = Path(__file__).resolve().parents[1]
    archive = Path(sys.argv[1])
    metadata = json.loads((root / "update.json").read_text(encoding="utf-8"))
    with ZipFile(archive) as package:
        properties = package.read("module.prop").decode("utf-8")
        for path in ("zygisk/arm64-v8a.so", "system-packages", "clarity-shm"):
            verify_load_alignment(package, path)
    module = dict(line.split("=", 1) for line in properties.splitlines() if line)
    version = module["version"]
    raw_url = "https://raw.githubusercontent.com/NEORUAA/HyperAppleGlass/main"
    release_url = f"https://github.com/NEORUAA/HyperAppleGlass/releases/download/{version}"
    if (
        module["id"] != "hyperappleglass"
        or module["updateJson"] != f"{raw_url}/update.json"
        or metadata["version"] != version
        or type(metadata["versionCode"]) is not int
        or metadata["versionCode"] != int(module["versionCode"])
        or archive.name != f"HyperAppleGlass-{version}.zip"
        or metadata["zipUrl"] != f"{release_url}/{archive.name}"
        or metadata["changelog"] != f"{raw_url}/CHANGELOG.md"
        or not (root / "CHANGELOG.md").read_text(encoding="utf-8").startswith(f"# {version}\n")
    ):
        raise SystemExit("Module ZIP, update.json and CHANGELOG.md describe different releases")


if __name__ == "__main__":
    main()
