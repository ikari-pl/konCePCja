#!/usr/bin/env python3
"""WAV, AVI and YM recording over the text IPC, on every kind of core
(beads-vtww).

A recording is the machine's output, so it must not depend on whether the
host opened an audio device or draws a window. The test makes a steady tone
and a noisy picture, records all three formats for a fixed number of frames,
and reads the files back:

1. the WAV header is valid (PCM, the configured rate, channels and bits),
   its data is as long as RECORD_FRAMES frames of audio (within a few per
   cent) and is not silence;
2. the AVI has RECORD_FRAMES video frames of 768x544 (the machine's frame,
   each row twice, as `screenshot` writes it), each one too big for a
   picture of one colour, and an audio track as long as the WAV's that is
   not silence;
3. the YM file has RECORD_FRAMES frames, and they hold the tone.

The machine is stepped one frame at a time with the top line of the screen
rewritten before each, so every AVI picture must differ from the one before
and none may be an empty (repeat) chunk; the tone is silent until frame
ONSET_FRAME, so the WAV must place its start within a frame of that, and
the AVI's audio must be the WAV's samples exactly.

Two more runs leave the recordings running while the core exits, by IPC
`quit` and by -E, and check that the exit finished all three files.

A build without libjpeg (the Linux CI jobs) refuses `record avi start` with
the reason; the test then checks WAV and YM only and says so.

The tone is written straight into the PSG by a few instructions the test
puts in RAM (interrupts off, so the firmware cannot touch the PSG); the
picture is pseudo-random bytes in screen memory.

Like the KCPC suites: every wait is a blocking read, nothing polls, a
watchdog kills a core that hangs, and only the ports the core printed in its
own manifest are used.

Usage: test_recording.py [--ui-free | --gui] [path/to/koncepcja]
  (default)  the binary is started with -H
  --ui-free  the binary is a KONCPC_MODERN_UI=0 build, started without -H
  --gui      the GUI build under SDL's dummy drivers (the threaded loop)
The binary defaults to ./koncepcja, or $KONCPC_EXE when set.
Exit status 0 when the test passed.
"""

import os
import random
import struct
import sys
import tempfile
import time
import traceback
from pathlib import Path
from typing import Dict, List, Tuple

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'kcpc'))
from test_exit_criterion import Core, ROOT  # noqa: E402

BOOT_FRAMES = 200
RECORD_FRAMES = 50
WAIT_MS = 30000
# The machine's audio: interleaved stereo s16 at 44 100 Hz; a CPC frame is
# 19 968 us, so about 880.6 sample pairs.
AUDIO_HZ = 44100
FRAME_US = 19968
SAMPLES_PER_FRAME = AUDIO_HZ * FRAME_US / 1e6
AUDIO_TOLERANCE = 0.03
# The machine's frame is 768x272; the AVI shows each row twice.
AVI_WIDTH, AVI_HEIGHT = 768, 544
# A 768x544 picture of one colour is a JPEG of a few kilobytes at any
# quality (every block is a DC value and an end-of-block). Random screen
# bytes make every block busy: far above this.
MIN_BUSY_JPEG = 40000
# Peak-to-peak of a channel that is playing the tone at full volume, with a
# wide margin (silence is 0, a DC-filtered full-volume square wave is
# thousands).
MIN_PEAK_TO_PEAK = 1000

PROGRAM_AT = 0x4000
ONSET_AT = 0x4100
TONE_PERIOD = 0x0080       # 1 MHz / (16 * 128) = 488 Hz
# The tone is set up silent; at frame ONSET_FRAME of the recording the volume
# goes up, so the test can place the sound in time.
PSG_SETUP = [(0, TONE_PERIOD & 0xFF), (1, TONE_PERIOD >> 8),
             (7, 0x3E),   # tone A on; B, C and all noise off
             (8, 0x00)]   # channel A silent
PSG_ONSET = [(8, 0x0F)]   # channel A at full volume
ONSET_FRAME = 20
# The machine is stepped a frame at a time and the top line of the screen
# rewritten before each, so every frame's picture differs from the last.
SCREEN_LINE = 0xC000
LINE_BYTES = 80


