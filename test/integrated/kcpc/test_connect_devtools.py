#!/usr/bin/env python3
"""DevTools over the wire in `koncepcja --connect` (beads-3sp.6).

Two processes: a core (`-H`, or a UI-free build) and the GUI binary started
with `--connect <the core's ports.binary>` under SDL's dummy drivers. The
frontend's DevTools read and change the core through the remote debug
target. The frontend's own text IPC (decision D-F) has `remote dbg ...`: the
reads the Registers, Memory Hex and Disassembly windows make, through the
same cache, and the step and byte edit their buttons make, through the same
calls. Every answer is checked against the core, through the core's own
text IPC:

1. DevTools opens in the frontend (`devtools`, and the four core windows),
   and the windows themselves (the render thread) fetch the core's
   registers into the cache before any `remote dbg` read asks;
2. with the core stopped on a program of our own (DI'd, at &8000), the
   frontend's registers are the core's `regs`, its memory in both views is
   the core's `mem read` (the CPU view of the lower ROM, and the RAM under
   it), and its disassembly is the core's `disasm`;
3. three steps from the frontend move the core's PC by exactly one
   instruction each (nop, nop, then the two bytes of ld a,&42, which sets
   A), and an observer on the core is pushed one EVT_STOPPED per step,
   STEP_DONE, caused by the frontend's client;
4. a byte poked from the frontend reads back on the core;
5. the Breakpoints and Symbols windows (beads-3sp.7): a breakpoint set from
   the frontend is on the core's list, the core runs into it, and the
   frontend shows the stop (its registers at the breakpoint, the hit counted
   in its copy of the list); a breakpoint the core's own text IPC sets, and
   symbols the core loads from a file, reach the open windows' copies through
   the core's events alone (no `remote dbg` read asks), and the frontend's
   disassembly labels the core's symbols;
6. a frontend that is an observer (the observer took control) is refused a
   step with the reason, and the core's PC does not move.

On master this fails at step 1's `remote dbg`: there is no debug target.

Usage: test_connect_devtools.py [--ui-free-core PATH] [path/to/koncepcja]
"""

import os
import re
import sys
import tempfile
import time
import traceback
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import kcpc_client as kc  # noqa: E402
from test_connect_video import Frontend, BOOT_FRAMES, WAIT_MS  # noqa: E402
from test_exit_criterion import Core, IO_TIMEOUT_S, ROOT  # noqa: E402

PROGRAM_AT = 0x8000
# nop ; nop ; ld a,&42 ; nop
PROGRAM = '00003E4200'
# A loop for the breakpoint to stop: nop ; nop ; nop ; jr LOOP_AT
LOOP_AT = 0x8100
LOOP = '00000018FB'
LOOP_BP = LOOP_AT + 2


def core_ok(core: Core, command: str) -> str:
    reply = core.ipc(command)
    assert reply.startswith('OK'), f'core {command!r}: {reply!r}'
    return reply


def regs_of(reply: str) -> dict:
    return dict(p.split('=', 1) for p in reply.split()[1:] if '=' in p)


def core_disasm(core: Core, addr: int, count: int) -> list:
    """(address, mnemonic) of the core's `disasm <addr> <count>`."""
    text = core.ipc(f'disasm 0x{addr:04X} {count}')
    assert text.startswith('OK'), text
    out = []
    for line in text.splitlines()[1:]:
        m = re.match(r'^([0-9a-f]{4}): +[0-9a-f]+ (.*)$', line.strip())
        if m:
            out.append((int(m.group(1), 16), m.group(2)))
    assert len(out) == count, text
    return out


def frontend_disasm(frontend: Frontend, addr: int, count: int) -> list:
    reply = frontend.ok(f'remote dbg disasm 0x{addr:04X} {count}')
    out = []
    for part in reply[3:].split('|'):
        head, mnemonic = part.split(' ', 1)
        out.append((int(head, 16), mnemonic))
    return out


