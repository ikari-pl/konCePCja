#!/usr/bin/env python3
"""Smoke test for a packaged konCePCja, on macOS and Windows (beads-7f0u).

    package_smoke.py <packaged koncepcja executable> <version> <package root>

The same three checks test/integrated/linux_package_smoke.sh makes for the
.deb and the AppImage, from an empty directory so nothing in a checkout can
be picked up:

  1. --version prints "konCePCja v<version>";
  2. the CPC boots from the packaged ROMs and runs BASIC: it prints a line to
     the printer port, captured in a file, and quits. In the GUI build, on
     SDL's dummy video and audio drivers;
  3. the same in the -H loop.
  4. for the .app and Windows, a second GUI boot using the saved profile.

Each fresh boot must also say it loaded a configuration file from inside
<package root> (the .app, or the unpacked zip): the package's own, found by
the lookup relative to the binary. The run gets an empty home directory, so a
config in the caller's profile cannot stand in for one the package lost, and
the program's settings are not written into a real profile. Those directories
have a non-ASCII name: on Windows a path like that opened only once the
program's manifest made UTF-8 its code page (resources/koncepcja.manifest).

Every check asserts the evidence it expects: a run that printed nothing fails.
A missing library fails check 1, before anything of the program runs, which
is the fault the v6.6.0 and v6.7.0 macOS images shipped with (GitHub #166).

The caller is responsible for the "clean machine" half: run this where the
libraries the build used cannot be reached (macos_package_smoke.sh hides
Homebrew; the Windows job runs on a runner that never built anything). On
Windows this script also cuts PATH down to the system directories, so a DLL
the zip forgot is not found in some tool's directory on the runner.

Standard library only: the runners' own Python runs it.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

EXPECTED = b"Hello, world!\r\n"
BOOT_TIMEOUT_S = 180
# Polish "Zolw" (turtle): no Western European code page has its letters.
NON_ASCII = "\u017b\u00f3\u0142w"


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


def check_config(label, out, root, profile=None):
    """The run must have loaded a configuration file from the package or the exact saved profile."""
    found = re.findall(r"^Using configuration file: (.+)$", out, re.MULTILINE)
    if not found:
        fail(f"{label}: no configuration file was loaded", out)
    wanted = os.path.normcase(os.path.realpath(root))
    for path in found:
        got = os.path.normcase(os.path.realpath(path.strip()))
        if profile is not None:
            if got != os.path.normcase(os.path.realpath(profile)):
                fail(f"{label}: loaded {path}, expected {profile}", out)
        elif os.path.commonpath([wanted, got]) != wanted:
            fail(f"{label}: loaded {path}, which is not inside {root}", out)


def run_basic(label, exe, extra, work, env, root, profile=None):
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
    check_config(label, out, root, profile)
    print(f"{label}: the CPC booted and printed 'Hello, world!'")


def check_shared_folder(exe, root, profile, work, env):
    """A disc folder used by an IDE image must survive autosave and restart."""
    # Only alter a disposable copy, even when run against an installed app.
    app = Path(work) / "Migration.app"
    shutil.copytree(root, app, symlinks=True)
    binary = app / Path(exe).relative_to(root)
    folder = app / "Contents" / "Resources" / "rom" / "mine"
    folder.mkdir()
    image = folder / "work.img"
    contents = b"X" * 512
    image.write_bytes(contents)
    snapshot = folder.parent / "test.sna"
    snapshot.write_bytes(b"snapshot")
    cfg = Path(profile)
    text = cfg.read_text(encoding="utf-8")
    settings = {
        "snap_path": "../Resources/rom",
        "dsk_path": "../Resources/rom/mine",
        "ide_master": "../Resources/rom/mine/work.img",
    }
    for key, value in settings.items():
        text, count = re.subn(rf"^{key}=.*$", f"{key}={value}", text, flags=re.M)
        if count != 1:
            fail(f"expected one {key} in {profile}")
    cfg.write_text(text, encoding="utf-8")
    for label in ("shared folder", "shared folder after restart"):
        code, out = run(str(binary), ["-E", "5f"], work, env, BOOT_TIMEOUT_S)
        if code or "Updates disabled" not in out or "ide_master" not in out:
            fail(f"{label}: expected the IDE image to block updates", out)
        check_config(label, out, str(app), profile)
        if not image.is_file() or image.read_bytes() != contents:
            fail(f"{label}: lost the configured IDE image", out)
        if not snapshot.is_file() or snapshot.read_bytes() != b"snapshot":
            fail(f"{label}: lost the snapshot beside the shipped ROMs", out)
        saved = cfg.read_text(encoding="utf-8").splitlines()
        for key, value in settings.items():
            if f"{key}={value}" not in saved:
                fail(f"{label}: lost {key} on save", out)
    print("Shared folder, IDE image and snapshot survived both launches")


def main():
    if len(sys.argv) != 4:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    # The runner's console code page may lack letters of the paths printed.
    sys.stdout.reconfigure(errors="backslashreplace")
    exe = os.path.abspath(sys.argv[1])
    version = sys.argv[2]
    root = os.path.abspath(sys.argv[3])
    if not os.path.isfile(exe):
        fail(f"no executable at {exe}")

    env = dict(os.environ)
    env.update(
        SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", KONCPC_NO_DIALOGS="1"
    )
    if os.name == "nt":
        system_root = env.get("SystemRoot", r"C:\Windows")
        env["PATH"] = os.pathsep.join(
            [os.path.join(system_root, "System32"), system_root]
        )

    with tempfile.TemporaryDirectory() as top:
        # An empty home and an empty working directory, apart: the program
        # looks for a config in both before it looks beside itself.
        top = os.path.join(top, NON_ASCII)
        work = os.path.join(top, "cwd")
        os.makedirs(work)

        # Each first boot gets a home of its own: a GUI exit saves the settings, and
        # on macOS a config read from the app bundle is saved to the profile
        # (config_location.h), which the next run would then load instead.
        def fresh_home(name):
            home = os.path.join(top, name)
            os.makedirs(home)
            run_env = dict(env)
            run_env.update(HOME=home, XDG_CONFIG_HOME=os.path.join(home, "xdg"))
            if os.name == "nt":
                run_env.update(
                    USERPROFILE=home, APPDATA=os.path.join(home, "AppData")
                )
            return run_env

        env = fresh_home("home")
        code, out = run(exe, ["--version"], work, env, 60)
        print(f"--version: {out.strip()}")
        if code != 0:
            fail(f"--version exited with {code}", out)
        # "v6.8.0" alone or followed by "-<commit>", and not "v6.8.01".
        if not re.search(rf"konCePCja v{re.escape(version)}(?![0-9.])", out):
            fail(f"--version does not print 'konCePCja v{version}'", out)

        run_basic("GUI build, dummy drivers", exe, [], work, env, root)
        run_basic("headless (-H)", exe, ["-H"], work, fresh_home("home-h"), root)

        # A plain macOS zip keeps its config beside the executable.
        if os.name == "nt" or root.endswith(".app"):
            if os.name == "nt":
                profile = os.path.join(env["APPDATA"], "konCePCja", "koncepcja.cfg")
            else:
                profile = os.path.join(env["XDG_CONFIG_HOME"], "koncepcja", "koncepcja.cfg")
            if not os.path.isfile(profile):
                fail(f"GUI exit did not create {profile}")
            run_basic("second GUI boot", exe, [], work, env, root, profile)
            if sys.platform == "darwin" and root.endswith(".app"):
                check_shared_folder(exe, root, profile, work, env)

    print(f"PASS: {exe}")


if __name__ == "__main__":
    main()