def psg_program(writes) -> bytes:
    """DI, then each PSG register written through the PPI, then JR $."""
    code = bytearray([0xF3])                       # DI
    for reg, val in writes:
        for c, b in ((reg, 0xF4), (0xC0, 0xF6), (0x00, 0xF6),   # select
                     (val, 0xF4), (0x80, 0xF6), (0x00, 0xF6)):  # write
            code += bytes([0x01, c, b, 0xED, 0x49])  # LD BC,bc : OUT (C),C
    code += bytes([0x18, 0xFE])                    # JR $
    return bytes(code)


def ok(reply: str, what: str) -> str:
    assert reply.startswith('OK'), f'{what}: {reply}'
    return reply


def mem_write(core: Core, addr: int, data: bytes) -> None:
    for i in range(0, len(data), 1024):
        chunk = data[i:i + 1024]
        ok(core.ipc(f'mem write 0x{addr + i:04X} {chunk.hex().upper()}'),
           f'mem write 0x{addr + i:04X}')


def riff_chunks(data: bytes, start: int, end: int) -> List[Tuple[bytes, int,
                                                                 int]]:
    """(id, offset of the payload, size) of each chunk in [start, end)."""
    out = []
    pos = start
    while pos + 8 <= end:
        cid = data[pos:pos + 4]
        size = struct.unpack_from('<I', data, pos + 4)[0]
        out.append((cid, pos + 8, size))
        pos += 8 + size + (size & 1)
    return out


def peak_to_peak(pcm: bytes) -> int:
    """Largest peak-to-peak of either channel of interleaved stereo s16."""
    count = len(pcm) // 2
    samples = struct.unpack(f'<{count}h', pcm[:count * 2])
    left, right = samples[0::2], samples[1::2]
    return max(max(ch) - min(ch) for ch in (left, right) if ch)


def onset_pair(pcm: bytes) -> int:
    """Index of the first sample pair with either channel loud."""
    count = len(pcm) // 2
    samples = struct.unpack(f'<{count}h', pcm[:count * 2])
    for i in range(0, count - 1, 2):
        if max(abs(samples[i]), abs(samples[i + 1])) >= MIN_PEAK_TO_PEAK // 2:
            return i // 2
    return -1


def check_onset(pcm: bytes, what: str) -> str:
    """The tone starts at ONSET_FRAME, within a frame."""
    pair = onset_pair(pcm)
    expected = ONSET_FRAME * SAMPLES_PER_FRAME
    assert abs(pair - expected) <= SAMPLES_PER_FRAME, (
        f'{what}: the tone starts at sample pair {pair}, expected about '
        f'{expected:.0f} (frame {ONSET_FRAME})')
    return f'onset at pair {pair}'


def check_audio_length(nbytes: int, what: str) -> str:
    pairs = nbytes / 4
    expected = RECORD_FRAMES * SAMPLES_PER_FRAME
    assert abs(pairs - expected) <= expected * AUDIO_TOLERANCE, (
        f'{what}: {pairs:.0f} sample pairs, expected about {expected:.0f} '
        f'for {RECORD_FRAMES} frames')
    return f'{pairs:.0f} pairs'


def check_wav(path: Path) -> str:
    data = path.read_bytes()
    assert len(data) >= 44, f'WAV is {len(data)} bytes'
    assert data[0:4] == b'RIFF' and data[8:12] == b'WAVE', data[:16]
    assert struct.unpack_from('<I', data, 4)[0] == len(data) - 8, 'RIFF size'
    assert data[12:16] == b'fmt ', data[12:16]
    fmt, channels, rate, byte_rate, align, bits = struct.unpack_from(
        '<HHIIHH', data, 20)
    # koncepcja.cfg.example: 44.1 kHz, 16-bit, stereo.
    assert (fmt, channels, rate, bits) == (1, 2, AUDIO_HZ, 16), (
        fmt, channels, rate, bits)
    assert byte_rate == rate * 4 and align == 4, (byte_rate, align)
    assert data[36:40] == b'data', data[36:40]
    size = struct.unpack_from('<I', data, 40)[0]
    assert size == len(data) - 44, f'data size {size}, file {len(data)}'
    length = check_audio_length(size, 'WAV')
    p2p = peak_to_peak(data[44:])
    assert p2p >= MIN_PEAK_TO_PEAK, f'WAV is silent (peak-to-peak {p2p})'
    onset = check_onset(data[44:], 'WAV')
    return f'WAV {length}, peak-to-peak {p2p}, {onset}'


