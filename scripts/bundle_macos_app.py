#!/usr/bin/env python3
# Copyright (c) 2026 Oleg Mishlanov
# SPDX-License-Identifier: BSD-3-Clause
"""Bundle non-system macOS dylibs into OpenHaylou.app/Contents/Frameworks/."""

from __future__ import annotations

import argparse
import os
import shutil
import stat
import subprocess
import sys
from collections import deque
from pathlib import Path

SYSTEM_PREFIXES = ("/usr/lib/", "/System/Library/")
SEARCH_DIRS = (
    Path("/opt/homebrew/lib"),
    Path("/usr/local/lib"),
)


def run(cmd: list[str], capture: bool = False) -> str:
    res = subprocess.run(
        cmd,
        check=True,
        text=True,
        capture_output=capture,
    )
    return res.stdout if capture else ""


def otool_deps(binary: Path) -> list[str]:
    out = run(["otool", "-L", str(binary)], capture=True)
    deps: list[str] = []
    for line in out.splitlines()[1:]:
        stripped = line.strip()
        if not stripped:
            continue
        dep = stripped.split(" (", 1)[0]
        deps.append(dep)
    return deps


def otool_rpaths(binary: Path) -> list[Path]:
    out = run(["otool", "-l", str(binary)], capture=True)
    rpaths: list[Path] = []
    lines = out.splitlines()
    for i, line in enumerate(lines):
        if "cmd LC_RPATH" in line:
            for j in range(i + 1, min(i + 5, len(lines))):
                if "path " in lines[j]:
                    raw = lines[j].strip().split("path ", 1)[1].split(" (", 1)[0]
                    if raw.startswith("/"):
                        rpaths.append(Path(raw))
                    break
    return rpaths


def is_system_dep(dep: str) -> bool:
    return dep.startswith(SYSTEM_PREFIXES)


def resolve_dep(dep: str, owner_src: Path, owner_rpaths: list[Path]) -> Path | None:
    if dep.startswith("/"):
        p = Path(dep)
        return p.resolve() if p.exists() else None
    if dep.startswith("@loader_path/"):
        rel = dep[len("@loader_path/") :]
        p = (owner_src.parent / rel).resolve()
        if p.exists():
            return p
    if dep.startswith("@rpath/"):
        rel = dep[len("@rpath/") :]
        for rp in [*owner_rpaths, owner_src.parent, *SEARCH_DIRS]:
            p = (rp / rel).resolve()
            if p.exists():
                return p
    if dep.startswith("@executable_path/"):
        return None
    base = Path(dep).name
    for d in SEARCH_DIRS:
        p = (d / base).resolve()
        if p.exists():
            return p
    return None


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Make OpenHaylou.app self-contained on macOS.")
    ap.add_argument("app_bundle", type=Path, help="Path to OpenHaylou.app")
    ap.add_argument(
        "--sign-identity",
        default="-",
        help="codesign identity (default: '-' for ad-hoc signing)",
    )
    args = ap.parse_args(argv)

    app = args.app_bundle.resolve()
    exe = app / "Contents/MacOS/openhaylou_desktop"
    frameworks = app / "Contents/Frameworks"
    if not exe.is_file():
        raise SystemExit(f"Executable not found: {exe}")

    frameworks.mkdir(parents=True, exist_ok=True)

    # Map bundled filename -> original source path on disk
    bundled_sources: dict[str, Path] = {}
    queue: deque[tuple[Path, Path, bool]] = deque()
    queue.append((exe, exe, True))

    while queue:
        target_bin, orig_src, is_main = queue.popleft()
        rpaths = otool_rpaths(orig_src)
        deps = otool_deps(target_bin)
        changes: list[tuple[str, str]] = []

        for dep in deps:
            if is_system_dep(dep):
                continue
            if not is_main and dep.endswith("/" + target_bin.name) and dep.startswith("@"):
                continue
            if dep.startswith("@executable_path/../Frameworks/"):
                continue

            resolved = resolve_dep(dep, orig_src, rpaths)
            if resolved is None:
                if dep == str(orig_src) or dep == f"@loader_path/{target_bin.name}":
                    continue
                raise SystemExit(f"Unable to resolve dylib dependency '{dep}' for {orig_src}")

            # Preserve the requested soname so runtime lookups match cleanly
            if dep.startswith(("@rpath/", "@loader_path/")):
                lib_name = Path(dep.split("/", 1)[1]).name
            else:
                lib_name = Path(dep).name

            if not is_main and lib_name == target_bin.name:
                continue

            dest = frameworks / lib_name
            if lib_name not in bundled_sources:
                shutil.copy2(resolved, dest)
                dest.chmod(dest.stat().st_mode | stat.S_IWUSR | stat.S_IRUSR | stat.S_IXUSR)
                run(["install_name_tool", "-id", f"@loader_path/{lib_name}", str(dest)])
                bundled_sources[lib_name] = resolved
                queue.append((dest, resolved, False))

            new_ref = (
                f"@executable_path/../Frameworks/{lib_name}"
                if is_main
                else f"@loader_path/{lib_name}"
            )
            if dep != new_ref:
                changes.append((dep, new_ref))

        for old_ref, new_ref in changes:
            run(["install_name_tool", "-change", old_ref, new_ref, str(target_bin)])

    # Verify zero external Homebrew / /usr/local references remain
    all_bins = [exe, *sorted(frameworks.glob("*.dylib"))]
    for b in all_bins:
        for dep in otool_deps(b):
            if is_system_dep(dep):
                continue
            if dep.startswith(("@executable_path/../Frameworks/", "@loader_path/")):
                continue
            raise SystemExit(f"Unbundled external dylib reference in {b.name}: {dep}")

    sign_cmd = ["codesign", "--force", "--deep", "--sign", args.sign_identity]
    if args.sign_identity != "-":
        sign_cmd.extend(["--options", "runtime", "--timestamp"])
    sign_cmd.append(str(app))
    run(sign_cmd)

    print(f"Bundled {len(bundled_sources)} dylib(s) into {frameworks} and signed with '{args.sign_identity}'.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
