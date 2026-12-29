#import "../template.typ": *
#set-chapter("Recording")

= Recording

#intro[
  konCePCja can capture what happens on the emulated machine in several formats:
  video, animated images, chiptune audio, and complete replayable sessions. This
  chapter covers each, and when to reach for which.
]

The recording controls live in the developer tools (#fkey[F12]); press
#fkey[F3] for a single screenshot. Choose a format by what you need to keep.

#table(
  columns: (auto, auto, 1fr), stroke: 0.4pt + rule-grey, inset: 5pt,
  [*Format*], [*Output*], [*Best for*],
  [AVI], [`.avi` (video + audio)], [Full gameplay or demo capture with sound],
  [GIF / PNG], [`.gif` or numbered `.png`], [Short clips, documentation, sharing a moment],
  [WAV], [`.wav` audio], [Listening to the mixed sound without a video track],
  [YM], [`.ym` register data], [Examining the PSG settings frame by frame],
  [Session], [input + state log], [Deterministic replay, bug reports, regression tests],
)

== AVI video recording

#idx("AVI recording")Record the CPC display and sound together to an `.avi` video
file --- useful for capturing gameplay or a demo with synchronised audio.

The picture is the machine's own frame, each line shown twice: 768 by 544
pixels at 50 frames a second, the same picture a screenshot (#fkey[F3]) saves.
It does not include what the window adds on top --- scanlines, the window's
size or the render style --- so a recording looks the same however the window
is set up, and the same on a headless emulator (`-H`) with no window at all.
The sound is the machine's sound, recorded even when sound output is switched
off.

An AVI or WAV file can hold at most 4 GB. A recording that gets there ends
cleanly: the file is complete and plays up to that point, the Recording
Controls window says it stopped writing at the size limit, and stopping the
recording reports the file as cut at the size limit. If the disc fills up or
the file cannot be written, the window and the stop report say so instead.

=== Capture exactly 50 frames

Pause at the start of the scene. Send these IPC commands (Chapter 9)
one by one, using a fresh absolute filename for each output. The three
recorders can run together. Leave out any start and stop pair you do
not need.

```
pause
record avi start demo.avi 85
record wav start demo.wav
record ym start demo.ym
wait vbl 50
record avi stop
record wav stop
record ym stop
```

The 85 sets JPEG picture quality. If the build lacks JPEG support,
omit the AVI commands. The wait advances one second of CPC time at
50 frames per second. Both the AVI and YM stop replies should report
50 frames. The WAV reply counts bytes. If a breakpoint interrupts
the wait, stop each recorder anyway and check the actual counts.
The machine stays paused until you send `run`.

== GIF and frame dumps

#idx("GIF recording")For short clips and screenshots, konCePCja can save an
animated GIF (LZW-compressed) of the display, or a sequence of numbered PNG
frames. These are ideal for documentation and for sharing a moment of a game
without a full video file.

Use `frames dump demo.gif 50 2` on a paused machine for 50 frames
with a delay of two hundredths of a second between pictures. Changing
the delay changes playback speed. The command advances the CPC by the
same frame count. Check for an early stop at a breakpoint if the
reported count is short.

== YM audio recording

#idx("YM recording")The YM5 file stores the sound chip's 14 audio
registers once per frame. A player uses those settings to produce
sound. Register changes within a frame can be lost. Choose WAV when
you need the resulting audio, especially for fast changes or sounds
from an expansion device.

== Session recording and playback

#idx("session recording")A session file starts with a snapshot, then
records changes in the keyboard matrix as the CPC runs. Playback
loads that snapshot, replacing the current machine state. Save any
work you want to keep first. Keep external media with your recording
if the program reads from it.

Start at a fresh BASIC prompt and use a new path for `demo.ksr`.
This example records 80 frames, then gives playback 100 frames to
finish.

```
pause
session record demo.ksr
autotype PRINT 42~RETURN~
wait vbl 80
session stop
session play demo.ksr
session status
wait vbl 100
session status
```

The first status should include `state=playing`. The last should
say `state=idle` and `frames=80`. BASIC should have printed 42.
Events include a marker for each frame, an initial reading of all
16 keyboard rows and subsequent row changes. For example, an idle
80-frame recording with no changes has 96 events. To end playback
early, send `session stop`.