def check_avi(path: Path, wav: Path) -> str:
    data = path.read_bytes()
    assert data[0:4] == b'RIFF' and data[8:12] == b'AVI ', data[:16]
    assert struct.unpack_from('<I', data, 4)[0] == len(data) - 8, 'RIFF size'
    top = {cid: (off, size) for cid, off, size
           in riff_chunks(data, 12, len(data))
           if cid != b'LIST'}
    lists: Dict[bytes, Tuple[int, int]] = {}
    for cid, off, size in riff_chunks(data, 12, len(data)):
        if cid == b'LIST':
            lists[data[off:off + 4]] = (off + 4, off + size)
    assert b'hdrl' in lists and b'movi' in lists, list(lists)
    assert b'idx1' in top, 'no idx1 index'

    hdrl = riff_chunks(data, *lists[b'hdrl'])
    avih = next(off for cid, off, _ in hdrl if cid == b'avih')
    total_frames = struct.unpack_from('<I', data, avih + 16)[0]
    width, height = struct.unpack_from('<II', data, avih + 32)
    assert (width, height) == (AVI_WIDTH, AVI_HEIGHT), (width, height)
    assert total_frames == RECORD_FRAMES, (
        f'avih says {total_frames} frames, expected {RECORD_FRAMES}')
    # Each stream's strh: dwScale at +20, dwRate at +24, dwLength at +32.
    strh = [data.index(b'strh', avih) + 8]
    strh.append(data.index(b'strh', strh[0]) + 8)
    v_scale, v_rate = struct.unpack_from('<II', data, strh[0] + 20)
    v_length = struct.unpack_from('<I', data, strh[0] + 32)[0]
    assert (v_rate, v_length) == (1000000, RECORD_FRAMES), (
        f'video strh: scale {v_scale}, rate {v_rate}, length {v_length}')
    a_length = struct.unpack_from('<I', data, strh[1] + 32)[0]
    # The picture lasts as long as the sound, to a microsecond per frame.
    a_frame_us = a_length * 1e6 / AUDIO_HZ / RECORD_FRAMES
    assert abs(v_scale - a_frame_us) <= 1, (
        f'{v_scale} us per picture, {a_frame_us:.1f} us of sound')
    wav_pcm = wav.read_bytes()[44:]

    video: List[bytes] = []
    audio = bytearray()
    for cid, off, size in riff_chunks(data, *lists[b'movi']):
        if cid == b'00dc':
            video.append(data[off:off + size])
            if size:
                assert data[off:off + 2] == b'\xFF\xD8', 'not a JPEG'
        elif cid == b'01wb':
            audio += data[off:off + size]
    assert len(video) == RECORD_FRAMES, (
        f'{len(video)} video chunks, expected {RECORD_FRAMES}')
    # Stepped a frame at a time, the writer keeps up: no frame is a repeat,
    # and each picture differs from the one before (the screen changed).
    empty = [i for i, jpeg in enumerate(video) if not jpeg]
    assert not empty, f'frames {empty} are empty (repeat) chunks'
    same = [i for i in range(1, len(video)) if video[i] == video[i - 1]]
    assert not same, f'frames {same} are the same picture as the one before'
    real = [len(jpeg) for jpeg in video]
    small = [s for s in real if s < MIN_BUSY_JPEG]
    assert not small, (
        f'{len(small)} of {len(real)} frames are too small for the noisy '
        f'screen (smallest {min(small)} bytes): a picture of one colour?')
    length = check_audio_length(len(audio), 'AVI audio')
    assert a_length == len(audio) // 4, (
        f'audio strh length {a_length}, the track has {len(audio) // 4}')
    p2p = peak_to_peak(bytes(audio))
    assert p2p >= MIN_PEAK_TO_PEAK, f'AVI audio is silent (p2p {p2p})'
    # Started and stopped at the same frames as the WAV: the same samples.
    assert bytes(audio) == wav_pcm, (
        f'the AVI\'s audio ({len(audio)} bytes) is not the WAV\'s '
        f'({len(wav_pcm)} bytes)')
    return (f'AVI {len(video)} frames ({len(real)} pictures, smallest '
            f'{min(real)} B), audio {length}, peak-to-peak {p2p}')


