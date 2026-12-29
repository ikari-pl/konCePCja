#!/usr/bin/env python3
"""`koncepcja --connect <port>`: typing into the remote core (beads-3sp.4).

Two processes: a core (`-H`, or a UI-free build) and the GUI binary started
with `--connect` under SDL's dummy drivers. Keys go into the frontend as SDL
key events (`remote keydown`/`keyup`: the window's own handling, host chords
and keymap included); every check is made on the CORE, through its text IPC
and a KCPC observer of its own:

1. a key held in the frontend is down in the core's matrix (INPUT_STATE) and
   up again when released, Shift let go before it or not; a shifted key
   (SPACE included) holds SHIFT as a key of its own;
2. typed key by key, `poke 16384,123` RETURN reaches BASIC: the core runs
   frames between the presses (`wait vbl`) and memory says 123;
3. text typed as paste and the virtual keyboard type it (`remote type`)
   goes as TEXT and BASIC runs it: memory says 77;
4. a host chord (Cmd+K on macOS, Ctrl+K elsewhere) and F1 do not reach the
   CPC's matrix (a later key that did arrive shows the order), and F1 runs
   the paused core instead;
5. a joystick direction, from a gamepad's path (`remote joy`) and from the
   keyboard's joystick emulation (cursor up), is down in row 9;
6. focus leaving the window releases the frontend's keys and only those (a
   key the core's text IPC holds stays down), and does not pause the core;
7. as an observer the frontend sends nothing (and counts what it dropped);
   once it takes control again, keys go again.

On master this fails at step 1: the frontend sends no key.

The core is paused while keys are pressed (input waits in its pending matrix
for the next frame that runs), and `wait vbl N` runs exactly N frames, so the
firmware sees each key for several frames without any timing guess. Every
other wait polls a condition with a deadline; ports come only from each
process's own manifest.

Usage: test_connect_input.py [--ui-free-core PATH] [--repeat N]
                             [path/to/koncepcja]
"""

import os
import socket
import sys
import time
import traceback
from pathlib import Path
from typing import Callable, Optional, Sequence

sys.path.insert(0, str(Path(__file__).resolve().parent))
import kcpc_client as kc  # noqa: E402
from test_connect_video import Frontend  # noqa: E402
from test_exit_criterion import Core, ROOT  # noqa: E402

# Frames the firmware is given at the prompt before the first key: right
# after "Ready" its keyboard handler can still eat a key.
SETTLE_FRAMES = 50
BOOT_S = 30.0
WAIT_MS = 30000
# Frames the core runs while a key is held, and after it is let go: the
# firmware scans once a frame and debounces over two.
HOLD_FRAMES = 4
DEADLINE_S = 15.0

# Matrix positions (row, bit) of the CPC keyboard.
SHIFT = (2, 5)
CONTROL = (2, 7)
KEY_A = (8, 5)
KEY_Q = (8, 3)
KEY_K = (4, 5)
KEY_2 = (8, 1)
KEY_SPACE = (5, 7)
CPC_F1 = (1, 5)
JOY0_UP = (9, 0)
KEY_DEL = (9, 7)

ALL_UP = bytes([0xFF] * 10)


def down_lines(rows: bytes) -> set:
    """The (row, bit) of every line that is down (a clear bit)."""
    return {(r, b) for r in range(len(rows)) for b in range(8)
            if not rows[r] & (1 << b)}


def until(what: str, check: Callable[[], bool]) -> None:
    deadline = time.monotonic() + DEADLINE_S
    while not check():
        assert time.monotonic() < deadline, f'timed out waiting for {what}'
        time.sleep(0.01)