def connect_devtools(gui_exe: Path, core_exe: Path, core_mode: str) -> str:
    core = Core(core_exe, core_mode)
    frontend = None
    try:
        with core.client() as obs:
            obs.hello('connect-devtools observer')
            assert obs.subscribe(kc.CLASS_RUN) == (kc.CLASS_RUN, 0)
            frontend = Frontend(gui_exe, core.ports['binary'])
            event = obs.next_event(IO_TIMEOUT_S)
            assert event.opcode == kc.EVT_CONTROL_CHANGED, event
            controller = event.controller
            state = frontend.status(frontend.ok(
                f'remote wait connected {WAIT_MS}'))
            assert state['role'] == 'controller', state

            # 1. DevTools, drawn against the core from here on.
            frontend.ok('devtools')
            for window in ('registers', 'disassembly', 'memory_hex', 'stack', 'audio_state'):
                frontend.ok(f'devtools show {window}')
            refused = frontend.ipc('devtools show asic')
            assert refused.startswith('ERR 409 not-on-the-wire'), refused
            # The windows, drawn on the render thread, ask the cache for the
            # core's registers themselves: no `remote dbg` read was made yet.
            deadline = time.monotonic() + WAIT_MS / 1000
            while frontend.status(frontend.ok('remote dbg state'))['regs'] != '1':
                assert time.monotonic() < deadline, (
                    'the open DevTools windows never fetched the core\'s '
                    'registers')
                time.sleep(0.01)

            # 2. The core on the firmware's prompt, stopped, then on a program
            # of ours with interrupts off, so a step is one instruction.
            waited = core.ipc(f'wait vbl {BOOT_FRAMES} {WAIT_MS}')
            assert waited.startswith('OK'), waited
            # The stop that ends the wait (a resume first only when the
            # core had been stopped).
            event = obs.next_event(IO_TIMEOUT_S)
            if event.opcode == kc.EVT_RESUMED:
                event = obs.next_event(IO_TIMEOUT_S)
            assert event.opcode == kc.EVT_STOPPED, event
            core_ok(core, f'mem write 0x{PROGRAM_AT:04X} {PROGRAM}')
            core_ok(core, 'reg set IFF1 0')
            core_ok(core, 'reg set IFF2 0')
            core_ok(core, f'reg set PC 0x{PROGRAM_AT:04X}')

            # The windows' own ranges are fetched, by the windows, with no
            # `remote dbg mem` asking: the Disassembly around PC and the Stack
            # from SP, covered by the cache they draw from.
            deadline = time.monotonic() + WAIT_MS / 1000
            while True:
                wanted = frontend.ok('remote dbg wanted').split()[2:]
                pc_ranges = [w for w in wanted if w.startswith('cpu:pc-16+')]
                sp_ranges = [w for w in wanted if w.startswith('cpu:sp+0+64')]
                if (pc_ranges and sp_ranges and
                        all(w.endswith('=1') for w in pc_ranges + sp_ranges)):
                    break
                assert time.monotonic() < deadline, (
                    f'the windows\' ranges were never covered: {wanted}')
                time.sleep(0.01)

            core_regs = core_ok(core, 'regs')
            shown = frontend.ok('remote dbg regs')
            assert shown == core_regs, (
                f'frontend registers {shown!r} != core {core_regs!r}')
            assert regs_of(shown)['PC'] == f'{PROGRAM_AT:04X}', shown

            for command, view in (('', ''), (' ram', ' --view=ram')):
                for addr, length in ((0x0000, 32), (PROGRAM_AT, 5),
                                     (0xBE80, 64)):
                    mine = frontend.ok(
                        f'remote dbg mem 0x{addr:04X} {length}{command}')
                    theirs = core_ok(
                        core, f'mem read 0x{addr:04X} {length}{view}')
                    assert mine == theirs, (
                        f'&{addr:04X}+{length}{command}: frontend {mine!r}, '
                        f'core {theirs!r}')
            # Under a ROM that is paged in, the two views must differ, or the
            # comparison above proves nothing about the view: put a byte in
            # the RAM under it that is not the ROM's.
            info = obs.mem_info()
            assert info.lower_rom_on or info.upper_rom_on, info
            under = 0x0800 if info.lower_rom_on else 0xC800
            rom_byte = int(core_ok(core, f'mem read 0x{under:04X} 1')[3:], 16)
            core_ok(core, f'mem write 0x{under:04X} {rom_byte ^ 0xFF:02X}')
            rom = frontend.ok(f'remote dbg mem 0x{under:04X} 1')
            ram = frontend.ok(f'remote dbg mem 0x{under:04X} 1 ram')
            assert rom == f'OK {rom_byte:02X}', (rom, rom_byte)
            assert ram == f'OK {rom_byte ^ 0xFF:02X}', (ram, rom_byte)
            assert core_ok(core, f'mem read 0x{under:04X} 1 --view=ram') == ram
            mine = frontend_disasm(frontend, PROGRAM_AT, 3)
            theirs = core_disasm(core, PROGRAM_AT, 3)
            assert mine == theirs, f'frontend {mine}, core {theirs}'
            assert mine[2] == (PROGRAM_AT + 2, 'ld a,$42'), mine

            # 3. Steps from the frontend: one instruction each, on the core.
            pcs = []
            for expected in (PROGRAM_AT + 1, PROGRAM_AT + 2, PROGRAM_AT + 4):
                frontend.ok('remote dbg step in')
                event = obs.next_event(IO_TIMEOUT_S)
                assert event.opcode == kc.EVT_STOPPED, event
                assert event.reason == kc.STOP_STEP_DONE, event
                assert event.cause_client == controller, (event, controller)
                pc = int(regs_of(core_ok(core, 'regs'))['PC'], 16)
                assert pc == expected, (
                    f'after a step the core is at &{pc:04X}, not '
                    f'&{expected:04X}')
                pcs.append(pc)
            after = core_ok(core, 'regs')
            assert regs_of(after)['A'] == '42', after
            assert frontend.ok('remote dbg regs') == after

            # A register edit from the frontend (the window's commit).
            frontend.ok('remote dbg reg set HL 0x1234')
            assert regs_of(core_ok(core, 'regs'))['H'] == '12'
            assert regs_of(core_ok(core, 'regs'))['L'] == '34'

            # 4. A byte poked from the frontend reads back on the core.
            frontend.ok(f'remote dbg poke 0x{PROGRAM_AT + 5:04X} 0xA5')
            assert core_ok(core, f'mem read 0x{PROGRAM_AT + 5:04X} 1') == \
                'OK A5'
            assert frontend.ok(
                f'remote dbg mem 0x{PROGRAM_AT + 5:04X} 1 ram') == 'OK A5'

            # 5. Breakpoints and symbols, with their windows open.
            bp_detail = breakpoints_and_symbols(core, frontend, obs)

            # 6. The observer takes control: the frontend may not step.
            pc_before = int(regs_of(core_ok(core, 'regs'))['PC'], 16)
            obs.acquire_control(force=True)
            assert wait_role(frontend, 'observer'), frontend.ok('remote')
            refused = frontend.ipc('remote dbg step in')
            assert refused.startswith('ERR 409'), refused
            assert 'another client controls' in refused, refused
            pc = int(regs_of(core_ok(core, 'regs'))['PC'], 16)
            assert pc == pc_before, f'a refused step moved PC to {pc:04X}'

        code = frontend.quit()
        assert code == 0, f'the frontend exited with {code}'
        return (f'regs, mem (both views), disasm == core; steps to '
                f'{", ".join(f"&{p:04X}" for p in pcs)}; poke read back; '
                f'{bp_detail}; observer refused')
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