def check_ym(path: Path) -> str:
    data = path.read_bytes()
    assert data[0:4] == b'YM5!' and data[4:12] == b'LeOnArD!', data[:12]
    frames = struct.unpack_from('>I', data, 12)[0]
    assert frames == RECORD_FRAMES, f'YM has {frames} frames'
    # Header (34 bytes), then three NUL-terminated strings.
    pos = 34
    for _ in range(3):
        pos = data.index(b'\0', pos) + 1
    # A YM5 frame is 16 bytes; the CPC leaves the last two at zero.
    regs = [data[pos + r * frames:pos + (r + 1) * frames] for r in range(16)]
    assert data[pos + 16 * frames:] == b'End!'
    assert set(regs[14] + regs[15]) == {0}, 'YM registers 14 and 15'
    # Nothing writes the envelope shape while recording: 0xFF, "not written",
    # or a player restarts the envelope at every frame.
    assert set(regs[13]) == {0xFF}, f'YM register 13: {list(regs[13])}'
    for reg, val in PSG_SETUP[:3]:
        assert set(regs[reg]) == {val}, (
            f'YM register {reg}: {sorted(set(regs[reg]))}, expected {val}')
    # Volume: 0 before the onset frame, 15 after it (the onset frame itself
    # may show either, depending on when in it the write landed).
    vol = regs[8]
    assert set(vol[:ONSET_FRAME]) == {0} and set(vol[ONSET_FRAME + 1:]) == {15}, (
        f'YM volume per frame: {list(vol)}')
    return f'YM {frames} frames'


def record_all(exe: Path, mode: str) -> str:
    core = Core(exe, mode)
    tmp = tempfile.mkdtemp(prefix='koncpc-rec-')
    try:
        ok(core.ipc(f'wait vbl {BOOT_FRAMES} {WAIT_MS}'), 'boot')
        # Paused from here on: `wait vbl` stops the machine when it returns.
        rng = random.Random(0x7EC0)
        mem_write(core, 0xC000, bytes(rng.randrange(256)
                                      for _ in range(0x4000)))
        mem_write(core, PROGRAM_AT, psg_program(PSG_SETUP))
        mem_write(core, ONSET_AT, psg_program(PSG_ONSET))
        ok(core.ipc(f'reg set PC 0x{PROGRAM_AT:04X}'), 'reg set PC')
        ok(core.ipc(f'wait vbl 5 {WAIT_MS}'), 'program the PSG')

        wav, avi, ym = (Path(tmp) / f'rec.{ext}' for ext in ('wav', 'avi',
                                                             'ym'))
        ok(core.ipc(f'record wav start {wav}'), 'record wav start')
        # A build without libjpeg has no AVI: the start says so, and
        # nothing else of it can be checked.
        avi_start = core.ipc(f'record avi start {avi}')
        has_avi = 'libjpeg' not in avi_start
        if has_avi:
            ok(avi_start, 'record avi start')
        ok(core.ipc(f'record ym start {ym}'), 'record ym start')
        for frame in range(RECORD_FRAMES):
            mem_write(core, SCREEN_LINE,
                      bytes(rng.randrange(256) for _ in range(LINE_BYTES)))
            if frame == ONSET_FRAME:
                ok(core.ipc(f'reg set PC 0x{ONSET_AT:04X}'), 'onset')
            ok(core.ipc(f'wait vbl 1 {WAIT_MS}'), f'frame {frame}')
        ok(core.ipc('record wav stop'), 'record wav stop')
        if has_avi:
            avi_stop = ok(core.ipc('record avi stop'), 'record avi stop')
            # `OK <path> <frames>[ truncated=size-limit]`
            fields = avi_stop.split()
            assert fields[2] == str(RECORD_FRAMES), avi_stop
            assert len(fields) == 3, f'unexpected note: {avi_stop}'
        ok(core.ipc('record ym stop'), 'record ym stop')

        details = [check_wav(wav),
                   check_avi(avi, wav) if has_avi
                   else f'AVI not built: {avi_start}',
                   check_ym(ym)]
        code = core.quit()
        assert code == 0, f'the core exited {code}'
        return '; '.join(details)
    finally:
        core.stop()
        for leftover in Path(tmp).glob('*'):
            leftover.unlink()
        os.rmdir(tmp)


