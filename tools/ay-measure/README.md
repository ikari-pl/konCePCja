# Measuring the AY-3-8912 on a real CPC

konCePCja turns each sound-chip volume (0–15) into a loudness through a table,
`kPsgDac` in `src/subcycle/psg_output.h`. The chip's volume steps are not even:
each step is roughly 3 dB louder than the one below, but the real steps range
from about 1.4 to 4.4 dB, and they differ a little from chip to chip. This tool
measures that table, plus how the CPC wires the three channels into its stereo
socket, on your own machine.

You need:

- an Amstrad CPC (464, 664, 6128 or a Plus), with a disc drive or a Gotek-style
  disc emulator, or the patience to type in 55 lines of BASIC;
- a computer with an audio input (a USB audio interface's line input is best;
  a laptop's microphone socket works but is noisier);
- a cable from the CPC's 3.5 mm stereo socket (marked STEREO on the back or the
  side) to that input. Do **not** record the speaker or a microphone in the
  room;
- Python 3 with numpy, to analyse the recording.

## 1. Get the program onto the CPC

Make a disc image:

```
python3 tools/ay-measure/ay_measure.py dsk aymeasur.dsk
```

Copy `aymeasur.dsk` to your Gotek/HxC/M4 card, or write it to a real disc. Or
type in `AYMEASUR.BAS` by hand (`SAVE"AYMEASUR"` before running it).

The program puts 166 bytes of machine code at `&A000`. On a CPC with many
expansion ROMs the firmware may already use that memory; if `MEMORY &9FFF`
stops with "Memory full", unplug some ROMs.

## 2. Record

1. Switch the CPC on 15 minutes before you start: the analog parts drift while
   they warm up.
2. Connect the stereo socket to the audio input. Record **stereo, 48 kHz,
   24-bit WAV** (16-bit and 44.1 kHz work too). Turn off any automatic gain,
   noise reduction or "enhancement" in the recording program.
3. `RUN"AYMEASUR`. It asks you to start the recording.
4. Set the input level: the loudest part is the first second (all three
   channels at full volume, a high beep). It should peak around −6 to −10 dB on
   the recorder's meter, never at 0. If you need to adjust it, stop the program
   (press ESC twice), adjust, and `RUN` again.
5. Start the recording, then press a key on the CPC. Don't touch the recording
   level from now on.
6. The program runs for about 6½ minutes and prints each part as it starts.
   Keep the room and the machine quiet: no disc access, no typing.
7. When it prints **S7**, turn the CPC's volume knob fully down and back up
   within 20 seconds (this checks whether the socket follows the knob).
8. When it prints **Done**, stop the recording and save it as a WAV file.

## 3. Analyse

```
python3 tools/ay-measure/ay_measure.py analyze recording.wav
```

The report has these parts:

| Part | What it tells you |
|---|---|
| clock | how far the CPC's crystal is from nominal, as the recorder sees it. A few hundred ppm is normal; it only matters to the analysis, which corrects for it. |
| **Mix** | how loud each channel is on each side of the socket. konCePCja assumes A left only, C right only, B equally on both. |
| **Curve** | the measured table, ×65536, per channel and side, next to `kPsgDac`. "±" is how much the up and down passes disagree (drift or noise); small is good. "step dB" is how much louder each volume is than the one below. |
| **Mixing** | whether a steady level on one channel changes the loudness of another. 0.00 everywhere means the channels simply add up. |
| Envelope ramp | the count of distinct levels in the chip's slowest envelope: 15 on a real AY-3-8912, 31 on a Yamaha YM2149 clone. |
| Frequency response | how the socket's level falls off at low and high pitches, with the low corner frequency. |
| Volume knob | 0.0 dB means the socket ignores the knob. |
| Floor | the recording's noise at the measuring frequency, against a full-volume channel. Volume 1 sits about 40 dB down, so the floor should be well under −60 dB. |

## 4. Send the results

Please keep the WAV file. Note your model, the board revision if you know it,
the marking on the sound chip (AY-3-8912, and the date code under it), and the
audio interface. Every machine measured makes the table better: chips differ,
and a median over many is closer to "a CPC" than any one of them.

## How it works

Each measurement is a tone (a square wave at 1024.6 Hz) on one channel at one
volume, right after a full-volume reference on the same channel. The script
measures the strength of the tone's fundamental frequency and divides it by
the reference's. A square wave's fundamental is a fixed fraction (4/π) of its
height, so the ratio is the ratio of the two volume levels. Filtering in the
CPC or the audio interface affects both tones the same way and drops out.
Every volume is played twice, rising and then falling, to show drift.

The program keeps time with a firmware frame-flyback event: a counter goes up
once per frame (50.08 times a second). Every change to the sound chip is made
by machine code at an exact frame number, so the time BASIC takes never moves
a change. `schedule()` in `ay_measure.py` is the same schedule; the 1-second
beeps at the start and end let the script line its schedule up with the
recording and measure the CPC's clock.

## Checking the tool

```
python3 tools/ay-measure/ay_measure.py check ./koncepcja
```

runs the program in a headless konCePCja (a 6128 unless you pass `--model 464`, `664` or `plus`), records the emulator's own output,
analyses it, and fails unless it gets back exactly the emulator's `kPsgDac`, its
A/B/C stereo wiring, linear mixing and a 15-level envelope. Run it after
changing `AYMEASUR.BAS`, `ay_measure.py` or the emulator's audio path. It takes
about 15 seconds (the emulator runs unpaced). It needs a build that has
`kPsgDac`.