class Rig:
    """The core, its observer and the frontend."""

    def __init__(self, core: Core, obs: kc.KcpcClient, frontend: Frontend):
        self.core = core
        self.obs = obs
        self.frontend = frontend

    def state(self) -> bytes:
        return self.obs.input_state()

    def wait_lines(self, want: set, what: str) -> None:
        seen = [b'']

        def arrived() -> bool:
            seen[0] = self.state()
            return down_lines(seen[0]) == want
        try:
            until(f'{what}: core lines {sorted(want)}', arrived)
        except AssertionError as e:
            raise AssertionError(
                f'{e}; the core has {sorted(down_lines(seen[0]))} down, the '
                f'frontend says {self.status()}') from None

    def frames(self, n: int) -> None:
        reply = self.core.ipc(f'wait vbl {n} {WAIT_MS}')
        assert reply.startswith('OK'), reply

    def key(self, name: str, want: set, mods: Sequence[str] = ()) -> None:
        """Press `name` in the frontend, see `want` down on the core, run the
        core while it is held; release it, see it up, run the core."""
        suffix = ''.join(' ' + m for m in mods)
        self.frontend.ok(f'remote keydown {name}{suffix}')
        self.wait_lines(want, f'{name} down')
        self.frames(HOLD_FRAMES)
        self.frontend.ok(f'remote keyup {name}{suffix}')
        self.wait_lines(set(), f'{name} up')
        self.frames(HOLD_FRAMES)

    def mem(self, addr: int) -> int:
        reply = self.core.ipc(f'mem read {addr:#x} 1')
        assert reply.startswith('OK '), reply
        return int(reply.split()[1], 16)

    def paused(self) -> bool:
        return self.obs.run_state().stamp.paused

    def status(self) -> dict:
        return self.frontend.status(self.frontend.ok('remote'))


# The CPC keys `poke 16384,123` needs, by their host key name: the BASIC
# prompt takes lower case.
POKE_KEYS = {
    'p': (3, 3), 'o': (4, 2), 'k': KEY_K, 'e': (7, 2), 'Space': (5, 7),
    '1': (8, 0), '6': (6, 0), '3': (7, 1), '8': (5, 0), '4': (7, 0),
    ',': (4, 7), '2': (8, 1), 'Return': (2, 2),
}


def wait_ready(core: Core) -> None:
    """The core's telnet console (which keeps what the CPC printed until a
    client reads it) says "Ready": the BASIC prompt is up."""
    seen = b''
    deadline = time.monotonic() + BOOT_S
    with socket.create_connection(('127.0.0.1', core.ports['telnet']),
                                  timeout=5.0) as sock:
        sock.settimeout(0.5)
        while b'Ready' not in seen:
            assert time.monotonic() < deadline, (
                f'the core never reached the BASIC prompt in {BOOT_S:.0f} s; '
                f'its console said {seen[-200:]!r}')
            try:
                chunk = sock.recv(4096)
            except socket.timeout:
                continue
            assert chunk, f'the telnet console closed: {seen[-200:]!r}'
            seen += chunk