def check_parses(wav: Path, avi: Path, ym: Path, has_avi: bool) -> str:
    """The three files of a recording the exit finished: whole and
    self-consistent, however many frames they hold."""
    data = wav.read_bytes()
    assert len(data) > 44 and data[0:4] == b'RIFF', f'WAV is {len(data)} B'
    assert struct.unpack_from('<I', data, 4)[0] == len(data) - 8, 'WAV RIFF'
    size = struct.unpack_from('<I', data, 40)[0]
    assert size == len(data) - 44 and size > 0, f'WAV data size {size}'
    out = [f'WAV {size // 4} pairs']
    if has_avi:
        data = avi.read_bytes()
        assert struct.unpack_from('<I', data, 4)[0] == len(data) - 8, (
            'AVI RIFF size')
        lists: Dict[bytes, Tuple[int, int]] = {}
        top = {}
        for cid, off, size in riff_chunks(data, 12, len(data)):
            if cid == b'LIST':
                lists[data[off:off + 4]] = (off + 4, off + size)
            else:
                top[cid] = (off, size)
        assert b'idx1' in top, 'no idx1: the exit did not finish the AVI'
        movi = riff_chunks(data, *lists[b'movi'])
        assert top[b'idx1'][1] == 16 * len(movi), 'idx1 does not match movi'
        video = sum(1 for cid, _, _ in movi if cid == b'00dc')
        avih = data.index(b'avih') + 8
        assert video > 0, 'no video frame'
        assert struct.unpack_from('<I', data, avih + 16)[0] == video, (
            'avih frame count')
        out.append(f'AVI {video} frames, indexed')
    data = ym.read_bytes()
    assert data[0:4] == b'YM5!' and data[-4:] == b'End!', 'YM not written'
    frames = struct.unpack_from('>I', data, 12)[0]
    assert frames > 0, 'YM has no frames'
    out.append(f'YM {frames} frames')
    return ', '.join(out)


def record_then_exit(exe: Path, mode: str, how: str) -> str:
    """Start all three recordings and leave them running while the core
    exits: by IPC `quit`, or by -E when its frame count runs out. The exit
    must finish every file (beads-vtww)."""
    extra = ['-E', '200f'] if how == 'exit-after' else None
    core = Core(exe, mode, extra)
    tmp = tempfile.mkdtemp(prefix='koncpc-rec-exit-')
    try:
        ok(core.ipc(f'wait vbl 30 {WAIT_MS}'), 'boot')
        wav, avi, ym = (Path(tmp) / f'rec.{ext}' for ext in ('wav', 'avi',
                                                             'ym'))
        ok(core.ipc(f'record wav start {wav}'), 'record wav start')
        has_avi = 'libjpeg' not in core.ipc(f'record avi start {avi}')
        ok(core.ipc(f'record ym start {ym}'), 'record ym start')
        if how == 'quit':
            ok(core.ipc(f'wait vbl 20 {WAIT_MS}'), 'record')
            code = core.quit()
        else:
            ok(core.ipc('run'), 'run')
            code = core.proc.wait()
            core.watchdog.cancel()
        assert code == 0, f'the core exited {code}'
        return f'{how}: ' + check_parses(wav, avi, ym, has_avi)
    finally:
        core.stop()
        for leftover in Path(tmp).glob('*'):
            leftover.unlink()
        os.rmdir(tmp)


def main() -> int:
    argv = sys.argv[1:]
    mode = 'headless'
    if '--ui-free' in argv:
        mode = 'ui-free'
    elif '--gui' in argv:
        mode = 'gui'
    argv = [a for a in argv if a not in ('--ui-free', '--gui')]
    if argv:
        exe = Path(argv[0]).resolve()
    elif os.environ.get('KONCPC_EXE'):
        exe = Path(os.environ['KONCPC_EXE']).resolve()
    else:
        exe = ROOT / 'koncepcja'
    if not exe.exists():
        print(f'FAIL: {exe} does not exist; build it first')
        return 1

    print(f'Recording (WAV, AVI, YM) against {exe} ({mode})')
    begin = time.monotonic()
    try:
        detail = '; '.join([record_all(exe, mode),
                            record_then_exit(exe, mode, 'quit'),
                            record_then_exit(exe, mode, 'exit-after')])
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
