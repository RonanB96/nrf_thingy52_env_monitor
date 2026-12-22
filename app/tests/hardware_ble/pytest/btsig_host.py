"""Build and invoke the pinned generated btsig host decoder."""

from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[4]
DECODE_SRC = Path(__file__).resolve().parents[1] / "btsig_decode"
BUILD_DIR = REPO_ROOT / ".tmp" / "btsig-pc-decode"
DECODER = BUILD_DIR / "btsig_decode_live"
WEST_PIN = "d085ae2379224a9c288bd04b0442d96d0d9416b0"
MODULE_DIR = REPO_ROOT / "modules" / "lib" / "bluetooth-sig-python"


def _run(command: list[str], *, cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        command,
        cwd=cwd,
        check=True,
        text=True,
        capture_output=True,
    )


def ensure_generated_codecs() -> None:
    header = MODULE_DIR / "btsig" / "generated" / "temperature" / "include" / "btsig" / "temperature.h"
    pin = _run(["git", "-C", str(MODULE_DIR), "rev-parse", "HEAD"]).stdout.strip()
    if pin != WEST_PIN:
        raise RuntimeError(f"west module pin is {pin}, expected {WEST_PIN}")
    if header.is_file():
        return
    _run(
        [sys.executable, "-m", "tools.gss_ir.generate", "tools/gss_ir/characteristics.json"],
        cwd=MODULE_DIR,
    )
    _run(
        [sys.executable, "-m", "tools.gss_ir.emit_cpp", "tools/gss_ir/characteristics.json"],
        cwd=MODULE_DIR,
    )


def ensure_decoder() -> Path:
    ensure_generated_codecs()
    BUILD_DIR.mkdir(parents=True, exist_ok=True)
    cmake_cache = BUILD_DIR / "CMakeCache.txt"
    if not cmake_cache.is_file() or not DECODER.is_file():
        _run(
            [
                "cmake",
                "-S",
                str(DECODE_SRC),
                "-B",
                str(BUILD_DIR),
                "-G",
                "Ninja",
                f"-DPython3_EXECUTABLE={sys.executable}",
            ]
        )
        _run(["cmake", "--build", str(BUILD_DIR)])
    if not DECODER.is_file():
        raise RuntimeError(f"host decoder was not built at {DECODER}")
    return DECODER


def decode(*args: str) -> str:
    decoder = ensure_decoder()
    result = subprocess.run(
        [str(decoder), *args],
        check=False,
        text=True,
        capture_output=True,
    )
    output = (result.stdout or "") + (result.stderr or "")
    if result.returncode != 0:
        raise RuntimeError(f"btsig decode failed ({result.returncode}): {' '.join(args)}\n{output}")
    return result.stdout.strip()


def parse_fields(line: str) -> dict[str, str]:
    fields: dict[str, str] = {}
    for token in line.split():
        if "=" not in token:
            continue
        key, value = token.split("=", 1)
        fields[key] = value
    return fields


def cmake_available() -> bool:
    return os.access("/usr/bin/cmake", os.X_OK) or subprocess.run(
        ["cmake", "--version"],
        check=False,
        capture_output=True,
    ).returncode == 0