def connect_input(gui_exe: Path, core_exe: Path, core_mode: str) -> str:
    core = Core(core_exe, core_mode)
    frontend: Optional[Frontend] = None
    try:
        with core.client() as obs:
            obs.hello('connect-input observer')
            # Cursor keys drive joystick 0 (step 5), and Z/X its fire
            # buttons; the rest of the keymap is the example's.
            frontend = Frontend(gui_exe, core.ports['binary'],
                                '[system]\njoystick_emulation=1\n')
            rig = Rig(core, obs, frontend)
            state = frontend.status(frontend.ok(
                f'remote wait connected {WAIT_MS}'))
            assert state['role'] == 'controller', state
            controller = int(state['client'])

            # The core boots to "Ready", settles, and stops at a frame
            # boundary.
            wait_ready(core)
            rig.frames(SETTLE_FRAMES)
            assert rig.state() == ALL_UP, rig.state().hex()

            # 0. What the frontend refuses outright.
            for bad, want in [('remote keydown NoSuchKey', 'ERR 400 unknown-key'),
                              ('remote keydown a hyper',
                               'ERR 400 unknown-modifier'),
                              ('remote joy 2 up down', 'ERR 400 usage'),
                              ('remote joy 0 sideways down', 'ERR 400 usage'),
                              ('remote joy 0 up maybe', 'ERR 400 usage')]:
                reply = frontend.ipc(bad)
                assert reply.startswith(want), (bad, reply)

            # 1. A held key is down on the core; a shifted one holds SHIFT.
            rig.key('a', {KEY_A})
            rig.key('a', {KEY_A, SHIFT}, mods=['shift'])
            # Off the line again: DEL twice.
            rig.key('Backspace', {KEY_DEL})
            rig.key('Backspace', {KEY_DEL})

            # Shift let go before the symbol key: '"' and "'" are different
            # CPC keys, and what went down is what comes up. Pressed with
            # no frame run, so nothing is typed.
            frontend.ok("remote keydown ' shift")
            rig.wait_lines({KEY_2, SHIFT}, 'the quote down')
            frontend.ok("remote keyup '")
            rig.wait_lines(set(), 'the quote up, Shift let go first')
            # SPACE goes with SHIFT, as on a CPC, and comes up whether Shift
            # is down by then or not.
            frontend.ok('remote keydown Space shift')
            rig.wait_lines({KEY_SPACE, SHIFT}, 'shifted space down')
            frontend.ok('remote keyup Space')
            rig.wait_lines(set(), 'shifted space up')
            frontend.ok('remote keydown Space')
            rig.wait_lines({KEY_SPACE}, 'space down')
            frontend.ok('remote keyup Space shift')
            rig.wait_lines(set(), 'space up, Shift down by then')

            # 2. Typed key by key, BASIC runs it.
            for name in ['p', 'o', 'k', 'e', 'Space', '1', '6', '3', '8',
                         '4', ',', '1', '2', '3', 'Return']:
                rig.key(name, {POKE_KEYS[name]})
            rig.frames(25)
            assert rig.mem(0x4000) == 123, (
                f'BASIC did not run the typed POKE: &4000 = '
                f'{rig.mem(0x4000)}')

            # 3. Text, as paste and the virtual keyboard type it: the rest of
            # the line verbatim, leading and repeated spaces included.
            frontend.ok('remote type poke 16385,77:poke 16386,len("  y  ")'
                        '\\n')
            assert core.ipc('run').startswith('OK')
            until('the typed text to run', lambda: rig.mem(0x4001) == 77)
            assert rig.mem(0x4002) == 5, (
                f'the typed string lost its spaces: len = {rig.mem(0x4002)}')
            assert core.ipc('pause').startswith('OK')
            until('the core to stop', rig.paused)

            # 4. A host chord and F1 stay in the frontend. A later key that
            # arrives proves the earlier one was handled (input is sent in
            # order) and sent nothing.
            chord = 'gui' if sys.platform == 'darwin' else 'ctrl'
            frontend.ok(f'remote keydown k {chord}')
            frontend.ok('remote keydown q')
            rig.wait_lines({KEY_Q}, f'q after {chord}+K')
            frontend.ok('remote keyup q')
            frontend.ok(f'remote keyup k {chord}')
            rig.wait_lines(set(), 'q up')
            frontend.ok('remote keydown F1')
            until('F1 to run the paused core', lambda: not rig.paused())
            frontend.ok('remote keydown q')
            rig.wait_lines({KEY_Q}, 'q after F1')
            assert CPC_F1 not in down_lines(rig.state())
            frontend.ok('remote keyup q')
            frontend.ok('remote keyup F1')
            rig.wait_lines(set(), 'q up')
            assert core.ipc('pause').startswith('OK')
            until('the core to stop', rig.paused)

            # 5. Joystick 0 up: a gamepad's path, then cursor up. A stick
            # held past its threshold repeats the press on every axis event;
            # the core is sent it once.
            sent = int(rig.status()['input_sent'])
            for _ in range(20):
                frontend.ok('remote joy 0 up down')
            rig.wait_lines({JOY0_UP}, 'joystick up')
            frontend.ok('remote joy 0 down up')   # not held: a no-op
            frontend.ok('remote joy 0 up up')
            rig.wait_lines(set(), 'joystick released')
            until('the session to count the release',
                  lambda: int(rig.status()['input_sent']) >= sent + 2)
            assert int(rig.status()['input_sent']) == sent + 2, (
                f"the held stick sent {int(rig.status()['input_sent']) - sent}"
                f' requests, not a press and a release')
            rig.wait_lines(set(), 'joystick released')
            rig.key('Up', {JOY0_UP})

            # 6. Focus loss lets go of the frontend's keys, and only those:
            # a key the core's own text IPC holds stays down. The core keeps
            # running.
            assert core.ipc('run').startswith('OK')
            until('the core to run', lambda: not rig.paused())
            held = core.ipc('input keydown q')
            assert held.startswith('OK'), held
            frontend.ok('remote keydown a')
            rig.wait_lines({KEY_A, KEY_Q}, 'a (frontend) and q (core) held')
            frontend.ok('remote focus lost')
            rig.wait_lines({KEY_Q}, 'the frontend\'s key let go on focus loss')
            assert not rig.paused(), 'focus loss paused the shared core'
            frontend.ok('remote keyup a')
            assert core.ipc('input keyup q').startswith('OK')
            rig.wait_lines(set(), 'q let go by the core\'s text IPC')
            assert core.ipc('pause').startswith('OK')
            until('the core to stop', rig.paused)

            # 7. An observer sends nothing; control taken back, it does.
            obs.acquire_control(force=True)
            until('the frontend to observe',
                  lambda: rig.status()['role'] == 'observer')
            dropped = int(rig.status()['input_dropped'])
            for refused in ['remote keydown a', 'remote joy 0 up down',
                            'remote focus lost', 'remote type run\\n']:
                reply = frontend.ipc(refused)
                assert reply.startswith('ERR 409 not-controller'), (
                    refused, reply)
            state = rig.status()
            assert int(state['input_dropped']) > dropped, state
            assert state['last_drop'] == 'observer', state
            assert rig.state() == ALL_UP, 'an observer\'s key reached the core'
            assert frontend.ipc('pause').startswith('ERR 409 not-controller')
            status = frontend.ok('remote')
            assert ' command_error="PAUSE:' in status and ' why=' not in status, status
            frontend.ok('remote take')
            assert ' command_error=' not in frontend.ok('remote')
            until('the frontend to control',
                  lambda: rig.status()['role'] == 'controller')
            rig.key('a', {KEY_A})

            sent = int(rig.status()['input_sent'])
        code = frontend.quit()
        assert code == 0, f'the frontend exited with {code}'
        return (f'controller {controller}: keys, shift, POKE typed and '
                f'TEXT run, chord and F1 kept, joystick row 9, focus '
                f'release, observer silent; {sent} input requests')
    except Exception:
        sys.stderr.write('--- core stderr\n' + ''.join(core.stderr_lines[-30:]))
        if frontend is not None:
            sys.stderr.write('--- frontend stderr\n'
                             + ''.join(frontend.stderr_lines[-30:]))
        raise
    finally:
        core.stop()
        if frontend is not None:
            frontend.stop()


