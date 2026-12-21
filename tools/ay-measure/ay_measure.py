#!/usr/bin/env python3
"""Measure an AY-3-8912's volume curve and the CPC's stereo mix from a recording.

  ay_measure.py dsk OUT.dsk              AYMEASUR.BAS on a DATA-format disc image
  ay_measure.py analyze REC.wav          the report, from a recording of the program
  ay_measure.py check PATH/TO/koncepcja  run the program in konCePCja, analyse its
                                         recording, and require its own table back

AYMEASUR.BAS plays a fixed schedule of tones. A frame-flyback event counts
frames, and every change is made by machine code at an exact frame number, so
BASIC's speed never moves one. schedule() below is the same schedule in
Python: change one and you must change the other. `check` proves they agree.

Every level is the strength of the tone's fundamental, fitted at its known
frequency, relative to a volume-15 reference played on the same channel just
before it. A square wave's fundamental is 4/pi of half its swing, so the ratio
of two fundamentals is the ratio of the two levels, and a fixed filter on the
way (the CPC's coupling capacitors, the audio interface) cancels out of it.
Needs numpy.
"""

import argparse
import math
import os
import pathlib
import re
import socket
import struct
import subprocess
import sys
import tempfile
import time
import wave

import numpy as np

HERE = pathlib.Path(__file__).resolve().parent
AY_CLOCK = 1_000_000.0  # Hz: the CPC's 16 MHz / 16
FRAME = 19968e-6  # s: 312 lines of 64 us
S1_PERIOD = 61  # tone period of the S1, S3, S5 and S7 tones: 1024.6 Hz
SYNC_PERIOD = 31  # 2016 Hz
S3_DC = (0, 8, 12, 15)
S3_TONE = (15, 12, 8, 4)
S3_PAIRS = ((0, 1), (0, 2), (1, 0))  # (tone channel, steady channel)
S6_PERIODS = (1250, 625, 312, 125, 61, 31, 12, 6, 4)
HEAD_TRIM = 0.30  # s dropped after a change: the coupling capacitors settle
TAIL_TRIM = 0.06  # s dropped before the next change
NAMES, SIDES = "ABC", ("L", "R")
PRIMARY = {0: [0], 1: [0, 1], 2: [1]}  # A -> left, B -> both, C -> right


def tone_hz(period):
    return AY_CLOCK / (16.0 * period)


def db(r):
    return 20 * math.log10(r) if r > 0 else float("-inf")


# --------------------------------------------------------------------------
# The schedule: (start frame, frames, kind, details), frame 0 = the first
# sync burst's start. Mirrors AYMEASUR.BAS line for line.


def schedule():
    seg = []
    t = 0

    def add(n, kind, **kw):
        nonlocal t
        seg.append((t, n, kind, kw))
        t += n

    add(50, "sync")
    add(50, "gap")
    for ch in range(3):
        for k in range(32):
            add(40, "ref", ch=ch)
            add(75, "s1", ch=ch, v=k if k <= 15 else 31 - k)
            add(10, "gap")
    for t_ch, d_ch in S3_PAIRS:
        for dv in S3_DC:
            add(25, "settle")
            for tv in S3_TONE:
                add(60, "s3", t=t_ch, d=d_ch, dv=dv, tv=tv)
                add(10, "gap")
    add(900, "s5")
    add(25, "gap")
    for p in S6_PERIODS:
        add(100, "s6", period=p)
    add(25, "gap")
    add(1000, "s7")
    add(25, "gap")
    add(100, "floor")
    add(50, "sync")
    return seg


# --------------------------------------------------------------------------
# dsk: a 40-track single-sided DATA-format image (sectors &C1-&C9, 1K blocks,
# directory in blocks 0-1) holding the listing as a headerless ASCII file,
# which LOAD and RUN take as BASIC text.


