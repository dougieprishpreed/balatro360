#!/usr/bin/env python3
"""Check that the dependency checkouts are at the revisions tools/xsdk/bootstrap.sh pins.

    verify_deps.py xsdk=$XSDK vulkan4xenon=$VULKAN4XENON glslang-xenon=$GLSLANG_XENON luajit=$LUAJIT

A checkout at another revision (or with local changes) fails the build, so a
binary always comes from known sources. A dependency with patches in
tools/xsdk/patches/<name>/ must be the pin with exactly those patches
committed on it, in order (bootstrap.sh applies them), compared by patch ID. B360_ANY_DEPS=1 lets it through with
a warning, for trying newer heads.
"""

import os
import re
import subprocess
import sys
from pathlib import Path

PIN = re.compile(r"^fetch\s+(\S+)\s+\S+\s+\S+\s+([0-9a-f]{40})\s*$")


def pins():
    result = {}
    for line in (Path(__file__).parent / "bootstrap.sh").read_text().splitlines():
        match = PIN.match(line.strip())
        if match:
            result[match.group(1)] = match.group(2)
    return result


def git(path, *args):
    return subprocess.run(["git", "-C", path, *args], capture_output=True, text=True).stdout.strip()


def patch_id(text):
    out = subprocess.run(["git", "patch-id", "--stable"], input=text, capture_output=True, text=True).stdout
    return out.split()[0] if out.split() else ""


def patches(name):
    folder = Path(__file__).parent / "patches" / name
    return sorted(folder.glob("*.patch")) if folder.is_dir() else []


def main():
    wanted = pins()
    problems = []
    for arg in sys.argv[1:]:
        name, _, path = arg.partition("=")
        if name not in wanted:
            sys.exit(f"verify_deps: no pin for {name}")
        queue = patches(name)
        head = git(path, "rev-parse", "HEAD")
        base = git(path, "rev-parse", f"HEAD~{len(queue)}") if queue else head
        dirty = git(path, "status", "--porcelain", "--untracked-files=no")
        applied = []
        if queue and base == wanted[name]:
            commits = git(path, "rev-list", "--reverse", f"{base}..HEAD").split()
            applied = [patch_id(git(path, "show", "--format=", c) + "\n") for c in commits]
        if base != wanted[name]:
            what = f"the pin {wanted[name][:12]}" + (f" with {len(queue)} patch(es)" if queue else "")
            problems.append(f"{name} is at {head[:12] or 'nothing'}, not {what} ({path})")
        elif queue and applied != [patch_id(p.read_text()) for p in queue]:
            problems.append(f"{name}'s commits on the pin aren't tools/xsdk/patches/{name} ({path})")
        elif dirty:
            problems.append(f"{name} has local changes ({path})")
        else:
            extra = f" + {len(queue)} patch(es)" if queue else ""
            print(f"verify_deps: {name} {base[:12]}{extra}")
    if problems:
        for problem in problems:
            print(f"verify_deps: {problem}", file=sys.stderr)
        if os.environ.get("B360_ANY_DEPS") == "1":
            print("verify_deps: B360_ANY_DEPS=1, going on", file=sys.stderr)
            return 0
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
