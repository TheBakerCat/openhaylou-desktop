#!/usr/bin/env python3
# Copyright (c) 2026 Oleg Mishlanov
# SPDX-License-Identifier: BSD-3-Clause
"""
OpenHaylou Desktop Studio — Host-agnostic cross-compilation orchestrator.

Works identically on macOS, Linux, and Windows (Python 3.8+, no external deps).

Usage:
  python3 scripts/cross_build.py --doctor
  python3 scripts/cross_build.py --target macos-arm64
  python3 scripts/cross_build.py --target all --build-type Release
  python3 scripts/cross_build.py --target linux-x64 --container auto
"""

import argparse
import os
import platform
import shutil
import subprocess
import sys
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
DESKTOP_DIR = SCRIPT_DIR.parent
REPO_ROOT = DESKTOP_DIR
BUILD_ROOT = DESKTOP_DIR / "build"

TARGETS = [
    "macos-arm64", "macos-x64", "macos-universal",
    "windows-x64", "windows-arm64",
    "linux-x64", "linux-arm64",
]

HOST_OS = platform.system()   # Darwin, Linux, Windows
HOST_ARCH = platform.machine()  # arm64, x86_64, AMD64, aarch64


def find_exe(*names):
    """Return the first executable found in PATH, or None."""
    for name in names:
        path = shutil.which(name)
        if path:
            return path
    return None


def run_cmd(cmd, **kwargs):
    """Run a command and return (returncode, stdout)."""
    result = subprocess.run(
        cmd, capture_output=True, text=True, timeout=120, **kwargs
    )
    return result.returncode, result.stdout.strip(), result.stderr.strip()


def detect_cmake():
    """Find cmake and ninja."""
    cmake = find_exe("cmake")
    ninja = find_exe("ninja", "ninja-build")
    return cmake, ninja


def detect_target_readiness(target):
    """Return (ready: bool, detail: str, fix: str) for a given target."""
    cmake, ninja = detect_cmake()
    if not cmake:
        return False, "cmake not found", "Install CMake: https://cmake.org/download/"
    if not ninja:
        return False, "ninja not found", "Install Ninja: pip install ninja"

    if target.startswith("macos"):
        if HOST_OS == "Darwin":
            xcode = find_exe("xcrun")
            if xcode:
                return True, f"Native AppleClang + Xcode ({HOST_ARCH})", ""
            return False, "Xcode CLT missing", "xcode-select --install"
        # Non-macOS: need osxcross
        oxc = os.environ.get("OSXCROSS_ROOT", "")
        if oxc and Path(oxc).is_dir():
            return True, f"osxcross at {oxc}", ""
        return False, "osxcross not found", (
            "Install osxcross: https://github.com/tpoechtrager/osxcross\n"
            "  Then: export OSXCROSS_ROOT=/path/to/osxcross"
        )

    if target.startswith("windows"):
        arch = "x86_64" if "x64" in target else "aarch64"
        prefix = f"{arch}-w64-mingw32"
        compiler = find_exe(f"{prefix}-g++", f"{prefix}-clang++")
        if compiler:
            vcpkg = os.environ.get("VCPKG_ROOT", "")
            note = f" + vcpkg at {vcpkg}" if vcpkg else " (no vcpkg; deps needed)"
            return True, f"{compiler}{note}", ""
        if HOST_OS == "Windows":
            msvc = find_exe("cl")
            if msvc:
                return True, f"MSVC cl.exe", ""
        fix = {
            "Darwin": f"brew install mingw-w64" if arch == "x86_64" else "Install llvm-mingw",
            "Linux": f"sudo apt install g++-mingw-w64-{arch.replace('_', '-')}",
            "Windows": "Install Visual Studio with C++ workload",
        }.get(HOST_OS, f"Install {prefix}-g++")
        return False, f"{prefix} cross-compiler not found", fix

    if target.startswith("linux"):
        arch = "x86_64" if "x64" in target else "aarch64"
        if HOST_OS == "Linux":
            native = (
                (arch == "x86_64" and HOST_ARCH in ("x86_64", "AMD64")) or
                (arch == "aarch64" and HOST_ARCH in ("aarch64", "arm64"))
            )
            if native:
                gcc = find_exe("g++", "clang++")
                if gcc:
                    return True, f"Native {gcc}", ""
            # Cross on Linux
            prefix = f"{arch}-linux-gnu"
            cross = find_exe(f"{prefix}-g++", f"{prefix}-clang++")
            if cross:
                return True, f"Cross: {cross}", ""
            return False, f"{prefix}-g++ not found", f"sudo apt install g++-{prefix}"
        # macOS / Windows: need container
        container = find_exe("docker", "podman", "lima")
        if container:
            return True, f"Container mode ({container})", ""
        return False, "No container runtime", (
            "Install Docker Desktop or podman for Linux cross-builds from "
            f"{HOST_OS}"
        )

    return False, "Unknown target", ""