def make_dsk(out):
    text = (HERE / "AYMEASUR.BAS").read_text(encoding="ascii")
    data = "\r\n".join(text.splitlines()).encode("ascii") + b"\r\n\x1a"
    data += b"\x1a" * (-len(data) % 128)
    tracks, sectors, ssize = 40, 9, 512
    disc = bytearray(b"\xe5" * (tracks * sectors * ssize))
    blocks = (len(data) + 1023) // 1024
    if blocks > 16:
        sys.exit("AYMEASUR.BAS is over 16K: one directory extent is not enough")
    disc[2048 : 2048 + len(data)] = data  # the file starts at block 2
    entry = bytes([0]) + b"AYMEASURBAS" + bytes([0, 0, 0, len(data) // 128])
    entry += bytes(range(2, 2 + blocks)) + bytes(16 - blocks)
    disc[0:32] = entry
    head = b"MV - CPCEMU Disk-File\r\nDisk-Info\r\n".ljust(34, b"\0")
    head += b"konCePCja".ljust(14, b"\0")
    head += struct.pack("<BBH", tracks, 1, 256 + sectors * ssize)
    image = bytearray(head.ljust(256, b"\0"))
    for tr in range(tracks):
        info = b"Track-Info\r\n".ljust(16, b"\0")
        info += struct.pack("<BBxxBBBB", tr, 0, 2, sectors, 0x4E, 0xE5)
        for s in range(sectors):
            info += struct.pack("<BBBBBBH", tr, 0, 0xC1 + s, 2, 0, 0, 0)
        image += info.ljust(256, b"\0")
        image += disc[tr * sectors * ssize : (tr + 1) * sectors * ssize]
    pathlib.Path(out).write_bytes(image)
    return len(data)


# --------------------------------------------------------------------------
# analyze


def read_wav(path):
    with wave.open(str(path), "rb") as w:
        ch, width, rate, n = (w.getnchannels(), w.getsampwidth(),
                              w.getframerate(), w.getnframes())
        raw = w.readframes(n)
    if width == 2:
        x = np.frombuffer(raw, "<i2").astype(np.float64) / 32768.0
    elif width == 3:
        b = np.frombuffer(raw, np.uint8).reshape(-1, 3).astype(np.int32)
        v = b[:, 0] | (b[:, 1] << 8) | (b[:, 2] << 16)
        x = np.where(v >= 1 << 23, v - (1 << 24), v).astype(np.float64) / 2**23
    elif width == 4:
        x = np.frombuffer(raw, "<i4").astype(np.float64) / 2**31
    else:
        sys.exit(f"{path}: {8 * width}-bit samples are not handled")
    x = x.reshape(-1, ch)
    if ch == 1:
        x = np.repeat(x, 2, axis=1)
    return x[:, :2], rate


def tone_power(x, rate, hz, hop):
    """Fundamental strength at hz in consecutive windows of `hop` samples."""
    n = len(x) // hop
    t = np.arange(hop) / rate
    c, s = np.cos(2 * np.pi * hz * t), np.sin(2 * np.pi * hz * t)
    w = x[: n * hop].reshape(n, hop)
    return np.hypot(w @ c, w @ s) * 2 / hop


def find_syncs(x, rate):
    """Start times of the first and last sync bursts (the 2016 Hz tone)."""
    # The three oscillators need not be in phase. Summing left and right
    # before measuring can cancel a sync burst even when both sides have it.
    def strength(samples, hop):
        hz = tone_hz(SYNC_PERIOD)
        return np.maximum(tone_power(samples[:, 0], rate, hz, hop),
                          tone_power(samples[:, 1], rate, hz, hop))

    hop = rate // 200  # 5 ms
    p = strength(x, hop)
    on = p > 0.25 * p.max()
    starts = np.flatnonzero(on[1:] & ~on[:-1]) + 1
    # A burst is 1 s: keep onsets that stay on for most of it.
    starts = [s for s in starts if on[s : s + 150].mean() > 0.8]
    # The frequency sweep also plays this tone, near the end. Mistaking
    # that for the opening burst compresses the whole run to 31 seconds.
    span = rate * FRAME * schedule()[-1][0]
    if len(starts) < 2 or (starts[-1] - starts[0]) * hop < span / 2:
        sys.exit("could not find both sync bursts (the 2016 Hz tone at the "
                 "start and the end): is this a whole recording of the program?")

    def refine(i):  # to 0.5 ms: where the 2016 Hz tone appears
        lo = max(0, (starts[i] - 2) * hop)
        q = strength(x[lo : lo + 4 * hop], rate // 2000)
        return (lo + np.argmax(q > 0.5 * q.max()) * (rate // 2000)) / rate

    return refine(0), refine(-1)


def fit(x, rate, hz):
    """Amplitude of the hz component in x by least squares, with an offset and
    a slope beside it (a coupling capacitor still settling after a change)."""
    t = np.arange(len(x)) / rate
    a = np.column_stack([np.ones_like(t), t - t.mean(),
                         np.cos(2 * np.pi * hz * t), np.sin(2 * np.pi * hz * t)])
    coef, *_ = np.linalg.lstsq(a, x, rcond=None)
    return math.hypot(coef[2], coef[3])


def plateaus(levels, tol_db=0.25, min_len=3):
    """Find the flat steps of a staircase sampled faster than it steps.

    A window straddling a change can fall just inside the new step's
    tolerance. Compare to the run's mean so that first window cannot
    split a steady step in two when the samples vary slightly."""
    out, run = [], []
    for e in levels:
        if run and (e <= 0 or abs(db(e / np.mean(run))) > tol_db):
            if len(run) >= min_len:
                out.append(float(np.mean(run)))
            run = []
        if e > 0:
            run.append(e)
    if len(run) >= min_len:
        out.append(float(np.mean(run)))
    return out


def measure(path):
    """Everything the report prints, as numbers."""
    x, rate = read_wav(path)
    t0, t1 = find_syncs(x, rate)
    seg = schedule()
    frame = (t1 - t0) / seg[-1][0]
    scale = FRAME / frame  # the CPC's clock relative to nominal, as recorded
    f1 = tone_hz(S1_PERIOD) * scale

    def window(start, n):
        a = t0 + start * frame + HEAD_TRIM
        b = t0 + (start + n) * frame - TAIL_TRIM
        return x[int(a * rate) : int(b * rate)]

    def amp(start, n, side, hz=f1):
        return fit(window(start, n)[:, side], rate, hz)

    r = {"path": str(path), "seconds": len(x) / rate, "rate": rate,
         "frame": frame, "ppm": (scale - 1) * 1e6, "f1": f1}

    refs = {(ch, sd): [] for ch in range(3) for sd in range(2)}
    levels, prev = {}, {}
    for start, n, kind, kw in seg:
        if kind == "ref":
            for sd in range(2):
                a = amp(start, n, sd)
                refs[(kw["ch"], sd)].append(a)
                prev[(kw["ch"], sd)] = a
        elif kind == "s1":
            for sd in PRIMARY[kw["ch"]]:
                levels.setdefault((kw["ch"], sd), {}).setdefault(
                    kw["v"], []).append(amp(start, n, sd) / prev[(kw["ch"], sd)])
    unit = float(np.median(refs[(0, 0)]))
    r["mix"] = [[float(np.median(refs[(ch, sd)])) / unit for sd in range(2)]
                for ch in range(3)]
    r["levels"] = levels  # (ch, side) -> v -> [ratio per pass]
    r["curve"] = [float(np.mean([np.mean(levels[k][v]) for k in levels]))
                  for v in range(16)]

    s3 = {}
    for start, n, kind, kw in seg:
        if kind == "s3":
            s3[(kw["t"], kw["d"], kw["dv"], kw["tv"])] = amp(
                start, n, PRIMARY[kw["t"]][0])
    r["mixing"] = {(t, d, dv, tv): db(s3[(t, d, dv, tv)] / s3[(t, d, 0, tv)])
                   for t, d in S3_PAIRS for dv in S3_DC[1:] for tv in S3_TONE}

    def series(kind, hop_s):
        ((start, n),) = [(s, n) for s, n, k, _ in seg if k == kind]
        w = window(start, n)[:, 0]
        hop = int(hop_s * rate)
        return [fit(w[i : i + hop], rate, f1) for i in range(0, len(w) - hop, hop)]

    env = series("s5", 0.1)
    r["envelope_steps"] = len([p for p in plateaus(env) if p > max(env) * 3e-3])

    resp = {}
    for start, n, kind, kw in seg:
        if kind == "s6":
            hz = tone_hz(kw["period"]) * scale
            resp[kw["period"]] = (hz, amp(start, n, 0, hz))
    ref = resp[S1_PERIOD][1]
    r["response"] = [(hz, db(a / ref)) for hz, a in resp.values()]
    # first-order high-pass |H| = f / sqrt(f^2 + fc^2), relative to ~1 kHz
    fcs = [hz * math.sqrt(1 / (a / ref) ** 2 - 1)
           for hz, a in resp.values() if hz < 400 and a < 0.999 * ref]
    r["corner"] = float(np.median(fcs)) if fcs else None

    knob = series("s7", 0.25)
    r["knob_db"] = db(max(knob) / min(knob))
    ((fs, fn),) = [(s, n) for s, n, k, _ in seg if k == "floor"]
    r["floor_db"] = [db(amp(fs, fn, sd) / unit) for sd in range(2)]
    return r


def table_in(checkout):
    """kPsgDac's 16 levels from a konCePCja checkout, or None."""
    h = pathlib.Path(checkout) / "src" / "subcycle" / "psg_output.h"
    if not h.exists():
        return None
    m = re.search(r"kPsgDac\s*=\s*\{([^}]*)\}", h.read_text())
    vals = [int(v) for v in re.findall(r"\d+", m.group(1))] if m else []
    return vals[1::2] if len(vals) == 32 else None


def report(r, table):
    print(f"{r['path']}: {r['seconds']:.1f} s at {r['rate']} Hz")
    print(f"frame {r['frame'] * 1e6:.2f} us (nominal {FRAME * 1e6:.0f}): "
          f"the CPC's clock is {r['ppm']:+.0f} ppm against the recorder's")

    print("\nMix: each channel alone at volume 15, relative to A on the left")
    print("        L                 R")
    for ch in range(3):
        print(f"  {NAMES[ch]}  " + "  ".join(
            f"{m:6.3f} ({db(m):+6.1f} dB)" for m in r["mix"][ch]))

    keys = sorted(r["levels"])
    print("\nCurve: volume v relative to volume 15 (x 65536); ± is half the "
          "spread between the up and down passes, in dB")
    print("  v" + "".join(f"  {NAMES[c]} {SIDES[s]:<9}" for c, s in keys)
          + ("  kPsgDac" if table else "") + "  step dB")
    for v in range(16):
        cells = []
        for key in keys:
            p = r["levels"][key][v]
            if v == 0:
                cells.append(f"{np.mean(p) * 65536:6.0f}     ")
            else:
                cells.append(f"{np.mean(p) * 65536:6.0f} ±{db(max(p) / min(p)) / 2:3.1f}")
        step = (f"{db(r['curve'][v] / r['curve'][v - 1]):+6.2f}"
                if v > 1 else "")
        print(f" {v:2d}  " + "  ".join(cells)
              + (f"  {table[v]:7d}" if table else "") + f"  {step}")
    if table:
        worst = max(abs(db(r["curve"][v] / (table[v] / 65536)))
                    for v in range(1, 16))
        print(f"  largest difference from kPsgDac, volumes 1-15: {worst:.2f} dB")

    print("\nMixing: the tone channel's level with a steady level on another "
          "channel, against that level at 0, in dB")
    print(f"  (four numbers per group: the tone at volume "
          f"{', '.join(map(str, S3_TONE))})")
    for t, d in S3_PAIRS:
        print(f"  tone {NAMES[t]}, steady {NAMES[d]}:  " + "   ".join(
            f"{NAMES[d]}={dv:2d}: " + " ".join(
                f"{r['mixing'][(t, d, dv, tv)]:+5.2f}" for tv in S3_TONE)
            for dv in S3_DC[1:]))

    print(f"\nEnvelope ramp: {r['envelope_steps']} non-zero levels "
          "(15 on an AY-3-8912, 31 on a YM2149)")

    print("\nFrequency response, channel A on the left, against 1024.6 Hz:")
    print("  " + "  ".join(f"{hz:5.0f} Hz {d:+5.1f}" for hz, d in r["response"]))
    if r["corner"]:
        print(f"  low corner, if first order: {r['corner']:.1f} Hz")

    print(f"\nVolume knob: the jack's level moved {r['knob_db']:.1f} dB while "
          "you turned it (0: the jack does not follow the knob)")
    print("Floor at {:.0f} Hz: L {:+.1f} dB, R {:+.1f} dB, against A at "
          "volume 15".format(r["f1"], *r["floor_db"]))


# --------------------------------------------------------------------------
# check: the program, run in konCePCja, must give konCePCja's own table back.


MODELS = {"464": 0, "664": 1, "6128": 2, "plus": 3}


def check(binary, model="6128"):
    binary = pathlib.Path(binary).resolve()
    table = table_in(binary.parent)
    if table is None:
        sys.exit(f"no kPsgDac in {binary.parent}/src/subcycle/psg_output.h")
    with tempfile.TemporaryDirectory() as tmp:
        dsk, wav, log = (pathlib.Path(tmp) / n for n in
                         ("aymeasur.dsk", "rec.wav", "emu.log"))
        make_dsk(dsk)
        with open(log, "w") as lf:
            emu = subprocess.Popen(
                [str(binary), "-H", "-O", f"system.model={MODELS[model]}",
                 "-O", "system.limit_speed=0", str(dsk)],
                cwd=binary.parent, stdout=lf, stderr=subprocess.STDOUT,
                env={**os.environ, "KONCPC_NO_DIALOGS": "1"})
        try:
            port = None
            for _ in range(300):
                time.sleep(0.1)
                m = re.search(r"IPC: listening on port (\d+)", log.read_text())
                if m:
                    port = int(m.group(1))
                    break
            if port is None:
                sys.exit("the emulator did not open its IPC port:\n"
                         + log.read_text())

            def cmd(c):
                with socket.create_connection(("127.0.0.1", port),
                                              timeout=900) as s:
                    s.sendall((c + "\n").encode())
                    reply = b""
                    while not reply.endswith(b"\n"):
                        chunk = s.recv(4096)
                        if not chunk:
                            break
                        reply += chunk
                reply = reply.decode().strip()
                if not reply.startswith("OK"):
                    sys.exit(f"{c}: {reply}")
                return reply

            cmd("wait vbl 150")
            if model == "plus":  # the cartridge menu: f1 is BASIC
                cmd("input key F1")
                cmd("wait vbl 150")
            cmd('input type run"aymeasur~RETURN~')
            # Loaded and waiting for a key once its machine code is in place
            # (the first bytes, then a second for the rest of the listing).
            for _ in range(60):
                cmd("wait vbl 25")
                if cmd("mem read 0xA000 3").split()[1:2] == ["DD7E02"]:
                    break
            else:
                sys.exit("the program never started: " + cmd("mem read 0xA000 3"))
            cmd("wait vbl 50")
            cmd(f"record wav start {wav}")
            cmd("run")
            cmd("input key SPACE")
            cmd("run")
            cmd(f"wait vbl {schedule()[-1][0] + 300}")
            cmd("record wav stop")
        finally:
            try:
                cmd("quit")
            except (OSError, SystemExit, NameError):
                emu.kill()
            emu.wait(timeout=30)
        r = measure(wav)
    report(r, table)
    fails = []
    if abs(r["ppm"]) > 50:
        fails.append(f"clock {r['ppm']:+.0f} ppm: the schedule and the program "
                     "disagree on timing")
    worst = max(abs(db(r["curve"][v] / (table[v] / 65536))) for v in range(1, 16))
    if worst > 0.05:
        fails.append(f"curve off kPsgDac by up to {worst:.2f} dB")
    want_mix = [[1, 0], [1, 1], [0, 1]]
    if any(abs(r["mix"][c][s] - want_mix[c][s]) > 0.01
           for c in range(3) for s in range(2)):
        fails.append(f"mix {r['mix']} is not A->L, B->both, C->R")
    if max(abs(d) for d in r["mixing"].values()) > 0.05:
        fails.append("channels do not mix linearly")
    if r["envelope_steps"] != 15:
        fails.append(f"{r['envelope_steps']} envelope levels, not 15")
    print("\ncheck: " + ("FAIL\n  " + "\n  ".join(fails) if fails else "ok"))
    return 1 if fails else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("dsk").add_argument("out")
    an = sub.add_parser("analyze")
    an.add_argument("wav")
    an.add_argument("--compare", metavar="CHECKOUT",
                    help="a konCePCja checkout whose kPsgDac to compare against "
                         "(default: the one this script is in)")
    ck = sub.add_parser("check")
    ck.add_argument("koncepcja")
    ck.add_argument("--model", choices=MODELS, default="6128")
    a = ap.parse_args()
    if a.cmd == "dsk":
        n = make_dsk(a.out)
        print(f"{a.out}: AYMEASUR.BAS, {n} bytes. On the CPC: RUN\"AYMEASUR")
    elif a.cmd == "analyze":
        report(measure(a.wav), table_in(a.compare or HERE.parents[1]))
    else:
        sys.exit(check(a.koncepcja, a.model))


if __name__ == "__main__":
    main()
