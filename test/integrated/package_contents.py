#!/usr/bin/env python3
"""Checks what a package carries under resources/ and rom/ (beads-pfwk).

    package_contents.py <directory holding resources/ and rom/> [macos]

The packages used to copy both directories whole: Linux menu entries in the
Windows zip, the macOS Info.plist in the .deb, sound samples and pictures no
code loads in all of them. Now they carry the files tools/runtime_files.txt
lists; this fails on a file that list does not name, and on one it names that
is missing.

Standard library only: the runners' own Python runs it.
"""

import os
import sys

LIST = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools",
    "runtime_files.txt")


def expected(macos):
    files = set()
    with open(LIST, encoding="utf-8") as listing:
        for line in listing:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            if line.startswith("macos: "):
                if not macos:
                    continue
                line = line[len("macos: "):]
            files.add(line)
    return files


def found(root):
    files = set()
    for top in ("resources", "rom"):
        for directory, _, names in os.walk(os.path.join(root, top)):
            for name in names:
                path = os.path.relpath(os.path.join(directory, name), root)
                files.add(path.replace(os.sep, "/"))
    return files


def main():
    if len(sys.argv) not in (2, 3) or sys.argv[2:] not in ([], ["macos"]):
        print(__doc__, file=sys.stderr)
        return 2
    root = sys.argv[1]
    want = expected(len(sys.argv) == 3)
    have = found(root)
    missing = sorted(want - have)
    extra = sorted(have - want)
    for path in missing:
        print(f"!! missing from the package: {path}", file=sys.stderr)
    for path in extra:
        print(f"!! in the package, but nothing reads it: {path}", file=sys.stderr)
    if missing or extra:
        return 1
    print(f"package contents: {len(have)} files under resources/ and rom/, as listed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