def frontend_bps(frontend: Frontend) -> list:
    """The entries of the frontend's `remote dbg bp list` (a fresh copy of
    the core's lists, the one the Breakpoints window draws)."""
    reply = frontend.ok('remote dbg bp list')
    # "OK count=N generation=G edit=0|1 <entry>|<entry>..."
    head = reply.split(' ', 4)
    assert head[3].startswith('edit='), reply
    if len(head) < 5:
        return []
    return head[4].split('|')


def wait_state(frontend: Frontend, key: str, changed_from: str) -> str:
    """Waits (bounded) until `remote dbg state` shows `key` other than it
    was: the open windows' copy moved, with no `remote dbg` read asking."""
    deadline = time.monotonic() + WAIT_MS / 1000
    while True:
        value = frontend.status(frontend.ok('remote dbg state'))[key]
        if value != changed_from:
            return value
        assert time.monotonic() < deadline, (
            f'{key} stayed {value}: the open windows\' copy never moved')
        time.sleep(0.01)


def breakpoints_and_symbols(core: Core, frontend: Frontend, obs) -> str:
    """Step 5: the Breakpoints and Symbols windows against the core."""
    frontend.ok('devtools show breakpoints')
    frontend.ok('devtools show symbols')
    core_ok(core, 'bp clear')
    core_ok(core, f'mem write 0x{LOOP_AT:04X} {LOOP}')
    core_ok(core, f'reg set PC 0x{LOOP_AT:04X}')

    # A breakpoint from the frontend (the Breakpoints window's Add BP): on
    # the core's own list.
    frontend.ok(f'remote dbg bp add 0x{LOOP_BP:04X}')
    listed = core_ok(core, 'bp list')
    assert f'{LOOP_BP:04X}' in listed.upper(), listed
    stops = frontend.status(frontend.ok('remote dbg state'))[
        'breakpoint_stops']
    # The core runs into it.
    core_ok(core, 'run')
    event = obs.next_event(IO_TIMEOUT_S)
    if event.opcode == kc.EVT_RESUMED:
        event = obs.next_event(IO_TIMEOUT_S)
    assert event.opcode == kc.EVT_STOPPED, event
    assert event.reason == kc.STOP_BREAKPOINT, event
    assert event.addr == LOOP_BP, event
    # The frontend shows the stop: it saw it, its registers are at the
    # breakpoint, and its copy of the list counted the hit.
    wait_state(frontend, 'breakpoint_stops', stops)
    pc = regs_of(frontend.ok('remote dbg regs'))['PC']
    assert pc == f'{LOOP_BP:04X}', f'the frontend shows PC={pc}'
    mine = [e for e in frontend_bps(frontend)
            if e.startswith(f'bp {LOOP_BP:04X} ')]
    assert len(mine) == 1, frontend_bps(frontend)
    hits = int(re.search(r'hits=(\d+)', mine[0]).group(1))
    assert hits >= 1, mine
    frontend.ok(f'remote dbg bp del 0x{LOOP_BP:04X}')
    assert f'{LOOP_BP:04X}' not in core_ok(core, 'bp list').upper()

    # A breakpoint the core's own text IPC sets reaches the open
    # Breakpoints window's copy through EVT_BREAKPOINTS_CHANGED.
    generation = frontend.status(frontend.ok('remote dbg state'))[
        'bp_generation']
    other_bp = LOOP_AT + 3
    core_ok(core, f'bp add 0x{other_bp:04X}')
    wait_state(frontend, 'bp_generation', generation)
    assert any(e.startswith(f'bp {other_bp:04X} ')
               for e in frontend_bps(frontend)), frontend_bps(frontend)
    core_ok(core, 'bp clear')

    # Symbols the core loads from a file reach the open Symbols window's
    # copy through EVT_SYMBOLS_CHANGED, and label the frontend's
    # disassembly.
    generation = frontend.status(frontend.ok('remote dbg state'))[
        'sym_generation']
    with tempfile.TemporaryDirectory() as tmp:
        sym = Path(tmp) / 'loop.sym'
        sym.write_text(f'al ${LOOP_AT:04x} .loop_top\n'
                       f'al ${LOOP_BP:04x} .loop_mid\n')
        loaded = core_ok(core, f'sym load {sym}')
        assert 'loaded=2' in loaded, loaded
    wait_state(frontend, 'sym_generation', generation)
    assert frontend.ok('remote dbg sym lookup loop_mid') == \
        f'OK {LOOP_BP:04X}'
    labelled = frontend.ok(f'remote dbg disasm 0x{LOOP_AT:04X} 3 labels')
    assert labelled.startswith(f'OK {LOOP_AT:04X} loop_top: nop|'), labelled
    assert f'|{LOOP_BP:04X} loop_mid: nop' in labelled, labelled
    return (f'bp from the frontend stopped the core at &{LOOP_BP:04X} '
            f'(hits={hits}); core bp and sym load reached the windows')


def wait_role(frontend: Frontend, role: str) -> bool:
    """The frontend learns of a change of control from an event: asks
    until it has (bounded), never a fixed sleep."""
    deadline = time.monotonic() + WAIT_MS / 1000
    while time.monotonic() < deadline:
        if frontend.status(frontend.ok('remote'))['role'] == role:
            return True
        time.sleep(0.01)
    return False


def main() -> int:
    argv = sys.argv[1:]
    core_exe = None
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
    print(f'--connect DevTools against a {core_mode} core: GUI {exe}, core '
          f'{core_exe}')
    begin = time.monotonic()
    try:
        detail = connect_devtools(exe, core_exe, core_mode)
    except Exception:  # pylint: disable=broad-except
        print('  FAIL')
        traceback.print_exc()
        print('Results: 0 passed, 1 failed')
        return 1
    print(f'  ok   ({time.monotonic() - begin:.1f}s): {detail}')
    print('Results: 1 passed, 0 failed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
