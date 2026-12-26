#!/usr/bin/env python3
"""`koncepcja --connect <port>`: the GUI shows a remote core (beads-3sp.3).

Two processes: a core (`-H`, or a UI-free build) and the GUI binary started
with `--connect <the core's ports.binary>` under SDL's dummy drivers. The GUI
builds no machine. The test checks, through the core and through the
frontend's own text IPC (decision D-F):

1. the frontend's manifest names the port it connects to, a text IPC port of
   its own, and no machine and no server of a core's (telnet, binary, M4);
2. the frontend takes control of the core: an observer on the core is pushed
   EVT_CONTROL_CHANGED naming a controller, and the frontend's `remote`
   reports that client id as its own, with the role of controller;
3. a `pause` sent to the frontend reaches the core: the observer is pushed
   EVT_STOPPED, reason PAUSED, caused by the frontend's client; `run` is
   EVT_RESUMED caused by it in the same way; and F1 pressed in the window
   (`remote key F1`: an SDL key event through the window's own keymap and
   action) pauses the core the same way;
4. the frame the frontend shows is the core's: on a core stopped at a frame
   boundary, the frontend's `hash frame` and its `screenshot` (768x544,
   every row twice) are the core's `hash frame`, and the picture is the
   firmware's blue screen with yellow text; and `screenshot window`, the
   surface the window's flip uploads (768x540: rows 1..270 of the frame,
   each twice, the presenter's integer crop), is that frame exactly, which
   only holds if the frame went through the presenter, the video ring and
   the render thread;
5. a command that needs a local machine is refused, not run on nothing;
   `remote fullscreen on/off` rebuilds the window and it shows the same
   frame again;
6. when the core goes away the frontend stays up and says it is
   disconnected (decision D-G); a fullscreen toggle then still shows the
   last frame; and it quits with 0 when told to;
7. the frontend opens none of the files the machine config names: its
   config enables a file serial backend on a file that has content, and an
   IDE image that does not exist; the first is unchanged and the second
   still absent after the frontend connected and quit.

On master this fails at step 1: the binary does not know --connect.

Every wait is a blocking read; a watchdog kills a process that hangs. Ports
come only from each process's own startup manifest.

Usage: test_connect_video.py [--ui-free-core PATH] [--repeat N]
                             [path/to/koncepcja]
  --ui-free-core PATH  the core is that KONCPC_MODERN_UI=0 binary (started
                       without -H); by default the GUI binary with -H
The GUI binary defaults to ./koncepcja, or $KONCPC_EXE when set.
Exit status 0 when every run passed.
"""

import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import traceback
import zlib
from pathlib import Path
from typing import Dict, List, Tuple

sys.path.insert(0, str(Path(__file__).resolve().parent))
import kcpc_client as kc  # noqa: E402
from test_exit_criterion import Core, IO_TIMEOUT_S, ROOT  # noqa: E402
from test_fb_ring import recognisable  # noqa: E402

WATCHDOG_S = 90.0
# Frames from power-on to the banner and "Ready", with room to spare.
BOOT_FRAMES = 200
WAIT_MS = 30000