def main() -> int:
    argv = sys.argv[1:]
    repeat = 1
    core_exe = None
    if '--repeat' in argv:
        index = argv.index('--repeat')
        repeat = int(argv[index + 1])
        del argv[index:index + 2]
    if '--ui-free-core' in argv:
        index = argv.index('--ui-free-core')
        core_exe = Path(argv[index + 1]).resolve()
        del argv[index:index + 2]
    if argv:
        exe = Path(argv[0]).resolve()
    elif os.environ.get('KONCPC_EXE'):
        exe = Path(os.environ['KONCPC_EXE']).resolve()
    else:
        exe = ROOT / 'koncepcja'
    core_mode = 'ui-free' if core_exe else 'headless'
    core_exe = core_exe or exe
    for path in (exe, core_exe):
        if not path.exists():
            print(f'FAIL: {path} does not exist; build it first')
            return 1

    print(f'--connect input against a {core_mode} core: GUI {exe}, '
          f'core {core_exe}')
    failed = 0
    for run in range(1, repeat + 1):
        begin = time.monotonic()
        try:
            detail = connect_input(exe, core_exe, core_mode)
        except Exception:  # pylint: disable=broad-except
            failed += 1
            print(f'  FAIL run {run}')
            traceback.print_exc()
            continue
        print(f'  ok   run {run} ({time.monotonic() - begin:.1f}s): {detail}')
    print(f'Results: {repeat - failed} passed, {failed} failed')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