def doctor():
    """Print readiness report for all targets."""
    cmake, ninja = detect_cmake()
    print(f"Host: {HOST_OS} {HOST_ARCH}")
    print(f"CMake: {cmake or 'NOT FOUND'}")
    print(f"Ninja: {ninja or 'NOT FOUND'}")
    print()

    all_ok = True
    for t in TARGETS:
        ready, detail, fix = detect_target_readiness(t)
        icon = "✓" if ready else "✗"
        print(f"  {icon} {t:20s}  {detail}")
        if fix:
            for line in fix.split("\n"):
                print(f"    → {line}")
        if not ready:
            all_ok = False

    print()
    if all_ok:
        print("All targets ready!")
    else:
        print("Some targets need setup (see → hints above).")
    return 0 if all_ok else 1


def build_native_cmake(target, build_type, clean):
    """Configure and build using CMake presets."""
    cmake, ninja = detect_cmake()
    if not cmake:
        print("ERROR: cmake not found", file=sys.stderr)
        return 1
    if not ninja:
        print("WARNING: ninja not found, CMake will use default generator", file=sys.stderr)

    build_dir = BUILD_ROOT / target
    if clean and build_dir.exists():
        shutil.rmtree(build_dir)

    # Configure
    cmd = [cmake, "--preset", target, f"-DCMAKE_BUILD_TYPE={build_type}"]
    print(f"[configure] {' '.join(cmd)}")
    rc = subprocess.run(cmd, cwd=str(DESKTOP_DIR)).returncode
    if rc != 0:
        return rc

    # Build
    cmd = [cmake, "--build", "--preset", target]
    print(f"[build] {' '.join(cmd)}")
    return subprocess.run(cmd, cwd=str(DESKTOP_DIR)).returncode


def build_container_linux(target, build_type, clean, container_mode):
    """Build Linux target inside a Docker/podman/lima container."""
    container = find_exe("docker", "podman")
    if not container:
        print("ERROR: No container runtime (docker/podman) found", file=sys.stderr)
        return 1

    arch = "x86_64" if "x64" in target else "aarch64"
    docker_arch = "amd64" if arch == "x86_64" else "arm64"

    build_dir = BUILD_ROOT / target
    if clean and build_dir.exists():
        shutil.rmtree(build_dir)
    build_dir.mkdir(parents=True, exist_ok=True)

    image = f"openhaylou-desktop-build-{target}"
    dockerfile = (
        f"FROM --platform=linux/{docker_arch} ubuntu:24.04\n"
        "RUN apt-get update && apt-get install -y --no-install-recommends \\\n"
        "    cmake ninja-build g++ pkg-config \\\n"
        "    libsdl3-dev libcairo2-dev libfreetype-dev libharfbuzz-dev \\\n"
        "    && rm -rf /var/lib/apt/lists/*\n"
        'WORKDIR /src\n'
    )

    # Build container image
    print(f"[container] Building image {image} (linux/{docker_arch})...")
    proc = subprocess.run(
        [container, "build", "--platform", f"linux/{docker_arch}",
         "-t", image, "-f", "-", "."],
        input=dockerfile, text=True, cwd=str(REPO_ROOT),
    )
    if proc.returncode != 0:
        print("ERROR: Container image build failed", file=sys.stderr)
        return proc.returncode

    # Run build inside container
    cmd = [
        container, "run", "--rm",
        "--platform", f"linux/{docker_arch}",
        "-v", f"{REPO_ROOT}:/src:ro",
        "-v", f"{build_dir}:/build",
        image,
        "bash", "-c",
        f"cmake -S /src -B /build -G Ninja "
        f"-DCMAKE_BUILD_TYPE={build_type} && "
        f"cmake --build /build"
    ]
    print(f"[container] Running build...")
    return subprocess.run(cmd).returncode


