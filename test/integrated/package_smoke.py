#!/usr/bin/env python3
"""Smoke test for a packaged konCePCja, on macOS and Windows (beads-7f0u).

    package_smoke.py <path to the packaged koncepcja executable> <version>

The same three checks test/integrated/linux_package_smoke.sh makes for the
.deb and the AppImage, from an empty directory so nothing in a checkout can
be picked up:

  1. --version prints "konCePCja v<version>";
  2. the CPC boots from the packaged ROMs and runs BASIC: it prints a line to
     the printer port, captured in a file, and quits. In the GUI build, on
     SDL's dummy video and audio drivers;
  3. the same in the -H loop.

Every check asserts the evidence it expects: a run that printed nothing fails.
A missing library fails check 1, before anything of the program runs, which
is the fault the v6.6.0 and v6.7.0 macOS images shipped with (GitHub #166).

The caller is responsible for the "clean machine" half: run this where the
libraries the build used cannot be reached (macos_package_smoke.sh hides
Homebrew; the Windows job runs on a runner that never built anything).

Standard library only: the runners' own Python runs it.
"""

import os
import subprocess
import sys
import tempfile

EXPECTED = b"Hello, world!\r\n"
BOOT_TIMEOUT_S = 180


def fail(message, log=None):
    print(f"!! {message}", file=sys.stderr)
    if log:
        print(log, file=sys.stderr)
    sys.exit(1)


def run(exe, args, cwd, env, timeout):
    """Returns (exit code, combined output); a timeout is a failure."""
    try:
        done = subprocess.run(
            [exe, *args],
            cwd=cwd,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=timeout,
            check=False,
        )
    except subprocess.TimeoutExpired as exc:
        out = (exc.stdout or b"").decode("utf-8", "replace")
        fail(f"{' '.join(args)}: still running after {timeout} s", out)
    except OSError as exc:
        fail(f"could not start {exe}: {exc}")
    return done.returncode, done.stdout.decode("utf-8", "replace")


def run_basic(label, exe, extra, work, env):
    printer = os.path.join(work, "printer.dat")
    if os.path.exists(printer):
        os.remove(printer)
    code, out = run(
        exe,
        [
            *extra,
            "-O",
            "system.printer=1",
            "-O",
            f"file.printer_file={printer}",
            "-a",
            'print #8,"Hello, world!"',
            "-a",
            "KONCPC_EXIT",
        ],
        work,
        env,
        BOOT_TIMEOUT_S,
    )
    if code != 0:
        fail(f"{label}: koncepcja exited with {code}", out)
    if not os.path.exists(printer):
        fail(f"{label}: the CPC printed nothing (no printer.dat)", out)
    with open(printer, "rb") as f:
        got = f.read()
    if got != EXPECTED:
        fail(f"{label}: printer output differs: {got!r}", out)
    print(f"{label}: the CPC booted and printed 'Hello, world!'")


def main():
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    exe = os.path.abspath(sys.argv[1])
    version = sys.argv[2]
    if not os.path.isfile(exe):
        fail(f"no executable at {exe}")

    env = dict(os.environ)
    env.update(
        SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", KONCPC_NO_DIALOGS="1"
    )

    with tempfile.TemporaryDirectory() as work:
        code, out = run(exe, ["--version"], work, env, 60)
        print(f"--version: {out.strip()}")
        if code != 0:
            fail(f"--version exited with {code}", out)
        if f"konCePCja v{version}" not in out:
            fail(f"--version does not print 'konCePCja v{version}'", out)

        run_basic("GUI build, dummy drivers", exe, [], work, env)
        run_basic("headless (-H)", exe, ["-H"], work, env)

    print(f"PASS: {exe}")


if __name__ == "__main__":
    main()