class Frontend:
    """The GUI binary started with --connect, and its own manifest."""

    def __init__(self, exe: Path, port: int, extra_cfg: str = ''):
        self.tmpdir = tempfile.mkdtemp(prefix='koncpc-connect-')
        cfg = Path(self.tmpdir) / 'koncepcja.cfg'
        shutil.copyfile(ROOT / 'koncepcja.cfg.example', cfg)
        if extra_cfg:
            with open(cfg, 'a', encoding='utf-8') as f:
                f.write('\n' + extra_cfg)
        env = os.environ.copy()
        env['KONCPC_NO_DIALOGS'] = '1'
        # Not KONCPC_TEST_WINDOW: it drops host key events, and step 3 sends
        # one. The dummy driver opens no window anyone could type into.
        env.pop('KONCPC_TEST_WINDOW', None)
        env['SDL_VIDEODRIVER'] = 'dummy'
        env['SDL_AUDIODRIVER'] = 'dummy'
        cmd = [str(exe), '--connect', str(port), '-c', str(cfg)]
        self.proc = subprocess.Popen(cmd, cwd=ROOT, env=env,
                                     stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, text=True)
        self.watchdog = threading.Timer(WATCHDOG_S, self.proc.kill)
        self.watchdog.daemon = True
        self.watchdog.start()
        self.stderr_lines: List[str] = []
        threading.Thread(target=self._drain,
                         args=(self.proc.stderr, self.stderr_lines),
                         daemon=True).start()
        self.manifest = self._read_manifest()
        threading.Thread(target=self._drain, args=(self.proc.stdout, []),
                         daemon=True).start()
        self.sock = socket.create_connection(
            ('127.0.0.1', int(self.manifest['ports.ipc'])),
            timeout=IO_TIMEOUT_S + WAIT_MS / 1000)
        self.buf = b''

    @staticmethod
    def _drain(stream, sink: List[str]) -> None:
        for line in stream:
            sink.append(line)

    def _read_manifest(self) -> Dict[str, str]:
        """The whole manifest, flat ('ports.ipc', 'connect', 'machine'),
        read line by line in blocking reads of the pipe."""
        fields: Dict[str, str] = {}
        in_block = False
        section = ''
        for line in self.proc.stdout:
            line = line.rstrip('\n')
            if not in_block:
                in_block = line.startswith('--- # koncepcja')
                continue
            if line == '...':
                return fields
            m = re.match(r'^(\s*)([A-Za-z0-9_]+):\s*(.*)$', line)
            if not m:
                continue
            indent, key, value = m.groups()
            value = value.split(' #')[0].strip().strip("'")
            if not indent:
                section = key if value == '' else ''
                if value != '':
                    fields[key] = value
            elif section:
                fields[f'{section}.{key}'] = value
        raise AssertionError(
            f'the frontend exited ({self.proc.wait()}) before its manifest '
            f'was complete:\n{"".join(self.stderr_lines[-20:])}')

    def ipc(self, command: str) -> str:
        """One command on the frontend's text IPC, one persistent connection,
        its one-line answer read in blocking reads."""
        self.sock.sendall((command + '\n').encode())
        while b'\n' not in self.buf:
            chunk = self.sock.recv(1 << 20)
            assert chunk, f'frontend IPC closed during {command!r}'
            self.buf += chunk
        line, self.buf = self.buf.split(b'\n', 1)
        return line.decode().strip()

    def ok(self, command: str) -> str:
        reply = self.ipc(command)
        assert reply.startswith('OK'), f'frontend {command!r}: {reply!r}'
        return reply

    def status(self, reply: str) -> Dict[str, str]:
        return dict(p.split('=', 1) for p in reply.split()[1:] if '=' in p)

    def quit(self) -> int:
        try:
            self.ipc('quit')
        except (OSError, AssertionError):
            pass   # it may exit before it answers
        code = self.proc.wait()
        self.watchdog.cancel()
        return code

    def stop(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait()
        self.watchdog.cancel()
        shutil.rmtree(self.tmpdir, ignore_errors=True)


def read_png_rgb(path: Path) -> Tuple[int, int, bytes]:
    """(width, height, RGB rows) of an 8-bit RGB or RGBA PNG, any filter."""
    data = path.read_bytes()
    assert data[:8] == b'\x89PNG\r\n\x1a\n', 'not a PNG'
    pos, idat = 8, b''
    width = height = channels = 0
    while pos < len(data):
        length, kind = struct.unpack_from('>I4s', data, pos)
        body = data[pos + 8:pos + 8 + length]
        if kind == b'IHDR':
            width, height, depth, colour = struct.unpack_from('>IIBB', body)
            assert depth == 8 and colour in (2, 6), (depth, colour)
            channels = 3 if colour == 2 else 4
        elif kind == b'IDAT':
            idat += body
        pos += 12 + length
    raw = zlib.decompress(idat)
    stride = width * channels
    out = bytearray()
    prev = bytearray(stride)
    for y in range(height):
        start = y * (stride + 1)
        kind = raw[start]
        row = bytearray(raw[start + 1:start + 1 + stride])
        for i in range(stride):
            a = row[i - channels] if i >= channels else 0
            b = prev[i]
            c = prev[i - channels] if i >= channels else 0
            if kind == 1:
                row[i] = (row[i] + a) & 0xFF
            elif kind == 2:
                row[i] = (row[i] + b) & 0xFF
            elif kind == 3:
                row[i] = (row[i] + ((a + b) >> 1)) & 0xFF
            elif kind == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                row[i] = (row[i] + pred) & 0xFF
        prev = row
        if channels == 3:
            out += row
        else:
            for x in range(width):
                out += row[x * 4:x * 4 + 3]
    return width, height, bytes(out)


def expect_window_shows(frontend: 'Frontend', frame: bytes, where: Path,
                        name: str) -> None:
    """`screenshot window` (the surface the window's flip uploads) is
    `frame`: the presenter crops it to its middle 270 rows, an integer 2x
    into 540, and the example config has no scanlines, so it is exact."""
    png = where / f'{name}.png'
    frontend.ok(f'screenshot window {png}')
    width, height, shown = read_png_rgb(png)
    assert (width, height) == (768, 540), (name, width, height)
    for y in range(540):
        got = shown[y * 2304:(y + 1) * 2304]
        want = frame[(1 + y // 2) * 2304:(2 + y // 2) * 2304]
        assert got == want, f'{name}: window row {y} is not frame row {1 + y // 2}'


def connect_video(gui_exe: Path, core_exe: Path, core_mode: str) -> str:
    core = Core(core_exe, core_mode)
    frontend = None
    shot_dir = tempfile.mkdtemp(prefix='koncpc-connect-shot-')
    # Files the frontend's machine config names, which it must not touch.
    serial_out = Path(shot_dir) / 'serial.out'
    serial_out.write_bytes(b'what the core wrote\n')
    ide_image = Path(shot_dir) / 'ide.img'
    devices = (f'[peripheral]\nserial_enabled=1\nserial_backend=1\n'
               f'serial_output_file={serial_out}\nsymbiface=1\n'
               f'ide_master={ide_image}\n')
    try:
        with core.client() as obs:
            # The observer is there first: control changes reach every
            # client, so it is told when the frontend takes control.
            obs.hello('connect-video observer')
            assert obs.subscribe(kc.CLASS_RUN) == (kc.CLASS_RUN, 0)

            # 1. The frontend's own manifest.
            frontend = Frontend(gui_exe, core.ports['binary'], devices)
            m = frontend.manifest
            assert m.get('connect') == str(core.ports['binary']), m
            assert m.get('mode') == 'gui', m
            assert m.get('ports.ipc', 'null').isdigit(), m
            assert int(m['ports.ipc']) != core.ports['ipc'], m
            for server in ('telnet', 'binary', 'm4_http'):
                assert m.get(f'ports.{server}') == 'null', (server, m)
            assert m.get('machine') == 'null', m

            # 2. It took control of the core.
            event = obs.next_event(IO_TIMEOUT_S)
            assert event.opcode == kc.EVT_CONTROL_CHANGED, event
            controller = event.controller
            assert controller != 0, event
            state = frontend.status(frontend.ok(
                f'remote wait connected {WAIT_MS}'))
            assert state['link'] == 'connected', state
            assert state['role'] == 'controller', state
            assert int(state['client']) == controller, (state, controller)
            assert state['port'] == str(core.ports['binary']), state
            assert state['ring'] == '1', state
            assert obs.run_state().controller == controller

            # 3. Pause and run from the frontend reach the core.
            frontend.ok('pause')
            event = obs.next_event(IO_TIMEOUT_S)
            assert event.opcode == kc.EVT_STOPPED, event
            assert event.reason == kc.STOP_PAUSED, event
            assert event.cause_client == controller, (event, controller)
            frontend.ok('run')
            event = obs.next_event(IO_TIMEOUT_S)
            assert event.opcode == kc.EVT_RESUMED, event
            assert event.cause_client == controller, (event, controller)
            # The key path: F1 in the window, the keymap, the action.
            frontend.ok('remote key F1')
            event = obs.next_event(IO_TIMEOUT_S)
            assert event.opcode == kc.EVT_STOPPED, f'F1: {event}'
            assert event.reason == kc.STOP_PAUSED, event
            assert event.cause_client == controller, (event, controller)
            frontend.ok('run')
            event = obs.next_event(IO_TIMEOUT_S)
            assert event.opcode == kc.EVT_RESUMED, event

            # 4. The shown frame is the core's frame. `wait vbl` runs the
            # core on to the banner and stops it at a frame boundary.
            waited = core.ipc(f'wait vbl {BOOT_FRAMES} {WAIT_MS}')
            assert waited.startswith('OK'), waited
            text = core.ipc('hash frame')
            hm = re.match(r'OK crc32=([0-9A-F]{8}) frame=(\d+) paused=1 ',
                          text)
            assert hm, text
            core_crc = int(hm.group(1), 16)
            shown = frontend.status(frontend.ok('hash frame'))
            assert int(shown['crc32'], 16) == core_crc, (
                f"frontend shows {shown['crc32']}, core hashes "
                f'{core_crc:08X}')
            assert shown['paused'] == '1', shown
            png = Path(shot_dir) / 'frontend.png'
            frontend.ok(f'screenshot {png}')
            width, height, rgb = read_png_rgb(png)
            assert (width, height) == (768, 544), (width, height)
            rows = [rgb[y * 2304:(y + 1) * 2304] for y in range(544)]
            assert all(rows[2 * y] == rows[2 * y + 1] for y in range(272)), (
                'the screenshot does not show each row twice')
            frame = b''.join(rows[0::2])
            assert zlib.crc32(frame) == core_crc, (
                f'the screenshot hashes {zlib.crc32(frame):08X}, the core '
                f'{core_crc:08X}')
            look = recognisable(frame)
            # What the window's flip uploads: the presenter crops the frame
            # to its middle 270 rows (an integer 2x into 540) and the
            # example config has no scanlines, so it is exact.
            expect_window_shows(frontend, frame, Path(shot_dir), 'window')
            for what in ('screenshot', 'screenshot window'):
                refused = frontend.ipc(f'{what} ../koncpc-refused.png')
                assert refused.startswith('ERR 403 path-traversal-blocked'), (
                    what, refused)
            # Fullscreen rebuilds the window: the frame is drawn again.
            assert frontend.ok('remote fullscreen on').endswith('=1')
            expect_window_shows(frontend, frame, Path(shot_dir), 'full')
            assert frontend.ok('remote fullscreen off').endswith('=0')
            expect_window_shows(frontend, frame, Path(shot_dir), 'back')
            state = frontend.status(frontend.ok('remote'))
            assert int(state['shown']) >= 20, (
                f'the frontend showed {state["shown"]} frames of '
                f'{BOOT_FRAMES}')

            # 5. Nothing local to act on.
            refused = frontend.ipc('reg get PC')
            assert refused.startswith('ERR 409 no-local-machine'), refused

        # 6. The core goes; the frontend stays and says so (D-G).
        code = core.quit()
        assert code == 0, f'the core exited with {code}'
        gone = frontend.status(frontend.ok(
            f'remote wait disconnected {WAIT_MS}'))
        assert gone['link'] == 'disconnected', gone
        assert frontend.proc.poll() is None, 'the frontend exited with it'
        # The window is rebuilt while the core is away: the last frame is
        # drawn again, not a black window waiting for a core.
        frontend.ok('remote fullscreen toggle')
        expect_window_shows(frontend, frame, Path(shot_dir), 'away')
        frontend.ok('remote fullscreen toggle')
        code = frontend.quit()
        assert code == 0, f'the frontend exited with {code}'

        # 7. The machine config's files are the core's, not the frontend's.
        assert serial_out.read_bytes() == b'what the core wrote\n', (
            'the frontend opened the serial output file')
        assert not ide_image.exists(), 'the frontend created the IDE image'
        return (f"controller {controller}, F1 paused it, hash frame "
                f"{core_crc:08X} == frontend == screenshot == window, "
                f"{state['shown']} frames shown, config files untouched; "
                f'{look}')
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
        shutil.rmtree(shot_dir, ignore_errors=True)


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

    print(f'--connect against a {core_mode} core: GUI {exe}, core {core_exe}')
    failed = 0
    for run in range(1, repeat + 1):
        begin = time.monotonic()
        try:
            detail = connect_video(exe, core_exe, core_mode)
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
