#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Verify that the packaged module and its update feed use the same release."""

import json
import sys
from pathlib import Path
from zipfile import ZipFile


def main():
    root = Path(__file__).resolve().parents[1]
    archive = Path(sys.argv[1])
    metadata = json.loads((root / "update.json").read_text(encoding="utf-8"))
    with ZipFile(archive) as package:
        properties = package.read("module.prop").decode("utf-8")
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