def build_target(target, build_type, clean, container_mode):
    """Build a single target."""
    ready, detail, fix = detect_target_readiness(target)
    if not ready:
        # For Linux targets from non-Linux hosts, try container mode
        if target.startswith("linux") and HOST_OS != "Linux" and container_mode != "never":
            print(f"[{target}] No native toolchain; trying container mode...")
            return build_container_linux(target, build_type, clean, container_mode)
        print(f"ERROR: Target {target} not ready: {detail}", file=sys.stderr)
        if fix:
            print(f"  Fix: {fix}", file=sys.stderr)
        return 1

    # For Linux from non-Linux, prefer container unless toolchain is set up
    if (target.startswith("linux") and HOST_OS != "Linux" and
            container_mode in ("auto", "always")):
        return build_container_linux(target, build_type, clean, container_mode)

    return build_native_cmake(target, build_type, clean)


def main():
    parser = argparse.ArgumentParser(
        description="OpenHaylou Desktop Studio cross-compilation orchestrator"
    )
    parser.add_argument("--doctor", action="store_true",
                        help="Check readiness for all targets")
    parser.add_argument("--target", type=str, default="",
                        help=f"Build target ({', '.join(TARGETS)}, or 'all')")
    parser.add_argument("--build-type", type=str, default="Release",
                        choices=["Debug", "Release", "RelWithDebInfo", "MinSizeRel"])
    parser.add_argument("--clean", action="store_true",
                        help="Remove existing build directory before configuring")
    parser.add_argument("--container", type=str, default="auto",
                        choices=["auto", "always", "never"],
                        help="Container usage for Linux targets on non-Linux hosts")
    parser.add_argument("--bootstrap-vcpkg", action="store_true",
                        help="Run vcpkg install for required deps (needs VCPKG_ROOT)")

    args = parser.parse_args()

    if args.doctor:
        return doctor()

    if args.bootstrap_vcpkg:
        vcpkg_root = os.environ.get("VCPKG_ROOT", "")
        if not vcpkg_root:
            print("ERROR: VCPKG_ROOT not set", file=sys.stderr)
            return 1
        vcpkg = Path(vcpkg_root) / ("vcpkg.exe" if HOST_OS == "Windows" else "vcpkg")
        if not vcpkg.exists():
            print(f"ERROR: {vcpkg} not found", file=sys.stderr)
            return 1
        cmd = [str(vcpkg), "install", "sdl3", "cairo", "freetype", "harfbuzz"]
        if args.target:
            triplet_map = {
                "windows-x64": "x64-mingw-static",
                "windows-arm64": "arm64-mingw-static",
                "linux-x64": "x64-linux",
                "linux-arm64": "arm64-linux",
                "macos-arm64": "arm64-osx",
                "macos-x64": "x64-osx",
            }
            triplet = triplet_map.get(args.target, "")
            if triplet:
                cmd.extend(["--triplet", triplet])
        print(f"[vcpkg] {' '.join(cmd)}")
        return subprocess.run(cmd).returncode

    if not args.target:
        parser.print_help()
        return 0

    targets = TARGETS if args.target == "all" else [args.target]
    for t in targets:
        if t not in TARGETS:
            print(f"ERROR: Unknown target '{t}'. Available: {', '.join(TARGETS)}",
                  file=sys.stderr)
            return 1

    failed = []
    for t in targets:
        print(f"\n{'='*60}")
        print(f"  Building: {t} ({args.build_type})")
        print(f"{'='*60}\n")
        rc = build_target(t, args.build_type, args.clean, args.container)
        if rc != 0:
            failed.append(t)
            if len(targets) == 1:
                return rc
            print(f"\n  ✗ {t} FAILED (exit {rc})\n")
        else:
            print(f"\n  ✓ {t} OK\n")

    if failed:
        print(f"\nFailed targets: {', '.join(failed)}")
        return 1
    print(f"\nAll {len(targets)} target(s) built successfully.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
